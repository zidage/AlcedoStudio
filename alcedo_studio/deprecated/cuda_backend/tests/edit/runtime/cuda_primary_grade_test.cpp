//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include <cuda_runtime.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "../../support/default_document_with_method.hpp"
#include "../graph/test_camera_profile.hpp"
#include "../input/prepared_raw_test_support.hpp"
#include "color/color_encoding_math.h"
#include "curve_input_histogram_test_support.hpp"
#include "edit/geometry/types.hpp"
#include "edit/graph/adjustment_ownership.hpp"
#include "edit/graph/develop_color_transform.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/operators/models/cat02_white_balance_model.hpp"
#include "edit/operators/models/curve_model.hpp"
#include "edit/operators/models/hls_model.hpp"
#include "edit/operators/models/i_operator_model.hpp"
#include "edit/operators/models/lmt_model.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/operators/models/sharpen_model.hpp"
#include "edit/operators/models/tone_curve_spline.hpp"
#include "edit/runtime/aces_reference_gamut_compression.h"
#include "edit/runtime/cuda/cuda_develop_pass.hpp"
#include "edit/runtime/cuda/cuda_drt_pass.hpp"
#include "edit/runtime/cuda/cuda_primary_grade_pass.hpp"
#include "edit/runtime/cuda/cuda_scene_work.hpp"
#include "edit/runtime/curve_input_histogram.hpp"
#include "edit/runtime/frame_scene_binding.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/local_tone_cache_ids.hpp"
#include "film_grain_colour_statistics.hpp"
#include "oklab_contrast_reference.hpp"
#include "tone_curve_test_curves.hpp"
#include "tone_zone_reference.hpp"

namespace alcedo {
namespace {

/// GPU float math (cbrt, exp2, log2, tanh) against the host OkLab contrast reference, as a
/// linear-AP1 error relative to the brightest channel of the pixel.
constexpr float kContrastRelativeLinearTolerance = 1.0e-4f;

struct Rgba {
  float r;
  float g;
  float b;
  float a;
};

auto AcesccEncode(float value) -> float {
  constexpr float kA          = 9.72f;
  constexpr float kB          = 17.52f;
  constexpr float kOffset     = 0.0000152587890625f;
  constexpr float kTransition = 0.000030517578125f;
  constexpr float kFloor      = (-16.0f + kA) / kB;
  if (value < 0.0f) return kFloor + value;
  if (value < kTransition) return (std::log2(kOffset + value * 0.5f) + kA) / kB;
  return (std::log2(value) + kA) / kB;
}

auto MakeNeighborhoodPlane(std::uint32_t width, std::uint32_t height, float surroundings,
                           float center) -> HostImagePlane {
  HostImagePlane plane;
  plane.extent       = {width, height};
  plane.stride_bytes = width * 16U;
  plane.format       = HostPixelFormat::F32Rgba;
  auto  storage      = std::shared_ptr<std::byte>(new std::byte[plane.ByteCount()],
                                                  [](std::byte* p) { delete[] p; });
  auto* pixels       = reinterpret_cast<float*>(storage.get());
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const float value = x == width / 2 && y == height / 2 ? center : surroundings;
      const auto  index = (static_cast<std::size_t>(y) * width + x) * 4;
      pixels[index + 0] = value;
      pixels[index + 1] = value;
      pixels[index + 2] = value;
      pixels[index + 3] = 1.0f;
    }
  }
  plane.bytes = std::const_pointer_cast<const std::byte>(storage);
  return plane;
}

/**
 * @brief Deterministic probe with a horizontal ramp, a two-row ripple, and a sparse diagonal dot
 *        pattern, so unsharp mask, clarity, and film grain all change pixels.
 */
auto MakeDetailProbePlane(std::uint32_t width, std::uint32_t height) -> HostImagePlane {
  HostImagePlane plane;
  plane.extent       = {width, height};
  plane.stride_bytes = width * 16U;
  plane.format       = HostPixelFormat::F32Rgba;
  auto  storage      = std::shared_ptr<std::byte>(new std::byte[plane.ByteCount()],
                                                  [](std::byte* p) { delete[] p; });
  auto* pixels       = reinterpret_cast<float*>(storage.get());
  for (std::uint32_t y = 0; y < height; ++y) {
    const float ripple = (y % 4U) < 2U ? 0.85f : 1.0f;
    for (std::uint32_t x = 0; x < width; ++x) {
      const float ramp  = 0.04f + 0.6f * static_cast<float>(x) / static_cast<float>(width - 1U);
      const float dot   = (x + y) % 5U == 0U ? 0.2f : 0.0f;
      const auto  index = (static_cast<std::size_t>(y) * width + x) * 4;
      pixels[index + 0] = ramp * ripple + dot;
      pixels[index + 1] = ramp * 0.9f * ripple + dot;
      pixels[index + 2] = ramp * 0.7f + dot * 0.5f;
      pixels[index + 3] = 1.0f;
    }
  }
  plane.bytes = std::const_pointer_cast<const std::byte>(storage);
  return plane;
}

/// One neighbor-grade setting whose DRT Post display pixels are stored as expected data.
struct NeighborGradeCase {
  const char* expected_file;
  float       sharpen_amount;
  float       clarity;
};

constexpr NeighborGradeCase kNeighborGradeCases[] = {
    {"cuda_neighbor_sharpen_amount80_radius2_expected_display_rgba32f.bin", 80.0f, 0.0f},
    {"cuda_neighbor_clarity60_expected_display_rgba32f.bin", 0.0f, 60.0f},
};

auto ReadExpectedPixelBytes(const std::filesystem::path& path) -> std::vector<std::byte> {
  std::ifstream file(path, std::ios::binary);
  EXPECT_TRUE(file.is_open()) << path.string();
  const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
  std::vector<std::byte>  bytes(chars.size());
  std::memcpy(bytes.data(), chars.data(), chars.size());
  return bytes;
}

auto HasCudaDevice() -> bool {
  int count = 0;
  return ::cudaGetDeviceCount(&count) == cudaSuccess && count > 0;
}

auto RenderLocalToneCenter(float surroundings, float center, float shadows_value,
                           float highlights_value) -> float {
  constexpr std::uint32_t width  = 64;
  constexpr std::uint32_t height = 64;
  auto                    prepared =
      RawInputLoader::FromDirectRgb(MakeNeighborhoodPlane(width, height, surroundings, center),
                                    gpu_dag_test::FullSensor(width, height));
  auto document = test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::Aces20);
  gpu_dag_test::EnsureTestCameraProfile(document);
  auto* shadows = dynamic_cast<ShadowsModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(type_ids::Shadows()));
  auto* highlights = dynamic_cast<HighlightsModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(type_ids::Highlights()));
  EXPECT_NE(shadows, nullptr);
  EXPECT_NE(highlights, nullptr);
  shadows->SetValue(shadows_value);
  highlights->SetValue(highlights_value);
  auto plan = GraphCompiler::Compile(document, prepared.CompileSource(), RenderRequest{});
  CudaRenderDevice device;
  device.BeginRender();
  ExecuteCudaDevelop(device, plan, prepared, document);
  ExecuteCudaGeometryResample(device, plan);
  ExecuteCudaCameraColor(device, plan, document);
  const auto result = ExecuteCudaPrimaryGrade(device, plan, prepared, document);
  device.EndRender();
  device.WaitIdle();
  auto& texture = CudaSceneTexture(device, result.output_binding);
  std::vector<Rgba> pixels(static_cast<std::size_t>(width) * height);
  device.Workspace().Device().DownloadTexture2D(
      texture,
      std::span<std::byte>(reinterpret_cast<std::byte*>(pixels.data()),
                           pixels.size() * sizeof(Rgba)),
      device.CommandContext());
  return pixels[static_cast<std::size_t>(height / 2) * width + width / 2].r;
}

void WriteConstantRgbCube(const std::filesystem::path& path, float r, float g, float b) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path);
  out << "LUT_3D_SIZE 2\n";
  for (int i = 0; i < 8; ++i) {
    out << r << ' ' << g << ' ' << b << '\n';
  }
}

void WriteIdentityCube(const std::filesystem::path& path) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path);
  out << "LUT_3D_SIZE 2\n"
      << "0 0 0\n1 0 0\n0 1 0\n1 1 0\n"
      << "0 0 1\n1 0 1\n0 1 1\n1 1 1\n";
}

void ResetProductLookToIdentity(PipelineDocument& document) {
  auto* exposure = dynamic_cast<ExposureModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(type_ids::Exposure()));
  auto* saturation = dynamic_cast<SaturationModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(type_ids::Saturation()));
  auto* contrast = dynamic_cast<ContrastModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(type_ids::Contrast()));
  ASSERT_NE(exposure, nullptr);
  ASSERT_NE(saturation, nullptr);
  ASSERT_NE(contrast, nullptr);
  exposure->SetValue(0.0f);
  saturation->SetValue(1.0f);
  contrast->SetValue(0.0f);
  // The default look carries the Film-like curve (#898).
  auto* curve =
      dynamic_cast<CurveModel*>(document.PrimaryGrade()->FindAdjustmentByType(type_ids::Curve()));
  ASSERT_NE(curve, nullptr);
  CurveUpdate identity;
  identity.points = IdentityCurvePoints();
  curve->ApplyUpdate(identity);
}

class CudaPrimaryGradeFixture : public ::testing::Test {
 protected:
  // Direct RGB plus a stored dual-illuminant camera profile. Grade assertions
  // compare against develop.image after CameraColor, not camera RGB.
  void SetUp() override {
    if (!HasCudaDevice()) GTEST_SKIP() << "No CUDA device available.";
    prepared_ = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(16, 12),
                                              gpu_dag_test::FullSensor(16, 12));
    document_ = test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::Aces20);
    gpu_dag_test::EnsureTestCameraProfile(document_);
    ResetProductLookToIdentity(document_);
    plan_ = GraphCompiler::Compile(document_, prepared_.CompileSource(), RenderRequest{});
  }

  auto DownloadTexture(CudaBackend::Texture2D& texture) -> std::vector<Rgba> {
    std::vector<Rgba> pixels(static_cast<std::size_t>(texture.Width()) * texture.Height());
    device_.Workspace().Device().DownloadTexture2D(
        texture,
        std::span<std::byte>(reinterpret_cast<std::byte*>(pixels.data()),
                             pixels.size() * sizeof(Rgba)),
        device_.CommandContext());
    return pixels;
  }

  auto DownloadLive(const GraphValueId& id) -> std::vector<Rgba> {
    auto* lease = device_.Workspace().Images().Find(id);
    EXPECT_NE(lease, nullptr);
    if (lease == nullptr) {
      return {};
    }
    return DownloadTexture(lease->Texture());
  }

  auto DownloadBinding(const FrameSceneBinding& binding) -> std::vector<Rgba> {
    return DownloadTexture(CudaSceneTexture(device_, binding));
  }

  /**
   * @brief Pixels of the display transform before Post neighborhood writes.
   *
   * An odd Post count writes that result to the free work member, which remains
   * readable after the last Display write. An even count ends on Display, so the
   * transform result is the published display output only when Post count is 0.
   */
  auto CaptureDisplayBase(const FrameSceneBinding& grade_binding, std::uint32_t post_count)
      -> std::vector<Rgba> {
    if (post_count % 2 == 1) {
      const auto free_member = grade_binding.IsWorkImage() ? PeerOf(grade_binding.member)
                                                           : SceneWorkMember::Member0;
      return DownloadTexture(device_.Workspace().SceneWork().Member(free_member));
    }
    return last_output_pixels_;
  }

  /**
   * @brief Encode Develop through Color Grade and publish recorded image results.
   *
   * Direct RGB Develop allocates ExactRelease upload/linearize slabs and frees them
   * at last GPU use. Pass @p reset_counters_after_develop for Grade workspace-reuse
   * checks so those allocations are not counted as Grade or DRT pool growth.
   */
  auto Render(bool reset_counters_after_develop = false) -> CudaPrimaryGradeResult {
    device_.BeginRender();
    ExecuteCudaDevelop(device_, plan_, prepared_, document_);
    if (reset_counters_after_develop) {
      device_.Workspace().Device().ResetCounters();
    }
    ExecuteCudaGeometryResample(device_, plan_);
    ExecuteCudaCameraColor(device_, plan_, document_);
    auto result = ExecuteCudaPrimaryGrade(device_, plan_, prepared_, document_);
    device_.EndRender();
    device_.WaitIdle();
    last_output_id_      = result.output;
    last_output_pixels_  = DownloadBinding(result.output_binding);
    last_develop_pixels_ = DownloadLive(plan_.develop_output);
    if (plan_.FirstGrade() != nullptr) {
      last_grade_id_     = plan_.FirstGrade()->scene_output;
      last_grade_pixels_ = last_output_pixels_;
    }
    device_.PublishResults();
    return result;
  }

  auto RenderThroughDrtPost(bool reset_counters_after_develop = false) -> CudaDrtResult {
    device_.BeginRender();
    ExecuteCudaDevelop(device_, plan_, prepared_, document_);
    if (reset_counters_after_develop) {
      device_.Workspace().Device().ResetCounters();
    }
    ExecuteCudaGeometryResample(device_, plan_);
    ExecuteCudaCameraColor(device_, plan_, document_);
    auto grade         = ExecuteCudaPrimaryGrade(device_, plan_, prepared_, document_);
    last_grade_id_     = grade.output;
    last_grade_pixels_ = DownloadBinding(grade.output_binding);
    auto result        = ExecuteCudaDrt(device_, plan_, document_, grade.output_binding);
    device_.EndRender();
    device_.WaitIdle();
    last_output_id_           = result.output;
    last_output_pixels_       = DownloadLive(result.output);
    last_display_base_id_     = plan_.drt.scene_output;
    last_display_post_id_     = result.display_post;
    last_display_post_pixels_ = DownloadLive(result.display_post);
    last_display_base_pixels_ =
        CaptureDisplayBase(grade.output_binding, result.post_neighborhood_count);
    last_develop_pixels_    = DownloadLive(plan_.develop_output);
    device_.PublishResults();
    return result;
  }

  /// Render through Color Grade with @p record; keep the grade input in last_develop_pixels_ and
  /// the grade output in last_histogram_grade_pixels_.
  auto RenderWithHistogramRecord(CurveInputHistogramRecord& record) -> CudaPrimaryGradeResult {
    device_.BeginRender();
    ExecuteCudaDevelop(device_, plan_, prepared_, document_);
    ExecuteCudaGeometryResample(device_, plan_);
    ExecuteCudaCameraColor(device_, plan_, document_);
    const auto result = ExecuteCudaPrimaryGrade(device_, plan_, prepared_, document_, &record);
    device_.EndRender();
    device_.WaitIdle();
    last_develop_pixels_         = DownloadLive(plan_.develop_output);
    last_histogram_grade_pixels_ = DownloadBinding(result.output_binding);
    device_.PublishResults();
    return result;
  }

  /// Remove the Color adjustments (Curve through LMT) of the primary Grade and recompile, so the
  /// Local Laplacian stage is the last write of the Grade.
  void RemoveColorAdjustments() {
    auto* grade = document_.PrimaryGrade();
    ASSERT_NE(grade, nullptr);
    for (const auto& type : ColorGradeCompileOrder()) {
      if (ColorGradeCompileGroupOf(type) != ColorGradeCompileGroup::Color) {
        continue;
      }
      const auto* id = grade->FindAdjustmentIdByType(type);
      ASSERT_NE(id, nullptr) << type.Text();
      grade->RemoveAdjustment(AdjustmentInstanceId{*id});
    }
    plan_ = GraphCompiler::Compile(document_, prepared_.CompileSource(), RenderRequest{});
  }

  /// Counts of the curve input histogram of the primary Grade from one render.
  auto RenderCurveInputHistogram() -> std::vector<std::uint32_t> {
    CurveInputHistogramRecord record{document_.PrimaryGrade()->Id()};
    RenderWithHistogramRecord(record);
    const auto& extent = plan_.geometry.render_extent;
    EXPECT_TRUE(record.recorded);
    EXPECT_EQ(record.sample_count, CurveInputHistogramSampleCount(extent.width, extent.height));
    return ReadCurveInputHistogramCounts(device_, record.grade_id);
  }

  auto Download(const GraphValueId& id) -> std::vector<Rgba> {
    if (id == last_output_id_ && !last_output_pixels_.empty()) {
      return last_output_pixels_;
    }
    if (id == last_display_post_id_ && !last_display_post_pixels_.empty()) {
      return last_display_post_pixels_;
    }
    if (id == last_display_base_id_ && !last_display_base_pixels_.empty()) {
      return last_display_base_pixels_;
    }
    if (id == last_grade_id_ && !last_grade_pixels_.empty()) {
      return last_grade_pixels_;
    }
    if (id == plan_.develop_output && !last_develop_pixels_.empty()) {
      return last_develop_pixels_;
    }
    return DownloadLive(id);
  }

  template <class Model>
  auto ModelByType(const OperatorTypeId& type) -> Model& {
    IOperatorModel* found = document_.PrimaryGrade()->FindAdjustmentByType(type);
    if (found == nullptr && document_.Drt() != nullptr) {
      found = document_.Drt()->FindAdjustmentByType(type);
    }
    auto* model = dynamic_cast<Model*>(found);
    EXPECT_NE(model, nullptr);
    return *model;
  }

  void UseNeighborhoodPlane(std::uint32_t width, std::uint32_t height, float surroundings,
                            float center, const RenderRequest& request = {}) {
    prepared_ =
        RawInputLoader::FromDirectRgb(MakeNeighborhoodPlane(width, height, surroundings, center),
                                      gpu_dag_test::FullSensor(width, height));
    plan_ = GraphCompiler::Compile(document_, prepared_.CompileSource(), request);
  }

  /// Render the detail probe through DRT Post with one neighbor-grade setting.
  auto RenderNeighborGradeCase(const NeighborGradeCase& grade_case) -> std::vector<Rgba> {
    constexpr std::uint32_t width  = 64;
    constexpr std::uint32_t height = 48;
    prepared_     = RawInputLoader::FromDirectRgb(MakeDetailProbePlane(width, height),
                                                  gpu_dag_test::FullSensor(width, height));
    plan_         = GraphCompiler::Compile(document_, prepared_.CompileSource(), RenderRequest{});
    auto& sharpen = ModelByType<SharpenModel>(type_ids::Sharpen());
    sharpen.SetAmount(grade_case.sharpen_amount);
    sharpen.SetRadius(2.0f);
    sharpen.SetThreshold(0.0f);
    ModelByType<ClarityModel>(type_ids::Clarity()).SetValue(grade_case.clarity);
    const bool any_neighbor_grade = grade_case.sharpen_amount != 0.0f || grade_case.clarity != 0.0f;
    const auto result = RenderThroughDrtPost();
    EXPECT_EQ(result.post_neighborhood_count, any_neighbor_grade ? 1U : 0U)
        << grade_case.expected_file;
    return Download(result.display_post);
  }

  PreparedRawInput  prepared_;
  PipelineDocument  document_;
  ExecutionPlan     plan_;
  CudaRenderDevice  device_;
  GraphValueId      last_output_id_{NodeId{""}, PortId{"image"}};
  GraphValueId      last_grade_id_{NodeId{""}, PortId{"image"}};
  GraphValueId      last_display_post_id_{NodeId{""}, PortId{"image"}};
  GraphValueId      last_display_base_id_{NodeId{""}, PortId{"image"}};
  std::vector<Rgba> last_output_pixels_;
  std::vector<Rgba> last_grade_pixels_;
  std::vector<Rgba> last_display_post_pixels_;
  std::vector<Rgba> last_display_base_pixels_;
  std::vector<Rgba> last_develop_pixels_;
  std::vector<Rgba> last_histogram_grade_pixels_;
};

TEST_F(CudaPrimaryGradeFixture, CudaPrimaryGradeDefaultParametersPreserveDevelopOutput) {
  const auto result = Render();
  const auto input  = Download(plan_.develop_output);
  const auto output = Download(result.output);
  ASSERT_EQ(input.size(), output.size());
  std::size_t compared = 0;
  for (std::size_t i = 0; i < input.size(); ++i) {
    // Default grade is identity inside the unclamped AP1 unit cube. CameraColor
    // of Direct RGB can produce values > 1; those are outside this assertion.
    if (input[i].r < 0.0f || input[i].r > 1.0f || input[i].g < 0.0f || input[i].g > 1.0f ||
        input[i].b < 0.0f || input[i].b > 1.0f) {
      continue;
    }
    EXPECT_NEAR(output[i].r, input[i].r, 1.0e-6f);
    EXPECT_NEAR(output[i].g, input[i].g, 1.0e-6f);
    EXPECT_NEAR(output[i].b, input[i].b, 1.0e-6f);
    ++compared;
  }
  EXPECT_GT(compared, 0U);
  EXPECT_TRUE(plan_.Contains(GpuPassKind::CameraToAp1));
  EXPECT_TRUE(plan_.Contains(GpuPassKind::PrimaryColorGrade));
}

TEST_F(CudaPrimaryGradeFixture, DefaultCurvePreservesAcesccWorkingValuesWithoutClipping) {
  const auto result = Render();
  const auto input  = Download(plan_.develop_output);
  const auto output = Download(result.output);
  ASSERT_EQ(input.size(), output.size());
  for (std::size_t i = 0; i < input.size(); ++i) {
    EXPECT_NEAR(output[i].r, input[i].r, 1.0e-6f);
    EXPECT_NEAR(output[i].g, input[i].g, 1.0e-6f);
    EXPECT_NEAR(output[i].b, input[i].b, 1.0e-6f);
  }
}

TEST_F(CudaPrimaryGradeFixture, CudaExposurePatchChangesOnlyExposureParameterRange) {
  Render();
  auto& exposure = ModelByType<ExposureModel>(type_ids::Exposure());
  exposure.SetValue(1.0f);
  const ParameterSlotKey exposure_key{document_.PrimaryGrade()->Id(),
                                      AdjustmentInstanceId{"grade.primary.exposure"}};
  const auto             exposure_binding = device_.Workspace().Parameters().Binding(exposure_key);
  device_.Workspace().Device().ResetCounters();
  Render();
  const auto& ranges = device_.Workspace().Device().LastHostToDeviceRanges();
  EXPECT_TRUE(std::ranges::any_of(ranges, [&](const ByteRange& range) {
    return range.offset == exposure_binding.offset && range.size == exposure_binding.size;
  }));
  EXPECT_EQ(device_.Workspace().Parameters().AppliedRevision(exposure_key), exposure.Revision());
}

TEST_F(CudaPrimaryGradeFixture, CudaGradeParameterBindDoesNotCopyFullDto) {
  OperatorModelFullDtoCopyCount::Reset();
  (void)Render();
  EXPECT_EQ(OperatorModelFullDtoCopyCount::Peek(), 0);
  ModelByType<ExposureModel>(type_ids::Exposure()).SetValue(1.0f);
  OperatorModelFullDtoCopyCount::Reset();
  (void)Render();
  EXPECT_EQ(OperatorModelFullDtoCopyCount::Peek(), 0);
}

TEST_F(CudaPrimaryGradeFixture, CudaCameraColorPackedWriteDoesNotCopyFullDto) {
  device_.BeginRender();
  ExecuteCudaDevelop(device_, plan_, prepared_, document_);
  ExecuteCudaGeometryResample(device_, plan_);
  OperatorModelFullDtoCopyCount::Reset();
  ExecuteCudaCameraColor(device_, plan_, document_);
  device_.EndRender();
  device_.WaitIdle();
  EXPECT_EQ(OperatorModelFullDtoCopyCount::Peek(), 0);
}

TEST_F(CudaPrimaryGradeFixture, CudaDrtPackedWriteDoesNotCopyFullDto) {
  OperatorModelFullDtoCopyCount::Reset();
  (void)RenderThroughDrtPost();
  EXPECT_EQ(OperatorModelFullDtoCopyCount::Peek(), 0);
}

TEST_F(CudaPrimaryGradeFixture, CudaCat02WhiteBalanceAtAp1WhiteLeavesPixelsUnchanged) {
  auto& wb = ModelByType<Cat02WhiteBalanceModel>(type_ids::Cat02WhiteBalance());
  wb.ApplyUpdate(
      Cat02WhiteBalanceUpdate{std::nullopt, kCat02DefaultTemperature, kCat02DefaultTint});
  const auto result = Render();
  const auto input  = Download(plan_.develop_output);
  const auto output = Download(result.output);
  ASSERT_FALSE(output.empty());
  EXPECT_NEAR(output.front().r, input.front().r, 1.0e-6f);
  EXPECT_NEAR(output.front().g, input.front().g, 1.0e-6f);
  EXPECT_NEAR(output.front().b, input.front().b, 1.0e-6f);
}

TEST_F(CudaPrimaryGradeFixture, CudaCat02WhiteBalanceMaskedSampleMatchesFullAdjustmentAtMaskOne) {
  auto& wb = ModelByType<Cat02WhiteBalanceModel>(type_ids::Cat02WhiteBalance());
  wb.SetTemperature(3200.0f);
  document_.PrimaryGrade()->SetMix(1.0f);
  const auto full = Download(Render().output);
  document_.PrimaryGrade()->SetMix(0.5f);
  const auto half   = Download(Render().output);
  const auto source = Download(plan_.develop_output);
  ASSERT_FALSE(full.empty());
  EXPECT_GT(std::fabs(full.front().r - source.front().r), 1.0e-3f);
  EXPECT_NEAR(half.front().r, (full.front().r + source.front().r) * 0.5f, 1.0e-5f);
  EXPECT_NEAR(half.front().b, (full.front().b + source.front().b) * 0.5f, 1.0e-5f);
}

TEST_F(CudaPrimaryGradeFixture, CudaCat02WhiteBalanceMatchesLinearAp1MatrixReference) {
  auto& wb = ModelByType<Cat02WhiteBalanceModel>(type_ids::Cat02WhiteBalance());
  wb.ApplyUpdate(Cat02WhiteBalanceUpdate{std::nullopt, 4300.0f, 20.0f});
  // Isolate CAT02: the other point adjustments stay at identity.
  ModelByType<ContrastModel>(type_ids::Contrast()).SetValue(0.0f);
  const auto result = Render();
  const auto input  = Download(plan_.develop_output);
  const auto output = Download(result.output);
  ASSERT_EQ(input.size(), output.size());
  ASSERT_FALSE(input.empty());
  const auto matrix = BuildAp1Cat02WhiteBalanceMatrix(4300.0, 20.0);
  const auto decode = [](float v) {
    constexpr float kA = 9.72f;
    constexpr float kB = 17.52f;
    if (v < (-16.0f + kA) / kB) return v - (-16.0f + kA) / kB;
    if (v <= (-15.0f + kA) / kB) return (std::exp2(v * kB - kA) - 0.0000152587890625f) * 2.0f;
    return std::exp2(v * kB - kA);
  };
  for (std::size_t i = 0; i < input.size(); i += 97) {
    const float r = decode(input[i].r);
    const float g = decode(input[i].g);
    const float b = decode(input[i].b);
    const float expected[3] = {matrix[0] * r + matrix[1] * g + matrix[2] * b,
                               matrix[3] * r + matrix[4] * g + matrix[5] * b,
                               matrix[6] * r + matrix[7] * g + matrix[8] * b};
    const float actual[3]   = {decode(output[i].r), decode(output[i].g), decode(output[i].b)};
    for (int channel = 0; channel < 3; ++channel) {
      EXPECT_NEAR(actual[channel], expected[channel],
                  1.0e-4f * std::max(1.0f, std::fabs(expected[channel])))
          << "pixel " << i << " channel " << channel;
    }
  }
}

TEST_F(CudaPrimaryGradeFixture, CudaPointAdjustmentsExecuteInFixedCompileOrder) {
  // Exposure before contrast is intentionally non-commutative around the 18% grey pivot.
  ModelByType<ExposureModel>(type_ids::Exposure()).SetValue(1.0f);
  ModelByType<ContrastModel>(type_ids::Contrast()).SetValue(100.0f);
  const auto output = Download(Render().output);
  const auto input  = Download(plan_.develop_output);
  ASSERT_FALSE(output.empty());
  const float offset   = 1.0f / 17.52f;
  const auto  expected = oklab_contrast_reference::ApplyContrastAcescc(
      {input.front().r + offset, input.front().g + offset, input.front().b + offset}, 100.0f);
  EXPECT_LT(oklab_contrast_reference::RelativeLinearError(
                {output.front().r, output.front().g, output.front().b}, expected),
            kContrastRelativeLinearTolerance);
}

TEST_F(CudaPrimaryGradeFixture, CudaContrastMatchesOkLabLightnessReferenceForEveryPixel) {
  for (const float contrast : {40.0f, -40.0f, 100.0f}) {
    ModelByType<ContrastModel>(type_ids::Contrast()).SetValue(contrast);
    const auto output = Download(Render().output);
    const auto input  = Download(plan_.develop_output);
    ASSERT_EQ(input.size(), output.size());
    ASSERT_FALSE(output.empty());
    for (std::size_t i = 0; i < input.size(); ++i) {
      const auto expected = oklab_contrast_reference::ApplyContrastAcescc(
          {input[i].r, input[i].g, input[i].b}, contrast);
      ASSERT_LT(oklab_contrast_reference::RelativeLinearError(
                    {output[i].r, output[i].g, output[i].b}, expected),
                kContrastRelativeLinearTolerance)
          << contrast << " @ " << i;
    }
  }
}

TEST_F(CudaPrimaryGradeFixture, CudaWhitesAndBlacksMatchToneZoneReferenceForEveryPixel) {
  for (const bool whites : {true, false}) {
    for (const float value : {-100.0f, -35.0f, 35.0f, 100.0f}) {
      ModelByType<WhiteModel>(type_ids::White()).SetValue(whites ? value : 0.0f);
      ModelByType<BlackModel>(type_ids::Black()).SetValue(whites ? 0.0f : value);
      const auto output = Download(Render().output);
      const auto input  = Download(plan_.develop_output);
      ASSERT_EQ(input.size(), output.size());
      ASSERT_FALSE(output.empty());
      for (std::size_t i = 0; i < input.size(); ++i) {
        const auto expected =
            tone_zone_reference::ApplyAcescc({input[i].r, input[i].g, input[i].b}, value, whites);
        ASSERT_NEAR(output[i].r, expected[0], 2.0e-5f) << value << " @ " << i;
        ASSERT_NEAR(output[i].g, expected[1], 2.0e-5f) << value << " @ " << i;
        ASSERT_NEAR(output[i].b, expected[2], 2.0e-5f) << value << " @ " << i;
      }
    }
  }
}

TEST_F(CudaPrimaryGradeFixture, CudaCurveMatchesSplineReferenceForThreeAndSixteenPoints) {
  (void)Render();
  const auto input = Download(plan_.develop_output);
  ASSERT_FALSE(input.empty());
  const auto range = tone_curve_test::RgbValueRange(input);
  auto&      curve = ModelByType<CurveModel>(type_ids::Curve());
  for (const std::size_t count : {std::size_t{3}, std::size_t{16}}) {
    curve.SetPoints(tone_curve_test::LiftedMidtonePoints(count, range.low, range.high));
    const auto spline = tone_curve::SolveToneCurveSpline(curve.Points());
    const auto output = Download(Render().output);
    ASSERT_EQ(output.size(), input.size());
    EXPECT_LT(tone_curve_test::MaxCurveError(input, output, spline),
              tone_curve_test::kGpuCurveTolerance)
        << count << " points";
  }
}

TEST_F(CudaPrimaryGradeFixture, CudaChannelCurvesMatchSplineReferenceForRedAloneAndRgbWithBlue) {
  (void)Render();
  const auto input = Download(plan_.develop_output);
  ASSERT_FALSE(input.empty());
  const auto range = tone_curve_test::RgbValueRange(input);
  auto&      curve = ModelByType<CurveModel>(type_ids::Curve());

  // A red curve alone: the green and blue channels stay as they are.
  CurveUpdate red_alone;
  red_alone.red = tone_curve_test::LiftedMidtonePoints(5, range.low, range.high);
  curve.ApplyUpdate(red_alone);
  const auto red_output = Download(Render().output);
  ASSERT_EQ(red_output.size(), input.size());
  EXPECT_LT(tone_curve_test::MaxCurveSetError(input, red_output,
                                              tone_curve_test::SolveCurveSplines(curve)),
            tone_curve_test::kGpuCurveTolerance)
      << "red curve alone";

  // The RGB curve together with a blue curve: blue gets the RGB curve, then the blue curve.
  CurveUpdate rgb_with_blue;
  rgb_with_blue.red    = IdentityCurvePoints();
  rgb_with_blue.points = tone_curve_test::LiftedMidtonePoints(4, range.low, range.high);
  rgb_with_blue.blue   = tone_curve_test::LiftedMidtonePoints(6, range.low, range.high, -0.15f);
  curve.ApplyUpdate(rgb_with_blue);
  const auto blue_output = Download(Render().output);
  ASSERT_EQ(blue_output.size(), input.size());
  EXPECT_LT(tone_curve_test::MaxCurveSetError(input, blue_output,
                                              tone_curve_test::SolveCurveSplines(curve)),
            tone_curve_test::kGpuCurveTolerance)
      << "RGB curve with a blue curve";
}

TEST_F(CudaPrimaryGradeFixture, CudaCurveInputHistogramCountsTheGradeInputOnTheCurveAxis) {
  // A curve that is not the identity: the histogram counts the curve input, not its output.
  auto&       curve = ModelByType<CurveModel>(type_ids::Curve());
  CurveUpdate s_curve;
  s_curve.points = tone_curve_test::LiftedMidtonePoints(5, 0.1f, 0.9f);
  curve.ApplyUpdate(s_curve);

  const auto  counts = RenderCurveInputHistogram();
  const auto& extent = plan_.geometry.render_extent;
  ASSERT_FALSE(last_develop_pixels_.empty());
  EXPECT_EQ(counts, curve_histogram_test::ReferenceCounts(last_develop_pixels_, extent.width,
                                                          extent.height));
  EXPECT_EQ(device_.PassStats().curve_input_histogram_execute, 1U);
}

TEST_F(CudaPrimaryGradeFixture, CudaCurveInputHistogramSamplesEveryStepPixelsOfALargeInput) {
  constexpr std::uint32_t width  = 2100;
  constexpr std::uint32_t height = 5;
  prepared_ = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(width, height),
                                            gpu_dag_test::FullSensor(width, height));
  plan_     = GraphCompiler::Compile(document_, prepared_.CompileSource(), RenderRequest{});
  ASSERT_EQ(plan_.geometry.render_extent.width, width);
  ASSERT_EQ(plan_.geometry.render_extent.height, height);
  ASSERT_EQ(CurveInputHistogramSampleStep(width, height), 3U);

  const auto counts = RenderCurveInputHistogram();
  EXPECT_EQ(counts, curve_histogram_test::ReferenceCounts(last_develop_pixels_, width, height));
}

TEST_F(CudaPrimaryGradeFixture, CudaCurveInputHistogramIgnoresCurveEditsAndFollowsExposure) {
  const auto  identity_curve = RenderCurveInputHistogram();
  const auto  input          = last_develop_pixels_;
  const auto& extent         = plan_.geometry.render_extent;

  auto&       curve          = ModelByType<CurveModel>(type_ids::Curve());
  CurveUpdate edit;
  edit.points = tone_curve_test::LiftedMidtonePoints(6, 0.05f, 0.95f, -0.25f);
  edit.blue   = tone_curve_test::LiftedMidtonePoints(4, 0.2f, 0.8f);
  curve.ApplyUpdate(edit);
  EXPECT_EQ(RenderCurveInputHistogram(), identity_curve) << "a curve edit changed the histogram";

  ModelByType<ExposureModel>(type_ids::Exposure()).SetValue(1.0f);
  const auto exposed = RenderCurveInputHistogram();
  EXPECT_NE(exposed, identity_curve);
  curve_histogram_test::ExpectCountsOfShiftedPixels(exposed, input, extent.width, extent.height,
                                                    1.0f / CE_ACESCC_B, "Exposure +1");
}

TEST_F(CudaPrimaryGradeFixture, CudaCurveInputHistogramCountsTheLocalToneOutput) {
  // Issue #900: Shadows runs before the Curve, so the curve input is the LLF output. With the
  // Color adjustments neutral, the Grade output is that image.
  ModelByType<ShadowsModel>(type_ids::Shadows()).SetValue(60.0f);
  const auto  local_tone_output = Download(Render().output);
  const auto& extent            = plan_.geometry.render_extent;

  auto&       curve             = ModelByType<CurveModel>(type_ids::Curve());
  CurveUpdate s_curve;
  s_curve.points = tone_curve_test::LiftedMidtonePoints(5, 0.1f, 0.9f);
  curve.ApplyUpdate(s_curve);
  const auto counts = RenderCurveInputHistogram();
  ASSERT_NE(
      curve_histogram_test::ReferenceCounts(local_tone_output, extent.width, extent.height),
      curve_histogram_test::ReferenceCounts(last_develop_pixels_, extent.width, extent.height))
      << "Shadows must change the bins of this input";
  curve_histogram_test::ExpectCountsOfShiftedPixels(counts, local_tone_output, extent.width,
                                                    extent.height, 0.0f, "Shadows 60");
}

TEST_F(CudaPrimaryGradeFixture, CudaCurveInputHistogramOfAFinalLocalToneStageReadsItBeforeTheMix) {
  RemoveColorAdjustments();
  ModelByType<ShadowsModel>(type_ids::Shadows()).SetValue(60.0f);
  const auto  full     = Download(Render().output);
  const auto& extent   = plan_.geometry.render_extent;
  const auto  full_mix = RenderCurveInputHistogram();
  EXPECT_EQ(full_mix, curve_histogram_test::ReferenceCounts(full, extent.width, extent.height));
  const auto input = last_develop_pixels_;

  document_.PrimaryGrade()->SetMix(0.5f);
  const auto plain = Download(Render().output);
  EXPECT_EQ(RenderCurveInputHistogram(), full_mix) << "the mix changed the curve input";

  // The histogram render writes the unmixed LLF output and mixes in a pass without commands.
  CurveInputHistogramRecord record{document_.PrimaryGrade()->Id()};
  const auto                result = RenderWithHistogramRecord(record);
  EXPECT_EQ(result.local_tone_pass_count, 1U);
  EXPECT_EQ(result.pointwise_dispatch_count, 2U);
  ASSERT_EQ(last_histogram_grade_pixels_.size(), plain.size());
  ASSERT_EQ(input.size(), plain.size());
  for (std::size_t i = 0; i < plain.size(); ++i) {
    for (const auto channel : {&Rgba::r, &Rgba::g, &Rgba::b}) {
      EXPECT_NEAR(last_histogram_grade_pixels_[i].*channel, plain[i].*channel, 1.0e-5f)
          << "pixel " << i;
      EXPECT_NEAR(plain[i].*channel, 0.5f * (input[i].*channel + full[i].*channel), 1.0e-5f)
          << "pixel " << i;
    }
  }
}

TEST_F(CudaPrimaryGradeFixture, CudaRenderWithoutAHistogramRequestRecordsNoHistogram) {
  (void)Render();
  EXPECT_EQ(device_.PassStats().curve_input_histogram_execute, 0U);
  EXPECT_EQ(device_.Workspace().Values().Find(
                CurveInputHistogramCountsId(document_.PrimaryGrade()->Id())),
            nullptr);

  // A request for a Grade that the plan does not have records nothing.
  CurveInputHistogramRecord missing{NodeId{"grade.missing"}};
  RenderWithHistogramRecord(missing);
  EXPECT_FALSE(missing.recorded);
  EXPECT_EQ(device_.PassStats().curve_input_histogram_execute, 0U);
}

TEST_F(CudaPrimaryGradeFixture, CudaHlsHueAdjustmentChangesGradePixels) {
  const auto identity = Download(Render().output);
  auto&      hls      = ModelByType<HlsModel>(type_ids::Hls());
  auto       table    = hls.AdjustmentTable();
  table[0].h          = 0.1f;
  HlsUpdate update;
  update.hls_adj_table = table;
  hls.ApplyUpdate(update);

  const auto adjusted = Download(Render().output);
  ASSERT_EQ(identity.size(), adjusted.size());
  bool changed = false;
  for (std::size_t i = 0; i < identity.size(); ++i) {
    if (std::fabs(identity[i].r - adjusted[i].r) > 1.0e-5f ||
        std::fabs(identity[i].g - adjusted[i].g) > 1.0e-5f ||
        std::fabs(identity[i].b - adjusted[i].b) > 1.0e-5f) {
      changed = true;
      break;
    }
  }
  EXPECT_TRUE(changed);
}

TEST_F(CudaPrimaryGradeFixture, CudaSharpenUsesSurroundingPixelsForUnsharpMask) {
  constexpr std::uint32_t width  = 64;
  constexpr std::uint32_t height = 64;
  UseNeighborhoodPlane(width, height, 0.18f, 0.55f);
  auto& sharpen = ModelByType<SharpenModel>(type_ids::Sharpen());
  sharpen.SetAmount(100.0f);
  sharpen.SetRadius(3.0f);
  sharpen.SetThreshold(0.0f);

  const auto result         = RenderThroughDrtPost();
  const auto output         = Download(result.display_post);
  const auto input          = Download(plan_.drt.scene_output);
  const auto center         = static_cast<std::size_t>(height / 2) * width + width / 2;
  const auto neighbor_index = center - 1;
  const auto far_index      = static_cast<std::size_t>(height / 2) * width + 2;
  ASSERT_EQ(input.size(), output.size());
  EXPECT_EQ(result.post_neighborhood_count, 1U);
  EXPECT_GT(output[center].r, input[center].r);
  EXPECT_LT(output[neighbor_index].r, input[neighbor_index].r);
  EXPECT_NEAR(output[far_index].r, input[far_index].r, 1.0e-6f);
}

TEST_F(CudaPrimaryGradeFixture, CudaSharpenDarkRingFollowsPreviewResolution) {
  // Radius 4 is 12 taps at 1:1 and 6 taps at render_scale 0.5. Offset 10 sits between those
  // radii, so an unscaled kernel would still darken the half-res probe.
  constexpr std::uint32_t width   = 128;
  constexpr std::uint32_t height  = 128;
  auto&                   sharpen = ModelByType<SharpenModel>(type_ids::Sharpen());
  sharpen.SetRadius(4.0f);
  sharpen.SetThreshold(0.0f);

  UseNeighborhoodPlane(width, height, 0.18f, 0.55f);
  sharpen.SetAmount(0.0f);
  const auto full_identity = Download(RenderThroughDrtPost().display_post);
  sharpen.SetAmount(100.0f);
  const auto full_sharpened = Download(RenderThroughDrtPost().display_post);
  const auto full_near      = static_cast<std::size_t>(height / 2) * width + width / 2 + 1U;
  ASSERT_EQ(full_identity.size(), full_sharpened.size());
  EXPECT_GT(full_identity[full_near].r - full_sharpened[full_near].r, 1.0e-4f);

  RenderRequest half_request;
  half_request.resolution.render_scale = 0.5f;
  UseNeighborhoodPlane(width, height, 0.18f, 0.55f, half_request);
  sharpen.SetAmount(0.0f);
  const auto half_identity = Download(RenderThroughDrtPost().display_post);
  sharpen.SetAmount(100.0f);
  const auto half_result    = RenderThroughDrtPost();
  const auto half_sharpened = Download(half_result.display_post);
  ASSERT_EQ(half_identity.size(), static_cast<std::size_t>(64) * 64);
  const auto half_near = static_cast<std::size_t>(32) * 64U + 32U + 1U;
  const auto half_far  = static_cast<std::size_t>(32) * 64U + 32U + 10U;
  EXPECT_EQ(half_result.post_neighborhood_count, 1U);
  EXPECT_GT(half_identity[half_near].r - half_sharpened[half_near].r, 1.0e-5f);
  EXPECT_NEAR(half_sharpened[half_far].r, half_identity[half_far].r, 2.0e-3f);
}

TEST_F(CudaPrimaryGradeFixture, CudaClarityDarkensDisplaySurroundingsAcrossLargeRadius) {
  constexpr std::uint32_t width  = 96;
  constexpr std::uint32_t height = 96;
  UseNeighborhoodPlane(width, height, 0.22f, 0.48f);
  ModelByType<ClarityModel>(type_ids::Clarity()).SetValue(80.0f);

  const auto result         = RenderThroughDrtPost();
  const auto output         = Download(result.display_post);
  const auto input          = Download(plan_.drt.scene_output);
  const auto center         = static_cast<std::size_t>(height / 2) * width + width / 2;
  const auto neighbor_index = center - 1;
  const auto far_index      = static_cast<std::size_t>(height / 2) * width + 1;
  ASSERT_EQ(input.size(), output.size());
  EXPECT_EQ(result.post_neighborhood_count, 1U);
  EXPECT_GE(output[center].r, input[center].r);
  EXPECT_LT(output[neighbor_index].r, input[neighbor_index].r);
  EXPECT_NEAR(output[far_index].r, input[far_index].r, 1.0e-6f);
}

TEST_F(CudaPrimaryGradeFixture, CudaHalationSpreadsRedLightIntoDarkNeighbors) {
  constexpr std::uint32_t width  = 64;
  constexpr std::uint32_t height = 64;
  UseNeighborhoodPlane(width, height, 0.02f, 1.0f);
  ModelByType<HalationModel>(type_ids::Halation()).SetValue(1.0f);

  const auto result         = RenderThroughDrtPost();
  const auto output         = Download(result.display_post);
  const auto input          = Download(plan_.drt.scene_output);
  const auto center         = static_cast<std::size_t>(height / 2) * width + width / 2;
  const auto neighbor_index = center - 1;
  const auto far_index      = static_cast<std::size_t>(height / 2) * width + 2;
  ASSERT_EQ(input.size(), output.size());
  EXPECT_EQ(result.post_neighborhood_count, 1U);
  const float red_spill   = output[neighbor_index].r - input[neighbor_index].r;
  const float green_spill = output[neighbor_index].g - input[neighbor_index].g;
  EXPECT_GT(red_spill, 1.0e-4f);
  EXPECT_GT(red_spill, green_spill * 5.0f);
  EXPECT_NEAR(output[far_index].r, input[far_index].r, 1.0e-6f);
}

TEST_F(CudaPrimaryGradeFixture, CudaFilmGrainStrengthScalesDeterministicDensityVariation) {
  constexpr std::uint32_t width  = 64;
  constexpr std::uint32_t height = 64;
  UseNeighborhoodPlane(width, height, 0.35f, 0.35f);
  auto& grain = ModelByType<FilmGrainModel>(type_ids::FilmGrain());

  grain.SetValue(0.25f);
  const auto low   = Download(RenderThroughDrtPost().display_post);
  const auto input = Download(plan_.drt.scene_output);
  grain.SetValue(0.75f);
  const auto high       = Download(RenderThroughDrtPost().display_post);
  const auto high_again = Download(RenderThroughDrtPost().display_post);
  ASSERT_EQ(input.size(), high.size());

  double low_energy  = 0.0;
  double high_energy = 0.0;
  for (std::size_t index = 0; index < input.size(); ++index) {
    low_energy += std::pow(static_cast<double>(low[index].r - input[index].r), 2.0);
    high_energy += std::pow(static_cast<double>(high[index].r - input[index].r), 2.0);
    EXPECT_FLOAT_EQ(high[index].r, high_again[index].r);
    EXPECT_FLOAT_EQ(high[index].g, high_again[index].g);
    EXPECT_FLOAT_EQ(high[index].b, high_again[index].b);
  }
  EXPECT_GT(high_energy, low_energy * 6.0);
}

TEST_F(CudaPrimaryGradeFixture, CudaFilmGrainColourIsWarmCoolWithTheQuietestGreen) {
  // film_grain_post.h: the channel correlation and ratio of the 5207 scans of #660.
  constexpr std::uint32_t width  = 128;
  constexpr std::uint32_t height = 128;
  UseNeighborhoodPlane(width, height, 0.35f, 0.35f);
  ModelByType<FilmGrainModel>(type_ids::FilmGrain()).SetValue(0.6f);
  const auto output = Download(RenderThroughDrtPost().display_post);
  const auto input  = Download(plan_.drt.scene_output);
  const auto colour = film_grain_test::MeasureGrainResidualColour(input, output);
  EXPECT_LT(colour.correlation_rb, colour.correlation_rg - 0.08);
  EXPECT_LT(colour.correlation_rb, colour.correlation_gb - 0.08);
  EXPECT_GT(colour.warm_cool_share, 1.8 * colour.green_magenta_share);
  EXPECT_LT(colour.std_dev[1], colour.std_dev[0]);
  EXPECT_LT(colour.std_dev[1], colour.std_dev[2]);
  // Grain that darkens is cool, so cyan grain is not brighter than its surround.
  EXPECT_GT(colour.lightness_warmth_correlation, 0.05);
}

TEST_F(CudaPrimaryGradeFixture, CudaFilmGrainAtStrengthZeroRunsNoPostPass) {
  constexpr std::uint32_t width  = 64;
  constexpr std::uint32_t height = 64;
  UseNeighborhoodPlane(width, height, 0.35f, 0.35f);
  auto& grain = ModelByType<FilmGrainModel>(type_ids::FilmGrain());
  grain.SetValue(0.0f);
  const auto off = RenderThroughDrtPost();
  EXPECT_EQ(off.post_neighborhood_count, 0U);
  const auto off_pixels = Download(off.display_post);
  const auto base       = Download(plan_.drt.scene_output);
  ASSERT_EQ(off_pixels.size(), base.size());
  for (std::size_t index = 0; index < base.size(); ++index) {
    ASSERT_EQ(off_pixels[index].r, base[index].r);
    ASSERT_EQ(off_pixels[index].g, base[index].g);
    ASSERT_EQ(off_pixels[index].b, base[index].b);
  }
  grain.SetValue(0.5f);
  EXPECT_EQ(RenderThroughDrtPost().post_neighborhood_count, 1U);
}

TEST_F(CudaPrimaryGradeFixture, CudaNeighborStagesReuseWorkspaceTexturesAfterFirstRender) {
  ModelByType<ClarityModel>(type_ids::Clarity()).SetValue(20.0f);
  ModelByType<SharpenModel>(type_ids::Sharpen()).SetAmount(10.0f);
  ModelByType<HalationModel>(type_ids::Halation()).SetValue(0.4f);
  ModelByType<FilmGrainModel>(type_ids::FilmGrain()).SetValue(0.3f);
  (void)RenderThroughDrtPost();

  device_.Workspace().Device().ResetCounters();
  (void)RenderThroughDrtPost(true);
  EXPECT_EQ(device_.Workspace().Device().MallocCount(), 0U);
  EXPECT_EQ(device_.Workspace().Device().FreeCount(), 0U);
}

TEST_F(CudaPrimaryGradeFixture, CudaLocalTonePyramidBuffersReuseAcrossViewportChanges) {
  ModelByType<ShadowsModel>(type_ids::Shadows()).SetValue(25.0f);
  const auto    first = Render();
  RenderRequest request;
  request.view.visible_rect_in_edit_space = {0.1f, 0.1f, 0.8f, 0.8f};
  plan_             = GraphCompiler::Compile(document_, prepared_.CompileSource(), request);
  const auto second = Render();
  EXPECT_NE(first.local_tone_reference_resource_id, 0U);
  EXPECT_EQ(first.local_tone_reference_resource_id, second.local_tone_reference_resource_id);
  EXPECT_TRUE(first.local_tone_rebuilt_reference);
  EXPECT_FALSE(first.local_tone_sampled_canonical_reference);
  EXPECT_FALSE(second.local_tone_rebuilt_reference);
  EXPECT_TRUE(second.local_tone_sampled_canonical_reference);
}

TEST_F(CudaPrimaryGradeFixture, CudaLlfSliderEditReusesCanonicalSourceAndRebuildsResult) {
  ModelByType<ShadowsModel>(type_ids::Shadows()).SetValue(25.0f);
  const auto first            = Render();
  const auto source_id        = LocalToneSourceId(document_.PrimaryGrade()->Id());
  const auto result_id        = LocalToneResultId(document_.PrimaryGrade()->Id());
  const auto first_source_rev = device_.Workspace().Images().PublishedRevision(source_id);
  const auto first_result_rev = device_.Workspace().Images().PublishedRevision(result_id);
  ASSERT_TRUE(first.local_tone_rebuilt_reference);
  ASSERT_NE(first_source_rev, 0U);

  ModelByType<ShadowsModel>(type_ids::Shadows()).SetValue(70.0f);
  const auto second = Render();
  EXPECT_TRUE(second.local_tone_rebuilt_reference);
  EXPECT_FALSE(second.local_tone_sampled_canonical_reference);
  EXPECT_EQ(second.local_tone_reference_resource_id, first.local_tone_reference_resource_id);
  EXPECT_EQ(device_.Workspace().Images().PublishedRevision(source_id), first_source_rev);
  EXPECT_NE(device_.Workspace().Images().PublishedRevision(result_id), first_result_rev);
  EXPECT_EQ(device_.Workspace().Images().PublishedRevision(result_id),
            device_.Workspace().ResultInvalidation().RequiredRevision(result_id));
}

TEST_F(CudaPrimaryGradeFixture, CudaLlfFailedSubmissionDoesNotPublishCanonicalPlanes) {
  ModelByType<ShadowsModel>(type_ids::Shadows()).SetValue(65.0f);
  const auto first = Render();
  ASSERT_TRUE(first.local_tone_rebuilt_reference);
  const auto source_id          = LocalToneSourceId(document_.PrimaryGrade()->Id());
  const auto result_id          = LocalToneResultId(document_.PrimaryGrade()->Id());
  const auto source_rev         = device_.Workspace().Images().PublishedRevision(source_id);
  const auto result_rev         = device_.Workspace().Images().PublishedRevision(result_id);
  const auto source_resource_id = first.local_tone_reference_resource_id;

  auto       failed_plan        = plan_;
  // Corrupting geometry would also change the canonical LLF identity, which
  // legitimately drops the published planes before the failure. An out-of-range
  // stage fails submission while leaving every image identity untouched.
  failed_plan.grade_nodes[0].stages[0].begin = 0xFFFFU;
  device_.BeginRender();
  ExecuteCudaDevelop(device_, failed_plan, prepared_, document_);
  ExecuteCudaGeometryResample(device_, failed_plan);
  ExecuteCudaCameraColor(device_, failed_plan, document_);
  EXPECT_THROW((void)ExecuteCudaPrimaryGrade(device_, failed_plan, prepared_, document_),
               std::runtime_error);
  device_.CancelRender();

  EXPECT_EQ(device_.Workspace().Images().PublishedRevision(source_id), source_rev);
  EXPECT_EQ(device_.Workspace().Images().PublishedRevision(result_id), result_rev);

  const auto recovered = Render();
  EXPECT_FALSE(recovered.local_tone_rebuilt_reference);
  EXPECT_TRUE(recovered.local_tone_sampled_canonical_reference);
  EXPECT_EQ(recovered.local_tone_reference_resource_id, source_resource_id);
}

TEST_F(CudaPrimaryGradeFixture, CudaLocalToneUsesWorkspaceInsteadOfPrivateAllocation) {
  ModelByType<HighlightsModel>(type_ids::Highlights()).SetValue(-30.0f);
  const auto result = Render();
  EXPECT_NE(result.local_tone_reference_resource_id, 0U);
  const auto* source =
      device_.Workspace().Images().Find(LocalToneSourceId(document_.PrimaryGrade()->Id()));
  const auto* result_image =
      device_.Workspace().Images().Find(LocalToneResultId(document_.PrimaryGrade()->Id()));
  ASSERT_NE(source, nullptr);
  ASSERT_NE(result_image, nullptr);
  EXPECT_GT(source->Texture().Bytes(), sizeof(float));
  EXPECT_EQ(source->Texture().Bytes(), result_image->Texture().Bytes());
  EXPECT_EQ(device_.Workspace().Values().Find(document_.PrimaryGrade()->Id(),
                                              PortId{"local_tone.source.1"}),
            nullptr);
  EXPECT_EQ(device_.Workspace().Images().Find(
                GraphValueId{document_.PrimaryGrade()->Id(), PortId{"local_tone.source.1"}}),
            nullptr);
  device_.Workspace().Device().ResetCounters();
  (void)Render(true);
  EXPECT_EQ(device_.Workspace().Device().MallocCount(), 0U);
  EXPECT_EQ(device_.Workspace().Device().FreeCount(), 0U);
}

TEST_F(CudaPrimaryGradeFixture, CudaColorGradeSecondRenderCreatesNoGpuAllocation) {
  Render();
  device_.Workspace().Device().ResetCounters();
  Render(true);
  EXPECT_EQ(device_.Workspace().Device().MallocCount(), 0U);
  EXPECT_EQ(device_.Workspace().Device().FreeCount(), 0U);
}

TEST_F(CudaPrimaryGradeFixture,
       MovingAdjustmentKeepsFixedCompileOrderWithoutChangingOtherParameters) {
  auto& grade = *document_.PrimaryGrade();
  ModelByType<ExposureModel>(type_ids::Exposure()).SetValue(1.0f);
  ModelByType<ContrastModel>(type_ids::Contrast()).SetValue(100.0f);
  const auto before         = Download(Render().output);
  const auto exposure_id    = AdjustmentInstanceId{"grade.primary.exposure"};
  const auto contrast_id    = AdjustmentInstanceId{"grade.primary.contrast"};
  const auto contrast_index = [&] {
    for (std::size_t i = 0; i < grade.AdjustmentCount(); ++i) {
      if (grade.AdjustmentIdAt(i) == contrast_id) return i;
    }
    return grade.AdjustmentCount();
  }();
  grade.MoveAdjustment(exposure_id, contrast_index + 1);
  document_.MarkTopologyChanged();
  plan_            = GraphCompiler::Compile(document_, prepared_.CompileSource(), RenderRequest{});
  const auto after = Download(Render().output);
  ASSERT_FALSE(before.empty());
  ASSERT_EQ(before.size(), after.size());
  // Stored order is non-semantic: the compiled fixed order keeps Exposure
  // before Contrast, so the render is identical.
  EXPECT_NEAR(before.front().r, after.front().r, 1.0e-6f);
  EXPECT_FLOAT_EQ(ModelByType<ExposureModel>(type_ids::Exposure()).Value(), 1.0f);
  EXPECT_FLOAT_EQ(ModelByType<ContrastModel>(type_ids::Contrast()).Value(), 100.0f);
}

TEST_F(CudaPrimaryGradeFixture, CameraColorEncodesAp1AsAcesccGraphWorkingSpace) {
  (void)Render();
  const auto pixels = Download(plan_.develop_output);
  ASSERT_FALSE(pixels.empty());
  const auto resolved = ResolveDevelopColorTransform(document_.Develop()->Params().Params());
  ASSERT_TRUE(resolved.ok);
  const float  src_r = 0.5f / 16.0f;
  const float  src_g = 0.5f / 12.0f;
  const float  src_b = 0.25f;
  const float* m     = resolved.transform.camera_to_ap1.data();
  const auto compressed = AcesReferenceGamutCompress(
      m[0] * src_r + m[1] * src_g + m[2] * src_b,
      m[3] * src_r + m[4] * src_g + m[5] * src_b,
      m[6] * src_r + m[7] * src_g + m[8] * src_b);
  EXPECT_NEAR(pixels.front().r, AcesccEncode(compressed.r), 1.0e-5f);
  EXPECT_NEAR(pixels.front().g, AcesccEncode(compressed.g), 1.0e-5f);
  EXPECT_NEAR(pixels.front().b, AcesccEncode(compressed.b), 1.0e-5f);
  EXPECT_NEAR(pixels.front().a, 1.0f, 1.0e-6f);
}

TEST(GpuDagCudaPrimaryGrade, ShadowsLlfRespondsToNeighborhoodWithIdenticalCenterPixel) {
  if (!HasCudaDevice()) GTEST_SKIP() << "No CUDA device available.";
  const float dark_neighborhood   = RenderLocalToneCenter(0.02f, 0.08f, 80.0f, 0.0f);
  const float bright_neighborhood = RenderLocalToneCenter(0.45f, 0.08f, 80.0f, 0.0f);
  EXPECT_GT(std::abs(dark_neighborhood - bright_neighborhood), 1.0e-4f);
}

TEST(GpuDagCudaPrimaryGrade, HighlightsLlfRespondsToNeighborhoodWithIdenticalCenterPixel) {
  if (!HasCudaDevice()) GTEST_SKIP() << "No CUDA device available.";
  const float dark_neighborhood   = RenderLocalToneCenter(0.10f, 0.80f, 0.0f, -80.0f);
  const float bright_neighborhood = RenderLocalToneCenter(1.50f, 0.80f, 0.0f, -80.0f);
  EXPECT_GT(std::abs(dark_neighborhood - bright_neighborhood), 1.0e-4f);
}

auto MakeSplitPlane(std::uint32_t width, std::uint32_t height, float left, float right)
    -> HostImagePlane {
  HostImagePlane plane;
  plane.extent       = {width, height};
  plane.stride_bytes = width * 16U;
  plane.format       = HostPixelFormat::F32Rgba;
  auto  storage      = std::shared_ptr<std::byte>(new std::byte[plane.ByteCount()],
                                                  [](std::byte* p) { delete[] p; });
  auto* pixels       = reinterpret_cast<float*>(storage.get());
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const float value = x < width / 2 ? left : right;
      const auto  index = (static_cast<std::size_t>(y) * width + x) * 4;
      pixels[index + 0] = value;
      pixels[index + 1] = value;
      pixels[index + 2] = value;
      pixels[index + 3] = 1.0f;
    }
  }
  plane.bytes = std::const_pointer_cast<const std::byte>(storage);
  return plane;
}

auto DownloadLocalTonePlane(CudaRenderDevice& device, const NodeId& grade_id)
    -> std::vector<float> {
  auto* lease = device.Workspace().Images().Find(LocalToneSourceId(grade_id));
  EXPECT_NE(lease, nullptr);
  if (lease == nullptr) return {};
  const auto&        texture = lease->Texture();
  std::vector<float> plane(texture.Bytes() / sizeof(float));
  device.Workspace().Device().DownloadTexture2D(
      texture, std::span<std::byte>(reinterpret_cast<std::byte*>(plane.data()), texture.Bytes()),
      device.CommandContext());
  return plane;
}

auto RenderPreparedGrade(CudaRenderDevice& device, PipelineDocument& document,
                         const PreparedRawInput& prepared, const ExecutionPlan& plan)
    -> CudaPrimaryGradeResult {
  device.BeginRender();
  ExecuteCudaDevelop(device, plan, prepared, document);
  ExecuteCudaGeometryResample(device, plan);
  ExecuteCudaCameraColor(device, plan, document);
  auto result = ExecuteCudaPrimaryGrade(device, plan, prepared, document);
  device.EndRender();
  device.WaitIdle();
  return result;
}

auto DownloadBinding(CudaRenderDevice& device, const FrameSceneBinding& binding)
    -> std::vector<Rgba> {
  auto& texture = CudaSceneTexture(device, binding);
  std::vector<Rgba> pixels(static_cast<std::size_t>(texture.Width()) * texture.Height());
  device.Workspace().Device().DownloadTexture2D(
      texture,
      std::span<std::byte>(reinterpret_cast<std::byte*>(pixels.data()),
                           pixels.size() * sizeof(Rgba)),
      device.CommandContext());
  return pixels;
}

TEST(GpuDagCudaPrimaryGrade, RoiFrameSamplesCanonicalLlfReferenceInsteadOfRebuilding) {
  if (!HasCudaDevice()) GTEST_SKIP() << "No CUDA device available.";
  constexpr std::uint32_t kWidth  = 64;
  constexpr std::uint32_t kHeight = 64;
  auto prepared = RawInputLoader::FromDirectRgb(MakeSplitPlane(kWidth, kHeight, 1.0f, 0.05f),
                                                gpu_dag_test::FullSensor(kWidth, kHeight));
  auto document = test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::Aces20);
  gpu_dag_test::EnsureTestCameraProfile(document);
  auto* shadows = dynamic_cast<ShadowsModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(type_ids::Shadows()));
  ASSERT_NE(shadows, nullptr);
  shadows->SetValue(80.0f);

  auto full_plan = GraphCompiler::Compile(document, prepared.CompileSource(), RenderRequest{});
  CudaRenderDevice device;
  const auto       full_grade = RenderPreparedGrade(device, document, prepared, full_plan);
  EXPECT_TRUE(full_grade.local_tone_rebuilt_reference);
  EXPECT_FALSE(full_grade.local_tone_sampled_canonical_reference);
  const auto full_pixels = DownloadBinding(device, full_grade.output_binding);
  const auto full_mask   = DownloadLocalTonePlane(device, document.PrimaryGrade()->Id());
  ASSERT_FALSE(full_pixels.empty());
  ASSERT_FALSE(full_mask.empty());
  device.PublishResults();

  RenderRequest roi_request;
  roi_request.view.visible_rect_in_edit_space = {0.5f, 0.0f, 0.5f, 1.0f};
  auto       roi_plan  = GraphCompiler::Compile(document, prepared.CompileSource(), roi_request);
  const auto roi_grade = RenderPreparedGrade(device, document, prepared, roi_plan);
  EXPECT_FALSE(roi_grade.local_tone_rebuilt_reference);
  EXPECT_TRUE(roi_grade.local_tone_sampled_canonical_reference);
  EXPECT_EQ(full_grade.local_tone_reference_resource_id,
            roi_grade.local_tone_reference_resource_id);
  const auto roi_pixels = DownloadBinding(device, roi_grade.output_binding);
  const auto roi_mask   = DownloadLocalTonePlane(device, document.PrimaryGrade()->Id());
  ASSERT_FALSE(roi_pixels.empty());
  ASSERT_EQ(full_mask, roi_mask);

  const auto full_probe =
      TransformPoint(full_plan.geometry.render_to_reference, PixelCenter(48, 32));
  const auto roi_probe = TransformPoint(roi_plan.geometry.reference_to_render, full_probe);
  const auto roi_x     = static_cast<int>(std::floor(roi_probe.x));
  const auto roi_y     = static_cast<int>(std::floor(roi_probe.y));
  const auto roi_w     = static_cast<int>(roi_plan.geometry.render_extent.width);
  const auto roi_h     = static_cast<int>(roi_plan.geometry.render_extent.height);
  ASSERT_GE(roi_x, 0);
  ASSERT_GE(roi_y, 0);
  ASSERT_LT(roi_x, roi_w);
  ASSERT_LT(roi_y, roi_h);
  const float sampled = roi_pixels[static_cast<std::size_t>(roi_y) * roi_w + roi_x].r;
  const float full    = full_pixels[static_cast<std::size_t>(32) * kWidth + 48].r;
  EXPECT_NEAR(sampled, full, 2.0e-3f);

  CudaRenderDevice isolated;
  const auto       isolated_grade = RenderPreparedGrade(isolated, document, prepared, roi_plan);
  EXPECT_TRUE(isolated_grade.local_tone_rebuilt_reference);
  EXPECT_FALSE(isolated_grade.local_tone_sampled_canonical_reference);
  const auto isolated_pixels = DownloadBinding(isolated, isolated_grade.output_binding);
  ASSERT_FALSE(isolated_pixels.empty());
  const float rebuilt = isolated_pixels[static_cast<std::size_t>(roi_y) * roi_w + roi_x].r;
  EXPECT_GT(std::abs(rebuilt - sampled), 1.0e-4f);
}

TEST_F(CudaPrimaryGradeFixture, CudaLutRemapChangesGradePixels) {
  const auto cube_path = std::filesystem::absolute("build/tmp/gpu_dag_cuda_lut/red.cube");
  WriteConstantRgbCube(cube_path, 1.0f, 0.0f, 0.0f);
  auto& lmt = ModelByType<LmtModel>(type_ids::Lmt());
  lmt.SetCubePath(cube_path.string());
  const auto result = Render();
  const auto input  = Download(plan_.develop_output);
  const auto output = Download(result.output);
  ASSERT_FALSE(output.empty());
  ASSERT_EQ(input.size(), output.size());
  EXPECT_NE(result.lut_resource_id, 0U);
  EXPECT_NEAR(output.front().r, 1.0f, 1.0e-4f);
  EXPECT_NEAR(output.front().g, 0.0f, 1.0e-4f);
  EXPECT_NEAR(output.front().b, 0.0f, 1.0e-4f);
  EXPECT_GT(std::abs(output.front().r - input.front().r) +
                std::abs(output.front().g - input.front().g) +
                std::abs(output.front().b - input.front().b),
            1.0e-3f);
}

TEST_F(CudaPrimaryGradeFixture, CudaLutResourceIsReusedByContentKey) {
  const auto cube_path = std::filesystem::absolute("build/tmp/gpu_dag_cuda_lut/identity.cube");
  WriteIdentityCube(cube_path);
  auto& lmt = ModelByType<LmtModel>(type_ids::Lmt());
  lmt.SetCubePath(cube_path.string());
  const auto first = Render();
  EXPECT_NE(first.lut_resource_id, 0U);
  ModelByType<ExposureModel>(type_ids::Exposure()).SetValue(0.25f);
  device_.Workspace().Device().ResetCounters();
  const auto second = Render();
  EXPECT_EQ(second.lut_resource_id, first.lut_resource_id);
  EXPECT_EQ(device_.Workspace().Device().LutUploadBytes(), 0U);
  EXPECT_EQ(device_.Workspace().Device().LastLutResourceId(), first.lut_resource_id);
}

TEST_F(CudaPrimaryGradeFixture, LocalToneRunsBetweenTheBasicToneAndColorPointwisePasses) {
  ModelByType<ExposureModel>(type_ids::Exposure()).SetValue(0.75f);
  ModelByType<SaturationModel>(type_ids::Saturation()).SetValue(1.3f);
  ModelByType<ShadowsModel>(type_ids::Shadows()).SetValue(60.0f);
  plan_ = GraphCompiler::Compile(document_, prepared_.CompileSource(), RenderRequest{});

  const auto* grade = plan_.FirstGrade();
  ASSERT_NE(grade, nullptr);
  ASSERT_EQ(grade->stages.size(), 3U);
  EXPECT_EQ(grade->stages[0].kind, CompiledGradeStageKind::Pointwise);
  EXPECT_EQ(grade->stages[0].begin, 0U);
  EXPECT_EQ(grade->stages[0].count, 5U);
  EXPECT_EQ(grade->stages[1].kind, CompiledGradeStageKind::LocalLaplacian);
  EXPECT_EQ(grade->stages[1].begin, 5U);
  EXPECT_EQ(grade->stages[1].count, 2U);
  EXPECT_EQ(grade->stages[2].kind, CompiledGradeStageKind::Pointwise);
  EXPECT_EQ(grade->stages[2].begin, 7U);
  EXPECT_EQ(grade->stages[2].count, 6U);

  const auto result = Render();
  EXPECT_EQ(result.pointwise_dispatch_count, 2U);
  EXPECT_EQ(result.local_tone_pass_count, 1U);
  EXPECT_EQ(result.detail_pass_count, 0U);

  // Without an active Local Laplacian stage the two pointwise groups fuse into one pass.
  ModelByType<ShadowsModel>(type_ids::Shadows()).SetValue(0.0f);
  const auto flat = Render();
  EXPECT_EQ(flat.pointwise_dispatch_count, 1U);
  EXPECT_EQ(flat.local_tone_pass_count, 0U);
}

TEST(GpuDagCudaPrimaryGrade, ExecuteCudaCameraColorRejectsMissingCameraMatrices) {
  if (!HasCudaDevice()) {
    GTEST_SKIP() << "No CUDA device available.";
  }
  auto prepared = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(16, 12),
                                                gpu_dag_test::FullSensor(16, 12));
  auto             document = test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::Aces20);
  auto plan     = GraphCompiler::Compile(document, prepared.CompileSource(), RenderRequest{});
  CudaRenderDevice device;
  device.BeginRender();
  ExecuteCudaDevelop(device, plan, prepared, document);
  ExecuteCudaGeometryResample(device, plan);
  EXPECT_THROW(ExecuteCudaCameraColor(device, plan, document), std::runtime_error);
  device.EndRender();
}

}  // namespace
TEST_F(CudaPrimaryGradeFixture, CudaNeighborGradeDetailPixelsAreUnchanged) {
  // Each file holds the DRT Post display pixels (RGBA float32, row-major, 64x48) rendered before
  // G10.6 moved the detail device helpers out of GPU_kernels. Every case must match bit for bit.
  // Film grain has no stored case: its colour changed on purpose, and
  // CudaFilmGrainColourIsWarmCoolWithTheQuietestGreen tests it.
  const auto directory = std::filesystem::path(ALCEDO_NEIGHBOR_GRADE_EXPECTED_PIXEL_DIR);
  const auto identity  = RenderNeighborGradeCase({"identity", 0.0f, 0.0f});
  for (const auto& grade_case : kNeighborGradeCases) {
    const auto pixels   = RenderNeighborGradeCase(grade_case);
    const auto expected = ReadExpectedPixelBytes(directory / grade_case.expected_file);
    ASSERT_EQ(expected.size(), pixels.size() * sizeof(Rgba)) << grade_case.expected_file;
    // The stored case must change the image, or it would not exercise the moved helpers.
    EXPECT_NE(std::memcmp(expected.data(), identity.data(), expected.size()), 0)
        << grade_case.expected_file;
    std::size_t first_mismatch = pixels.size();
    for (std::size_t index = 0; index < pixels.size(); ++index) {
      if (std::memcmp(&pixels[index], expected.data() + index * sizeof(Rgba), sizeof(Rgba)) != 0) {
        first_mismatch = index;
        break;
      }
    }
    EXPECT_EQ(first_mismatch, pixels.size())
        << grade_case.expected_file << " differs first at pixel " << first_mismatch;
  }
}

}  // namespace alcedo
