//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "../../support/default_document_with_method.hpp"
#include "../graph/test_camera_profile.hpp"
#include "../input/prepared_raw_test_support.hpp"
#include "color/color_encoding_math.h"
#include "curve_input_histogram_test_support.hpp"
#include "edit/graph/adjustment_ownership.hpp"
#include "edit/graph/film_format.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/operators/models/cat02_white_balance_model.hpp"
#include "edit/operators/models/color_wheel_tone.hpp"
#include "edit/operators/models/curve_model.hpp"
#include "edit/operators/models/hls_model.hpp"
#include "edit/operators/models/i_operator_model.hpp"
#include "edit/operators/models/lmt_model.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/operators/models/sharpen_model.hpp"
#include "edit/operators/models/tone_curve_spline.hpp"
#include "edit/runtime/adjustment_runtime.hpp"
#include "edit/runtime/curve_input_histogram.hpp"
#include "edit/runtime/frame_scene_binding.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/local_tone_mapping.hpp"
#include "edit/runtime/metal/metal_develop_pass.hpp"
#include "edit/runtime/metal/metal_drt_pass.hpp"
#include "edit/runtime/metal/metal_pass_encoder.hpp"
#include "edit/runtime/metal/metal_primary_grade_pass.hpp"
#include "edit/runtime/metal/metal_scene_work.hpp"
#include "edit/runtime/parameter_binding.hpp"
#include "film_grain_colour_statistics.hpp"
#include "metal/compute_pipeline_cache.hpp"
#include "oklab_contrast_reference.hpp"
#include "tone_curve_test_curves.hpp"
#include "tone_zone_reference.hpp"

namespace alcedo {
namespace {

/// GPU float math (cbrt, exp2, log2, tanh) against the host OkLab contrast reference, as a
/// linear-AP1 error relative to the brightest channel of the pixel.
constexpr float kContrastRelativeLinearTolerance = 1.0e-4f;

struct Rgba {
  float r = 0.0f;
  float g = 0.0f;
  float b = 0.0f;
  float a = 1.0f;
};

auto HasMetalDevice() -> bool {
  try {
    return BindSystemDefaultMetalPresentationDevice() != nullptr;
  } catch (...) {
    return false;
  }
}

auto Download(MetalRenderDevice& device, const GraphValueId& id) -> std::vector<Rgba> {
  auto* lease = device.Workspace().Images().Find(id);
  EXPECT_NE(lease, nullptr);
  if (lease == nullptr) {
    return {};
  }
  const auto&       tex = lease->Texture();
  std::vector<Rgba> pixels(static_cast<std::size_t>(tex.Width()) * tex.Height());
  device.Workspace().Device().DownloadTexture2D(
      tex,
      std::span<std::byte>(reinterpret_cast<std::byte*>(pixels.data()),
                           pixels.size() * sizeof(Rgba)),
      device.CommandContext());
  return pixels;
}

auto Luma(const Rgba& c) -> float { return 0.272229f * c.r + 0.674082f * c.g + 0.053689f * c.b; }

auto ApplyHls(Rgba c, const GradeAdjustmentParams& p) -> Rgba {
  const float maximum = std::max(c.r, std::max(c.g, c.b));
  const float minimum = std::min(c.r, std::min(c.g, c.b));
  const float chroma  = maximum - minimum;
  float       hue     = 0.0f;
  if (chroma > 1.0e-6f) {
    if (maximum == c.r) {
      hue = 60.0f * std::fmod((c.g - c.b) / chroma, 6.0f);
    } else if (maximum == c.g) {
      hue = 60.0f * ((c.b - c.r) / chroma + 2.0f);
    } else {
      hue = 60.0f * ((c.r - c.g) / chroma + 4.0f);
    }
  }
  if (hue < 0.0f) {
    hue += 360.0f;
  }
  if (chroma <= 1.0e-6f) return c;
  float sum_h = 0.0f, sum_l = 0.0f, sum_s = 0.0f, sum_weight = 0.0f;
  for (int i = 0; i < 8; ++i) {
    const float difference = std::fabs(hue - p.values[i]);
    const float distance   = std::min(difference, 360.0f - difference);
    const float width      = std::max(p.values[32 + i], 1.0f);
    const float weight     = std::exp2(-distance * distance / (width * width));
    sum_h += p.values[8 + i * 3] * weight;
    sum_l += p.values[8 + i * 3 + 1] * weight;
    sum_s += p.values[8 + i * 3 + 2] * weight;
    sum_weight += weight;
  }
  if (sum_weight <= 1.0e-6f) return c;
  const float adj_h = sum_h / sum_weight;
  const float adj_l = sum_l / sum_weight;
  const float adj_s = sum_s / sum_weight;
  if (std::fabs(adj_h) <= 1.0e-6f && std::fabs(adj_l) <= 1.0e-6f && std::fabs(adj_s) <= 1.0e-6f)
    return c;
  // A positive Hue Shift lowers the YIQ angle (raises the hue); only the change of I and Q goes
  // back to RGB.
  const float     angle = -adj_h * 2.25f * 0.017453292519943295f;
  const float     scale = std::exp2(adj_s * 2.25f * (adj_s >= 0.0f ? 4.5f : 3.25f));
  const float     lift  = adj_l * 1.125f;
  const float     i     = 0.596f * c.r - 0.274f * c.g - 0.322f * c.b;
  const float     q     = 0.211f * c.r - 0.523f * c.g + 0.312f * c.b;
  const float     di    = (i * std::cos(angle) - q * std::sin(angle)) * scale - i;
  const float     dq    = (i * std::sin(angle) + q * std::cos(angle)) * scale - q;
  return {c.r + lift + 0.956f * di + 0.621f * dq, c.g + lift - 0.272f * di - 0.647f * dq,
          c.b + lift - 1.106f * di + 1.703f * dq, c.a};
}

auto CpuApplyAdjustment(Rgba c, const GradeAdjustmentParams& p, std::uint32_t pixel_index) -> Rgba {
  const auto  behavior = static_cast<AdjustmentBehavior>(p.behavior);
  const float value    = p.values[0];
  if (behavior == AdjustmentBehavior::Cat02WhiteBalance && value != 0.0f) {
    namespace ref            = oklab_contrast_reference;
    const float  lr          = ref::AcesccDecode(c.r);
    const float  lg          = ref::AcesccDecode(c.g);
    const float  lb          = ref::AcesccDecode(c.b);
    const float* m           = p.values + 1;
    c.r = ref::AcesccEncode(m[0] * lr + m[1] * lg + m[2] * lb);
    c.g = ref::AcesccEncode(m[3] * lr + m[4] * lg + m[5] * lb);
    c.b = ref::AcesccEncode(m[6] * lr + m[7] * lg + m[8] * lb);
  } else if (behavior == AdjustmentBehavior::Exposure) {
    const float offset = value / 17.52f;
    c.r += offset;
    c.g += offset;
    c.b += offset;
  } else if (behavior == AdjustmentBehavior::Contrast) {
    const auto out = oklab_contrast_reference::ApplyContrastAcescc({c.r, c.g, c.b}, value);
    c.r            = out[0];
    c.g            = out[1];
    c.b            = out[2];
  } else if (behavior == AdjustmentBehavior::White || behavior == AdjustmentBehavior::Black) {
    const auto out = tone_zone_reference::ApplyAcescc({c.r, c.g, c.b}, value,
                                                      behavior == AdjustmentBehavior::White);
    c.r            = out[0];
    c.g            = out[1];
    c.b            = out[2];
  } else if (behavior == AdjustmentBehavior::Clarity) {
    const float l      = Luma(c);
    float       weight = 1.0f - std::min(l / std::max(local_tone_mapping::kAcesccMiddleGray, 1.0e-4f),
                                         1.0f);
    weight             = 0.5f - std::fabs(weight - 0.5f);
    const float gain   = 1.0f + value * 0.01f * weight;
    c.r *= gain;
    c.g *= gain;
    c.b *= gain;
  } else if (behavior == AdjustmentBehavior::Curve) {
    // p is the first of the four records of the Curve slot, as in the kernel.
    tone_curve_test::ApplyPackedCurveSlot(c, &p);
  } else if (behavior == AdjustmentBehavior::Hls) {
    c = ApplyHls(c, p);
  } else if (behavior == AdjustmentBehavior::Saturation ||
             behavior == AdjustmentBehavior::Vibrance) {
    float scale = behavior == AdjustmentBehavior::Saturation ? value : 1.0f + value * 0.01f;
    if (behavior == AdjustmentBehavior::Vibrance) {
      const float maximum = std::max(c.r, std::max(c.g, c.b));
      const float minimum = std::min(c.r, std::min(c.g, c.b));
      scale               = 1.0f + (scale - 1.0f) * (1.0f - std::min(maximum - minimum, 1.0f));
    }
    const float l = Luma(c);
    c.r           = l + (c.r - l) * scale;
    c.g           = l + (c.g - l) * scale;
    c.b           = l + (c.b - l) * scale;
  } else if (behavior == AdjustmentBehavior::ColorWheel) {
    color_wheel::ToneWheelKernelParams wheel;
    for (std::size_t ch = 0; ch < 3; ++ch) {
      wheel.offset_acescc_[ch]  = p.values[ch];
      wheel.lift_scale_[ch]     = p.values[3 + ch];
      wheel.gamma_exponent_[ch] = p.values[6 + ch];
      wheel.gain_scale_[ch]     = p.values[9 + ch];
    }
    wheel.tone_black_acescc_ = p.values[12];
    wheel.tone_range_acescc_ = p.values[13];
    c.r                      = color_wheel::ApplyToneWheels(c.r, 0, wheel);
    c.g                      = color_wheel::ApplyToneWheels(c.g, 1, wheel);
    c.b                      = color_wheel::ApplyToneWheels(c.b, 2, wheel);
  } else if (behavior == AdjustmentBehavior::Sharpen) {
    const float l     = Luma(c);
    const float scale = 1.0f + value * 0.0025f;
    c.r               = l + (c.r - l) * scale;
    c.g               = l + (c.g - l) * scale;
    c.b               = l + (c.b - l) * scale;
  } else if (behavior == AdjustmentBehavior::Halation) {
    c.r += std::max(Luma(c) - 0.6f, 0.0f) * value * 0.15f;
  } else if (behavior == AdjustmentBehavior::FilmGrain && value != 0.0f) {
    std::uint32_t hash = pixel_index * 747796405u + 2891336453u;
    hash               = (hash >> ((hash >> 28u) + 4u)) ^ hash;
    const float noise  = (static_cast<float>(hash & 0xffffu) / 32767.5f - 1.0f) * value * 0.02f;
    c.r += noise;
    c.g += noise;
    c.b += noise;
  }
  return c;
}

auto WriteIdentityCube(const std::filesystem::path& path) -> void {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path);
  out << "LUT_3D_SIZE 2\n"
      << "0 0 0\n1 0 0\n0 1 0\n1 1 0\n"
      << "0 0 1\n1 0 1\n0 1 1\n1 1 1\n";
}

auto WriteConstantRgbCube(const std::filesystem::path& path, float r, float g, float b) -> void {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path);
  out << "LUT_3D_SIZE 2\n";
  for (int i = 0; i < 8; ++i) {
    out << r << ' ' << g << ' ' << b << '\n';
  }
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

class MetalGradeFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    if (!HasMetalDevice()) {
      GTEST_SKIP() << "No Metal device available.";
    }
    (void)BindSystemDefaultMetalPresentationDevice();
    prepared_ = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(16, 12),
                                              gpu_dag_test::FullSensor(16, 12));
    document_ = test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::Aces20);
    gpu_dag_test::EnsureTestCameraProfile(document_);
    ResetProductLookToIdentity(document_);
    plan_ = GraphCompiler::Compile(document_, prepared_.CompileSource(), RenderRequest{});
  }

  auto DownloadTexture(MetalBackend::Texture2D& texture) -> std::vector<Rgba> {
    std::vector<Rgba> pixels(static_cast<std::size_t>(texture.Width()) * texture.Height());
    device_.Workspace().Device().DownloadTexture2D(
        texture,
        std::span<std::byte>(reinterpret_cast<std::byte*>(pixels.data()),
                             pixels.size() * sizeof(Rgba)),
        device_.CommandContext());
    return pixels;
  }

  auto DownloadBinding(const FrameSceneBinding& binding) -> std::vector<Rgba> {
    return DownloadTexture(MetalSceneTexture(device_, binding));
  }

  auto RenderGrade() -> MetalPrimaryGradeResult {
    device_.BeginRender();
    ExecuteMetalDevelop(device_, plan_, prepared_, document_);
    ExecuteMetalGeometryResample(device_, plan_);
    ExecuteMetalCameraColor(device_, plan_, document_);
    auto result = ExecuteMetalPrimaryGrade(device_, plan_, prepared_, document_);
    device_.EndRender();
    device_.WaitIdle();
    last_grade_pixels_ = DownloadBinding(result.output_binding);
    return result;
  }

  /// Render through Color Grade with @p record; return the grade input. The grade output goes to
  /// last_grade_pixels_ and the grade result to last_histogram_result_.
  auto RenderWithHistogramRecord(CurveInputHistogramRecord& record) -> std::vector<Rgba> {
    device_.BeginRender();
    ExecuteMetalDevelop(device_, plan_, prepared_, document_);
    ExecuteMetalGeometryResample(device_, plan_);
    ExecuteMetalCameraColor(device_, plan_, document_);
    last_histogram_result_ =
        ExecuteMetalPrimaryGrade(device_, plan_, prepared_, document_, &record);
    device_.EndRender();
    device_.WaitIdle();
    last_grade_pixels_ = DownloadBinding(last_histogram_result_.output_binding);
    return Download(device_, plan_.develop_output);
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

  /// Counts of the curve input histogram of the primary Grade from one render; @p input receives
  /// the grade input of that render.
  auto RenderCurveInputHistogram(std::vector<Rgba>& input) -> std::vector<std::uint32_t> {
    CurveInputHistogramRecord record{document_.PrimaryGrade()->Id()};
    input              = RenderWithHistogramRecord(record);
    const auto& extent = plan_.geometry.render_extent;
    EXPECT_TRUE(record.recorded);
    EXPECT_EQ(record.sample_count, CurveInputHistogramSampleCount(extent.width, extent.height));
    return ReadCurveInputHistogramCounts(device_, record.grade_id);
  }

  auto RenderThroughDrtPost() -> MetalDrtResult {
    device_.BeginRender();
    ExecuteMetalDevelop(device_, plan_, prepared_, document_);
    ExecuteMetalGeometryResample(device_, plan_);
    ExecuteMetalCameraColor(device_, plan_, document_);
    auto grade  = ExecuteMetalPrimaryGrade(device_, plan_, prepared_, document_);
    auto result = ExecuteMetalDrt(device_, plan_, document_, grade.output_binding);
    device_.EndRender();
    device_.WaitIdle();
    last_grade_pixels_ = DownloadBinding(grade.output_binding);
    last_display_post_pixels_ = Download(device_, result.display_post);
    if (result.post_neighborhood_count % 2 == 1) {
      const auto free_member = grade.output_binding.IsWorkImage()
                                   ? PeerOf(grade.output_binding.member)
                                   : SceneWorkMember::Member0;
      last_display_base_pixels_ =
          DownloadTexture(device_.Workspace().SceneWork().Member(free_member));
    } else {
      last_display_base_pixels_ = last_display_post_pixels_;
    }
    return result;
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

  PreparedRawInput  prepared_;
  PipelineDocument  document_;
  ExecutionPlan     plan_;
  MetalRenderDevice       device_;
  MetalPrimaryGradeResult last_histogram_result_{};
  std::vector<Rgba> last_grade_pixels_;
  std::vector<Rgba> last_display_base_pixels_;
  std::vector<Rgba> last_display_post_pixels_;
};

TEST_F(MetalGradeFixture, MetalPrimaryGradePreservesCompiledAdjustmentOrder) {
  ASSERT_NE(plan_.FirstGrade(), nullptr);
  ASSERT_FALSE(plan_.FirstGrade()->adjustments.empty());
  ASSERT_EQ(plan_.FirstGrade()->adjustments.size(), document_.PrimaryGrade()->AdjustmentCount());
  const auto compile_order = ColorGradeCompileOrder();
  for (std::size_t i = 0; i < compile_order.size(); ++i) {
    EXPECT_EQ(plan_.FirstGrade()->adjustments[i].instance_id,
              MakeAdjustmentInstanceId(document_.PrimaryGrade()->Id(), compile_order[i]));
    EXPECT_EQ(plan_.FirstGrade()->adjustments[i].type, compile_order[i]);
  }
  ModelByType<ExposureModel>(type_ids::Exposure()).SetValue(1.0f);
  ModelByType<ContrastModel>(type_ids::Contrast()).SetValue(100.0f);
  const auto result = RenderGrade();
  const auto input  = Download(device_, plan_.develop_output);
  const auto output = last_grade_pixels_;
  ASSERT_FALSE(output.empty());
  const float offset   = 1.0f / 17.52f;
  const auto  expected = oklab_contrast_reference::ApplyContrastAcescc(
      {input.front().r + offset, input.front().g + offset, input.front().b + offset}, 100.0f);
  EXPECT_LT(oklab_contrast_reference::RelativeLinearError(
                {output.front().r, output.front().g, output.front().b}, expected),
            kContrastRelativeLinearTolerance);
  (void)result;
}

TEST_F(MetalGradeFixture, MetalContrastMatchesOkLabLightnessReferenceForEveryPixel) {
  for (const float contrast : {40.0f, -40.0f, 100.0f}) {
    ModelByType<ContrastModel>(type_ids::Contrast()).SetValue(contrast);
    (void)RenderGrade();
    const auto input  = Download(device_, plan_.develop_output);
    const auto output = last_grade_pixels_;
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

TEST_F(MetalGradeFixture, MetalCurveMatchesSplineReferenceForThreeAndSixteenPoints) {
  (void)RenderGrade();
  const auto develop = Download(device_, plan_.develop_output);
  ASSERT_FALSE(develop.empty());
  const auto range = tone_curve_test::RgbValueRange(develop);
  auto&      curve = ModelByType<CurveModel>(type_ids::Curve());
  for (const std::size_t count : {std::size_t{3}, std::size_t{16}}) {
    curve.SetPoints(tone_curve_test::LiftedMidtonePoints(count, range.low, range.high));
    const auto spline = tone_curve::SolveToneCurveSpline(curve.Points());
    (void)RenderGrade();
    ASSERT_EQ(last_grade_pixels_.size(), develop.size());
    EXPECT_LT(tone_curve_test::MaxCurveError(develop, last_grade_pixels_, spline),
              tone_curve_test::kGpuCurveTolerance)
        << count << " points";
  }
}

TEST_F(MetalGradeFixture, MetalChannelCurvesMatchSplineReferenceForRedAloneAndRgbWithBlue) {
  (void)RenderGrade();
  const auto develop = Download(device_, plan_.develop_output);
  ASSERT_FALSE(develop.empty());
  const auto range = tone_curve_test::RgbValueRange(develop);
  auto&      curve = ModelByType<CurveModel>(type_ids::Curve());

  // A red curve alone: the green and blue channels stay as they are.
  CurveUpdate red_alone;
  red_alone.red = tone_curve_test::LiftedMidtonePoints(5, range.low, range.high);
  curve.ApplyUpdate(red_alone);
  (void)RenderGrade();
  ASSERT_EQ(last_grade_pixels_.size(), develop.size());
  EXPECT_LT(tone_curve_test::MaxCurveSetError(develop, last_grade_pixels_,
                                              tone_curve_test::SolveCurveSplines(curve)),
            tone_curve_test::kGpuCurveTolerance)
      << "red curve alone";

  // The RGB curve together with a blue curve: blue gets the RGB curve, then the blue curve.
  CurveUpdate rgb_with_blue;
  rgb_with_blue.red    = IdentityCurvePoints();
  rgb_with_blue.points = tone_curve_test::LiftedMidtonePoints(4, range.low, range.high);
  rgb_with_blue.blue   = tone_curve_test::LiftedMidtonePoints(6, range.low, range.high, -0.15f);
  curve.ApplyUpdate(rgb_with_blue);
  (void)RenderGrade();
  ASSERT_EQ(last_grade_pixels_.size(), develop.size());
  EXPECT_LT(tone_curve_test::MaxCurveSetError(develop, last_grade_pixels_,
                                              tone_curve_test::SolveCurveSplines(curve)),
            tone_curve_test::kGpuCurveTolerance)
      << "RGB curve with a blue curve";
}

TEST_F(MetalGradeFixture, MetalCurveInputHistogramCountsTheGradeInputOnTheCurveAxis) {
  // A curve that is not the identity: the histogram counts the curve input, not its output.
  auto&       curve = ModelByType<CurveModel>(type_ids::Curve());
  CurveUpdate s_curve;
  s_curve.points = tone_curve_test::LiftedMidtonePoints(5, 0.1f, 0.9f);
  curve.ApplyUpdate(s_curve);

  std::vector<Rgba> input;
  const auto        counts = RenderCurveInputHistogram(input);
  const auto&       extent = plan_.geometry.render_extent;
  ASSERT_FALSE(input.empty());
  EXPECT_EQ(counts, curve_histogram_test::ReferenceCounts(input, extent.width, extent.height));
  EXPECT_EQ(device_.PassStats().curve_input_histogram_execute, 1U);
}

TEST_F(MetalGradeFixture, MetalCurveInputHistogramSamplesEveryStepPixelsOfALargeInput) {
  constexpr std::uint32_t width  = 2100;
  constexpr std::uint32_t height = 5;
  prepared_ = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(width, height),
                                            gpu_dag_test::FullSensor(width, height));
  plan_     = GraphCompiler::Compile(document_, prepared_.CompileSource(), RenderRequest{});
  ASSERT_EQ(plan_.geometry.render_extent.width, width);
  ASSERT_EQ(plan_.geometry.render_extent.height, height);
  ASSERT_EQ(CurveInputHistogramSampleStep(width, height), 3U);

  std::vector<Rgba> input;
  const auto        counts = RenderCurveInputHistogram(input);
  EXPECT_EQ(counts, curve_histogram_test::ReferenceCounts(input, width, height));
}

TEST_F(MetalGradeFixture, MetalCurveInputHistogramIgnoresCurveEditsAndFollowsExposure) {
  std::vector<Rgba> input;
  const auto        identity_curve = RenderCurveInputHistogram(input);
  const auto&       extent         = plan_.geometry.render_extent;

  auto&             curve          = ModelByType<CurveModel>(type_ids::Curve());
  CurveUpdate       edit;
  edit.points = tone_curve_test::LiftedMidtonePoints(6, 0.05f, 0.95f, -0.25f);
  edit.blue   = tone_curve_test::LiftedMidtonePoints(4, 0.2f, 0.8f);
  curve.ApplyUpdate(edit);
  std::vector<Rgba> unused;
  EXPECT_EQ(RenderCurveInputHistogram(unused), identity_curve)
      << "a curve edit changed the histogram";

  ModelByType<ExposureModel>(type_ids::Exposure()).SetValue(1.0f);
  const auto exposed = RenderCurveInputHistogram(unused);
  EXPECT_NE(exposed, identity_curve);
  curve_histogram_test::ExpectCountsOfShiftedPixels(exposed, input, extent.width, extent.height,
                                                    1.0f / CE_ACESCC_B, "Exposure +1");
}

TEST_F(MetalGradeFixture, MetalCurveInputHistogramCountsTheLocalToneOutput) {
  // Issue #900: Shadows runs before the Curve, so the curve input is the LLF output. With the
  // Color adjustments neutral, the Grade output is that image.
  ModelByType<ShadowsModel>(type_ids::Shadows()).SetValue(60.0f);
  (void)RenderGrade();
  const auto  local_tone_output = last_grade_pixels_;
  const auto& extent            = plan_.geometry.render_extent;

  auto&       curve             = ModelByType<CurveModel>(type_ids::Curve());
  CurveUpdate s_curve;
  s_curve.points = tone_curve_test::LiftedMidtonePoints(5, 0.1f, 0.9f);
  curve.ApplyUpdate(s_curve);
  std::vector<Rgba> input;
  const auto        counts = RenderCurveInputHistogram(input);
  ASSERT_NE(curve_histogram_test::ReferenceCounts(local_tone_output, extent.width, extent.height),
            curve_histogram_test::ReferenceCounts(input, extent.width, extent.height))
      << "Shadows must change the bins of this input";
  curve_histogram_test::ExpectCountsOfShiftedPixels(counts, local_tone_output, extent.width,
                                                    extent.height, 0.0f, "Shadows 60");
}

TEST_F(MetalGradeFixture, MetalCurveInputHistogramOfAFinalLocalToneStageReadsItBeforeTheMix) {
  RemoveColorAdjustments();
  ModelByType<ShadowsModel>(type_ids::Shadows()).SetValue(60.0f);
  (void)RenderGrade();
  const auto        full   = last_grade_pixels_;
  const auto&       extent = plan_.geometry.render_extent;
  std::vector<Rgba> input;
  const auto        full_mix = RenderCurveInputHistogram(input);
  EXPECT_EQ(full_mix, curve_histogram_test::ReferenceCounts(full, extent.width, extent.height));

  document_.PrimaryGrade()->SetMix(0.5f);
  (void)RenderGrade();
  const auto        plain = last_grade_pixels_;
  std::vector<Rgba> unused;
  EXPECT_EQ(RenderCurveInputHistogram(unused), full_mix) << "the mix changed the curve input";

  // The histogram render writes the unmixed LLF output and mixes in a pass without commands.
  // Basic Tone, then the mix pass without commands.
  EXPECT_EQ(last_histogram_result_.pointwise_dispatch_count, 2U);
  ASSERT_EQ(last_grade_pixels_.size(), plain.size());
  ASSERT_EQ(input.size(), plain.size());
  for (std::size_t i = 0; i < plain.size(); ++i) {
    for (const auto channel : {&Rgba::r, &Rgba::g, &Rgba::b}) {
      EXPECT_NEAR(last_grade_pixels_[i].*channel, plain[i].*channel, 1.0e-5f) << "pixel " << i;
      EXPECT_NEAR(plain[i].*channel, 0.5f * (input[i].*channel + full[i].*channel), 1.0e-5f)
          << "pixel " << i;
    }
  }
}

TEST_F(MetalGradeFixture, MetalRenderWithoutAHistogramRequestRecordsNoHistogram) {
  (void)RenderGrade();
  EXPECT_EQ(device_.PassStats().curve_input_histogram_execute, 0U);
  EXPECT_EQ(device_.Workspace().Values().Find(
                CurveInputHistogramCountsId(document_.PrimaryGrade()->Id())),
            nullptr);

  // A request for a Grade that the plan does not have records nothing.
  CurveInputHistogramRecord missing{NodeId{"grade.missing"}};
  (void)RenderWithHistogramRecord(missing);
  EXPECT_FALSE(missing.recorded);
  EXPECT_EQ(device_.PassStats().curve_input_histogram_execute, 0U);
}

TEST_F(MetalGradeFixture, MetalHlsHueAdjustmentChangesGradePixels) {
  (void)RenderGrade();
  const auto identity = last_grade_pixels_;
  auto&      hls             = ModelByType<HlsModel>(type_ids::Hls());
  auto       table           = hls.AdjustmentTable();
  table[0].h                 = 0.1f;
  HlsUpdate update;
  update.hls_adj_table = table;
  hls.ApplyUpdate(update);

  (void)RenderGrade();
  const auto adjusted = last_grade_pixels_;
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

TEST_F(MetalGradeFixture, MetalPointwiseAdjustmentsUseOneDispatchPerLlfSegment) {
  const auto identity = RenderGrade();
  EXPECT_EQ(identity.pointwise_dispatch_count, 1U);
  ModelByType<ShadowsModel>(type_ids::Shadows()).SetValue(25.0f);
  const auto split = RenderGrade();
  EXPECT_EQ(split.pointwise_dispatch_count, 2U);
}

TEST_F(MetalGradeFixture, MetalSingleSliderEditUploadsOnlyItsParameterRange) {
  (void)RenderGrade();
  auto& exposure = ModelByType<ExposureModel>(type_ids::Exposure());
  exposure.SetValue(1.0f);
  const ParameterSlotKey exposure_key{document_.PrimaryGrade()->Id(),
                                      AdjustmentInstanceId{"grade.primary.exposure"}};
  const auto             exposure_binding = device_.Workspace().Parameters().Binding(exposure_key);
  device_.Workspace().Device().ResetCounters();
  (void)RenderGrade();
  const auto& ranges = device_.Workspace().Device().LastHostToDeviceRanges();
  EXPECT_TRUE(std::ranges::any_of(ranges, [&](const ByteRange& range) {
    return range.offset == exposure_binding.offset && range.size == exposure_binding.size;
  }));
  EXPECT_EQ(device_.Workspace().Parameters().AppliedRevision(exposure_key), exposure.Revision());
  EXPECT_EQ(device_.Workspace().Device().BufferCreateCount(), 0U);
  EXPECT_EQ(device_.Workspace().Device().PipelineCreateCount(), 0U);
  EXPECT_NE(device_.Workspace().Device().GradeCommandTopologyHash(), 0U);
}

TEST_F(MetalGradeFixture, MetalGradeParameterBindDoesNotCopyFullDto) {
  OperatorModelFullDtoCopyCount::Reset();
  (void)RenderGrade();
  EXPECT_EQ(OperatorModelFullDtoCopyCount::Peek(), 0);
  ModelByType<ExposureModel>(type_ids::Exposure()).SetValue(1.0f);
  OperatorModelFullDtoCopyCount::Reset();
  (void)RenderGrade();
  EXPECT_EQ(OperatorModelFullDtoCopyCount::Peek(), 0);
}

TEST_F(MetalGradeFixture, MetalCameraColorPackedWriteDoesNotCopyFullDto) {
  device_.BeginRender();
  ExecuteMetalDevelop(device_, plan_, prepared_, document_);
  ExecuteMetalGeometryResample(device_, plan_);
  OperatorModelFullDtoCopyCount::Reset();
  ExecuteMetalCameraColor(device_, plan_, document_);
  device_.EndRender();
  device_.WaitIdle();
  EXPECT_EQ(OperatorModelFullDtoCopyCount::Peek(), 0);
}

TEST_F(MetalGradeFixture, MetalDrtPackedWriteDoesNotCopyFullDto) {
  OperatorModelFullDtoCopyCount::Reset();
  (void)RenderThroughDrtPost();
  EXPECT_EQ(OperatorModelFullDtoCopyCount::Peek(), 0);
}

TEST_F(MetalGradeFixture, MetalExposureEditRunsOnlyPrimaryGradeAndDrt) {
  (void)device_.Execute(plan_, prepared_, document_);
  device_.WaitIdle();
  device_.ResetPassStats();
  ModelByType<ExposureModel>(type_ids::Exposure()).SetValue(0.75f);
  (void)device_.Execute(plan_, prepared_, document_);
  device_.WaitIdle();
  const auto stats = device_.PassStats();
  EXPECT_EQ(stats.source_h2d_count, 0U);
  EXPECT_EQ(stats.sensor_develop_execute, 0U);
  EXPECT_EQ(stats.geometry_execute, 0U);
  EXPECT_EQ(stats.camera_color_execute, 0U);
  EXPECT_EQ(stats.primary_grade_execute, 1U);
  EXPECT_EQ(stats.drt_execute, 1U);
  EXPECT_EQ(stats.sensor_develop_skip, 1U);
  EXPECT_EQ(stats.geometry_skip, 1U);
  EXPECT_EQ(stats.camera_color_skip, 1U);
}

TEST_F(MetalGradeFixture, MetalLutTextureIsReusedByContentKey) {
  const auto cube_path = std::filesystem::absolute("build/tmp/gpu_dag_metal_m3/identity.cube");
  WriteIdentityCube(cube_path);
  auto* lmt =
      dynamic_cast<LmtModel*>(document_.PrimaryGrade()->FindAdjustmentByType(type_ids::Lmt()));
  ASSERT_NE(lmt, nullptr);
  lmt->SetCubePath(cube_path.string());
  const auto first = RenderGrade();
  EXPECT_NE(first.lut_resource_id, 0U);
  device_.Workspace().Device().ResetCounters();
  const auto second = RenderGrade();
  EXPECT_EQ(second.lut_resource_id, first.lut_resource_id);
  EXPECT_EQ(device_.Workspace().Device().LutUploadBytes(), 0U);
  EXPECT_EQ(device_.Workspace().Device().LastLutResourceId(), first.lut_resource_id);
  EXPECT_EQ(device_.Workspace().Device().BufferCreateCount(), 0U);
}

TEST_F(MetalGradeFixture, MetalLutRemapChangesGradePixels) {
  const auto cube_path = std::filesystem::absolute("build/tmp/gpu_dag_metal_lut/red.cube");
  WriteConstantRgbCube(cube_path, 1.0f, 0.0f, 0.0f);
  auto& lmt = ModelByType<LmtModel>(type_ids::Lmt());
  lmt.SetCubePath(cube_path.string());
  const auto result = RenderGrade();
  const auto input  = Download(device_, plan_.develop_output);
  const auto output = last_grade_pixels_;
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

TEST_F(MetalGradeFixture, MetalDrtPostNeighborhoodPassesReuseWorkspaceImages) {
  ModelByType<ClarityModel>(type_ids::Clarity()).SetValue(20.0f);
  ModelByType<SharpenModel>(type_ids::Sharpen()).SetAmount(10.0f);
  ModelByType<HalationModel>(type_ids::Halation()).SetValue(0.4f);
  ModelByType<FilmGrainModel>(type_ids::FilmGrain()).SetValue(0.3f);
  const auto first = RenderThroughDrtPost();
  EXPECT_EQ(first.post_neighborhood_count, 4U);
  EXPECT_GT(device_.Workspace().Textures().EntryCount(), 0U);
  device_.Workspace().Device().ResetCounters();
  const auto second = RenderThroughDrtPost();
  EXPECT_EQ(second.post_neighborhood_count, 4U);
  EXPECT_EQ(device_.Workspace().Device().PipelineCreateCount(), 0U);
  EXPECT_EQ(device_.Workspace().Device().BufferCreateCount(), 0U);
  EXPECT_EQ(device_.Workspace().Device().HeapCreateCount(), 0U);
}

TEST_F(MetalGradeFixture, MetalSharpenUsesSurroundingPixelsForUnsharpMask) {
  constexpr std::uint32_t width  = 64;
  constexpr std::uint32_t height = 64;
  UseNeighborhoodPlane(width, height, 0.18f, 0.55f);
  auto& sharpen = ModelByType<SharpenModel>(type_ids::Sharpen());
  sharpen.SetAmount(100.0f);
  sharpen.SetRadius(3.0f);
  sharpen.SetThreshold(0.0f);

  const auto result         = RenderThroughDrtPost();
  const auto output         = Download(device_, result.display_post);
  const auto input          = last_display_base_pixels_;
  const auto center         = static_cast<std::size_t>(height / 2) * width + width / 2;
  const auto neighbor_index = center - 1;
  const auto far_index      = static_cast<std::size_t>(height / 2) * width + 2;
  ASSERT_EQ(input.size(), output.size());
  EXPECT_EQ(result.post_neighborhood_count, 1U);
  EXPECT_GT(output[center].r, input[center].r);
  EXPECT_LT(output[neighbor_index].r, input[neighbor_index].r);
  EXPECT_NEAR(output[far_index].r, input[far_index].r, 1.0e-6f);
}

TEST_F(MetalGradeFixture, MetalSharpenDarkRingFollowsPreviewResolution) {
  constexpr std::uint32_t width  = 128;
  constexpr std::uint32_t height = 128;
  auto&                   sharpen = ModelByType<SharpenModel>(type_ids::Sharpen());
  sharpen.SetRadius(4.0f);
  sharpen.SetThreshold(0.0f);

  UseNeighborhoodPlane(width, height, 0.18f, 0.55f);
  sharpen.SetAmount(0.0f);
  const auto full_identity = Download(device_, RenderThroughDrtPost().display_post);
  sharpen.SetAmount(100.0f);
  const auto full_sharpened = Download(device_, RenderThroughDrtPost().display_post);
  const auto full_near      = static_cast<std::size_t>(height / 2) * width + width / 2 + 1U;
  ASSERT_EQ(full_identity.size(), full_sharpened.size());
  EXPECT_GT(full_identity[full_near].r - full_sharpened[full_near].r, 1.0e-4f);

  RenderRequest half_request;
  half_request.resolution.render_scale = 0.5f;
  UseNeighborhoodPlane(width, height, 0.18f, 0.55f, half_request);
  sharpen.SetAmount(0.0f);
  const auto half_identity = Download(device_, RenderThroughDrtPost().display_post);
  sharpen.SetAmount(100.0f);
  const auto half_result    = RenderThroughDrtPost();
  const auto half_sharpened = Download(device_, half_result.display_post);
  ASSERT_EQ(half_identity.size(), static_cast<std::size_t>(64) * 64);
  const auto half_near = static_cast<std::size_t>(32) * 64U + 32U + 1U;
  const auto half_far  = static_cast<std::size_t>(32) * 64U + 32U + 10U;
  EXPECT_EQ(half_result.post_neighborhood_count, 1U);
  EXPECT_GT(half_identity[half_near].r - half_sharpened[half_near].r, 1.0e-5f);
  EXPECT_NEAR(half_sharpened[half_far].r, half_identity[half_far].r, 2.0e-3f);
}

TEST_F(MetalGradeFixture, MetalClarityDarkensDisplaySurroundingsAcrossLargeRadius) {
  constexpr std::uint32_t width  = 96;
  constexpr std::uint32_t height = 96;
  UseNeighborhoodPlane(width, height, 0.22f, 0.48f);
  ModelByType<ClarityModel>(type_ids::Clarity()).SetValue(80.0f);

  const auto result         = RenderThroughDrtPost();
  const auto output         = Download(device_, result.display_post);
  const auto input          = last_display_base_pixels_;
  const auto center         = static_cast<std::size_t>(height / 2) * width + width / 2;
  const auto neighbor_index = center - 1;
  const auto far_index      = static_cast<std::size_t>(height / 2) * width + 1;
  ASSERT_EQ(input.size(), output.size());
  EXPECT_EQ(result.post_neighborhood_count, 1U);
  EXPECT_GE(output[center].r, input[center].r);
  EXPECT_LT(output[neighbor_index].r, input[neighbor_index].r);
  EXPECT_NEAR(output[far_index].r, input[far_index].r, 1.0e-6f);
}

TEST_F(MetalGradeFixture, MetalHalationSpreadsRedLightIntoDarkNeighbors) {
  constexpr std::uint32_t width  = 64;
  constexpr std::uint32_t height = 64;
  UseNeighborhoodPlane(width, height, 0.02f, 1.0f);
  ModelByType<HalationModel>(type_ids::Halation()).SetValue(1.0f);

  const auto result         = RenderThroughDrtPost();
  const auto output         = Download(device_, result.display_post);
  const auto input          = last_display_base_pixels_;
  const auto neighbor_index = static_cast<std::size_t>(height / 2) * width + width / 2 - 1;
  const auto far_index      = static_cast<std::size_t>(height / 2) * width + 2;
  ASSERT_EQ(input.size(), output.size());
  EXPECT_EQ(result.post_neighborhood_count, 1U);
  const float red_spill   = output[neighbor_index].r - input[neighbor_index].r;
  const float green_spill = output[neighbor_index].g - input[neighbor_index].g;
  EXPECT_GT(red_spill, 1.0e-4f);
  EXPECT_GT(red_spill, green_spill * 5.0f);
  EXPECT_NEAR(output[far_index].r, input[far_index].r, 1.0e-6f);
}

TEST_F(MetalGradeFixture, MetalFilmGrainStrengthScalesDeterministicDensityVariation) {
  constexpr std::uint32_t width  = 64;
  constexpr std::uint32_t height = 64;
  UseNeighborhoodPlane(width, height, 0.35f, 0.35f);
  auto& grain = ModelByType<FilmGrainModel>(type_ids::FilmGrain());

  grain.SetValue(0.25f);
  const auto low   = Download(device_, RenderThroughDrtPost().display_post);
  const auto input = last_display_base_pixels_;
  grain.SetValue(0.75f);
  const auto high       = Download(device_, RenderThroughDrtPost().display_post);
  const auto high_again = Download(device_, RenderThroughDrtPost().display_post);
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

TEST_F(MetalGradeFixture, MetalFilmGrainColourIsWarmCoolWithTheQuietestGreen) {
  // film_grain_post.h: the channel correlation and ratio of the 5207 scans of #660.
  constexpr std::uint32_t width  = 128;
  constexpr std::uint32_t height = 128;
  UseNeighborhoodPlane(width, height, 0.35f, 0.35f);
  ModelByType<FilmGrainModel>(type_ids::FilmGrain()).SetValue(0.6f);
  const auto output = Download(device_, RenderThroughDrtPost().display_post);
  const auto colour =
      film_grain_test::MeasureGrainResidualColour(last_display_base_pixels_, output);
  EXPECT_LT(colour.correlation_rb, colour.correlation_rg - 0.08);
  EXPECT_LT(colour.correlation_rb, colour.correlation_gb - 0.08);
  EXPECT_GT(colour.warm_cool_share, 1.8 * colour.green_magenta_share);
  EXPECT_LT(colour.std_dev[1], colour.std_dev[0]);
  EXPECT_LT(colour.std_dev[1], colour.std_dev[2]);
  // Grain that darkens is cool, so cyan grain is not brighter than its surround.
  EXPECT_GT(colour.lightness_warmth_correlation, 0.05);
}

TEST_F(MetalGradeFixture, MetalFilmGrainAtStrengthZeroRunsNoPostPass) {
  constexpr std::uint32_t width  = 64;
  constexpr std::uint32_t height = 64;
  UseNeighborhoodPlane(width, height, 0.35f, 0.35f);
  auto& grain = ModelByType<FilmGrainModel>(type_ids::FilmGrain());
  grain.SetValue(0.0f);
  EXPECT_EQ(RenderThroughDrtPost().post_neighborhood_count, 0U);
  grain.SetValue(0.5f);
  EXPECT_EQ(RenderThroughDrtPost().post_neighborhood_count, 1U);
}

/// Wall time of a full render at 6000 x 4000 with and without film grain, median of 9 renders:
/// Film Grain 100 % at 35mm and at 16mm (plan 'film_grain_format_and_stock_plan.md', phase G4). The
/// difference is the cost of the film grain pass. Run it with --gtest_also_run_disabled_tests.
TEST_F(MetalGradeFixture, DISABLED_FilmGrainCostRecordAt24Megapixels) {
  constexpr std::uint32_t width  = 6000;
  constexpr std::uint32_t height = 4000;
  UseNeighborhoodPlane(width, height, 0.35f, 0.35f);
  auto&      grain    = ModelByType<FilmGrainModel>(type_ids::FilmGrain());
  const auto frame_ms = [&]() {
    const auto start = std::chrono::steady_clock::now();
    device_.BeginRender();
    ExecuteMetalDevelop(device_, plan_, prepared_, document_);
    ExecuteMetalGeometryResample(device_, plan_);
    ExecuteMetalCameraColor(device_, plan_, document_);
    auto grade = ExecuteMetalPrimaryGrade(device_, plan_, prepared_, document_);
    (void)ExecuteMetalDrt(device_, plan_, document_, grade.output_binding);
    device_.EndRender();
    device_.WaitIdle();
    const std::chrono::duration<double, std::milli> elapsed =
        std::chrono::steady_clock::now() - start;
    return elapsed.count();
  };
  const auto median = [&](float value) {
    grain.SetValue(value);
    (void)frame_ms();
    std::vector<double> runs;
    for (int run = 0; run < 9; ++run) runs.push_back(frame_ms());
    std::sort(runs.begin(), runs.end());
    return runs[runs.size() / 2];
  };
  const double without_grain = median(0.0f);
  for (const auto format : {FilmFormat::Film35mm, FilmFormat::Film16mm}) {
    document_.Drt()->Params().ApplyFilmFormat(format);
    const double with_grain = median(1.0f);
    std::cout << "Frame at " << width << " x " << height << ", " << FilmFormatId(format)
              << ": without grain " << without_grain << " ms, with grain " << with_grain
              << " ms, grain " << with_grain - without_grain << " ms\n";
  }
}

TEST_F(MetalGradeFixture, MetalPrimaryGradeMatchesCudaReferenceWithinTolerance) {
  ModelByType<Cat02WhiteBalanceModel>(type_ids::Cat02WhiteBalance()).SetTemperature(4300.0f);
  ModelByType<ExposureModel>(type_ids::Exposure()).SetValue(0.5f);
  ModelByType<ContrastModel>(type_ids::Contrast()).SetValue(40.0f);
  ModelByType<WhiteModel>(type_ids::White()).SetValue(60.0f);
  ModelByType<BlackModel>(type_ids::Black()).SetValue(-45.0f);
  ModelByType<SaturationModel>(type_ids::Saturation()).SetValue(1.2f);
  const auto result = RenderGrade();
  const auto input  = Download(device_, plan_.develop_output);
  const auto output = last_grade_pixels_;
  ASSERT_EQ(input.size(), output.size());
  ASSERT_FALSE(input.empty());

  // The records as the grade pass packs them, and the first record of each slot.
  std::vector<GradeAdjustmentParams> params;
  std::vector<std::size_t>           slot_starts;
  auto*                              grade = document_.PrimaryGrade();
  ASSERT_NE(plan_.FirstGrade(), nullptr);
  for (const auto& compiled : plan_.FirstGrade()->adjustments) {
    auto* model = grade->FindAdjustment(compiled.instance_id);
    ASSERT_NE(model, nullptr);
    const auto behavior = TryResolveAdjustmentBehavior(compiled.type);
    if (!behavior.has_value() || IsLocalToneBehavior(*behavior)) {
      continue;
    }
    if (compiled.algorithm == CompiledAdjustmentAlgorithm::Neighborhood &&
        MakeGradeRuntimeParams(*model, *behavior).values[0] == 0.0f) {
      continue;
    }
    slot_starts.push_back(tone_curve_test::AppendGradeSlotRecords(params, *model, *behavior));
  }

  float max_err = 0.0f;
  for (std::size_t i = 0; i < input.size(); ++i) {
    Rgba cpu = input[i];
    for (const auto start : slot_starts) {
      cpu = CpuApplyAdjustment(cpu, params[start], static_cast<std::uint32_t>(i));
    }
    max_err = std::max(max_err, std::fabs(cpu.r - output[i].r));
    max_err = std::max(max_err, std::fabs(cpu.g - output[i].g));
    max_err = std::max(max_err, std::fabs(cpu.b - output[i].b));
  }
  EXPECT_LT(max_err, 2.0e-4f);
}

TEST_F(MetalGradeFixture, MetalUnknownAdjustmentIsRejectedAtInsert) {
  EXPECT_THROW(document_.InsertAdjustment(
                   document_.PrimaryGrade()->Id(), document_.PrimaryGrade()->AdjustmentCount(),
                   AdjustmentInstanceId{"grade.primary.tint"}, std::make_unique<TintModel>()),
               std::runtime_error);
}

TEST_F(MetalGradeFixture, MetalPrimaryGradeMissingMetallibThrowsExplicitError) {
  EXPECT_THROW((void)metal::ComputePipelineCache::Instance().GetPipelineState(
                   "/alcedo/missing/primary_grade.metallib", "primary_grade_pointwise",
                   "Metal PrimaryGrade"),
               std::runtime_error);
}

}  // namespace
}  // namespace alcedo
