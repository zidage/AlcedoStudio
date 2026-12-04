//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <opencv2/core.hpp>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef HAVE_CUDA
#include <cuda_runtime.h>

#include "edit/runtime/cuda/cuda_render_device.hpp"
#endif

#include "../../support/default_document_with_method.hpp"
#include "../graph/test_camera_profile.hpp"
#include "../input/prepared_raw_test_support.hpp"
#include "edit/graph/film_print_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/operators/models/i_operator_model.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/operators/models/sharpen_model.hpp"
#include "edit/runtime/executor_role.hpp"
#include "edit/runtime/film/film_print_resources.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/opencl/opencl_renderer.hpp"
#include "edit/scope/detail/scope_opencl_shared.hpp"
#include "edit/scope/final_display_frame_tap.hpp"
#include "edit/scope/scope_analyzer.hpp"
#include "image/image_buffer.hpp"
#include "opencl/opencl_api_counters.hpp"
#include "opencl/opencl_context.hpp"
#include "opencl/opencl_runtime.hpp"
#include "support/render_snapshot_source.hpp"

namespace alcedo {
namespace {

struct Rgba {
  float r = 0.0f;
  float g = 0.0f;
  float b = 0.0f;
  float a = 1.0f;
};

auto HasOpenClImageDevice() -> bool {
  if (!TryInitializeOpenClRuntime()) {
    return false;
  }
  return OpenClContext::Instance().Capabilities().image_support;
}

#ifdef HAVE_CUDA
auto HasCudaDevice() -> bool {
  int count = 0;
  return ::cudaGetDeviceCount(&count) == cudaSuccess && count > 0;
}
#endif

auto MakeEncodedImage(std::uint8_t tag) -> std::shared_ptr<ImageBuffer> {
  std::vector<std::uint8_t> bytes(64, tag);
  bytes[0] = tag;
  bytes[1] = 0x5A;
  return std::make_shared<ImageBuffer>(std::move(bytes));
}

auto MakeUnpacker() -> PreparedSourceCache::UnpackFn {
  return [](std::span<const std::byte>, DecodeRes decode_res) {
    const auto pattern = gpu_dag_test::MakeRggbPattern();
    return RawInputLoader::FromUnpackedCfa(gpu_dag_test::MakeU16CfaPlane(32, 32, pattern), pattern,
                                           gpu_dag_test::DefaultLinearization(),
                                           gpu_dag_test::FullSensor(32, 32), decode_res);
  };
}

auto MakeUnpackerFor(std::uint32_t width, std::uint32_t height)
    -> PreparedSourceCache::UnpackFn {
  return [width, height](std::span<const std::byte>, DecodeRes decode_res) {
    const auto pattern = gpu_dag_test::MakeRggbPattern();
    return RawInputLoader::FromUnpackedCfa(gpu_dag_test::MakeU16CfaPlane(width, height, pattern),
                                           pattern, gpu_dag_test::DefaultLinearization(),
                                           gpu_dag_test::FullSensor(width, height), decode_res);
  };
}

auto AllFinite(const std::vector<Rgba>& pixels) -> bool {
  if (pixels.empty()) {
    return false;
  }
  return std::all_of(pixels.begin(), pixels.end(), [](const Rgba& pixel) {
    return std::isfinite(pixel.r) && std::isfinite(pixel.g) && std::isfinite(pixel.b) &&
           std::isfinite(pixel.a);
  });
}

auto MaxRgb(const std::vector<Rgba>& pixels) -> float {
  float max_value = 0.0f;
  for (const auto& pixel : pixels) {
    max_value = std::max(max_value, std::max(pixel.r, std::max(pixel.g, pixel.b)));
  }
  return max_value;
}

auto IsolatedBrightCount(const std::vector<Rgba>& pixels, std::uint32_t width, std::uint32_t height,
                         float bright_floor, float neighbor_ceiling) -> std::size_t {
  if (pixels.size() != static_cast<std::size_t>(width) * height) return pixels.size();
  std::size_t isolated = 0;
  auto        at       = [&](std::uint32_t x, std::uint32_t y) -> const Rgba& {
    return pixels[static_cast<std::size_t>(y) * width + x];
  };
  auto peak = [&](const Rgba& pixel) { return std::max(pixel.r, std::max(pixel.g, pixel.b)); };
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      if (!(peak(at(x, y)) > bright_floor)) continue;
      float neighbor_max = 0.0f;
      if (x > 0) neighbor_max = std::max(neighbor_max, peak(at(x - 1, y)));
      if (x + 1 < width) neighbor_max = std::max(neighbor_max, peak(at(x + 1, y)));
      if (y > 0) neighbor_max = std::max(neighbor_max, peak(at(x, y - 1)));
      if (y + 1 < height) neighbor_max = std::max(neighbor_max, peak(at(x, y + 1)));
      if (neighbor_max < neighbor_ceiling) ++isolated;
    }
  }
  return isolated;
}

auto MaxAbsError(const std::vector<Rgba>& lhs, const std::vector<Rgba>& rhs) -> float {
  if (lhs.size() != rhs.size()) {
    return INFINITY;
  }
  float error = 0.0f;
  for (std::size_t index = 0; index < lhs.size(); ++index) {
    error = std::max(error, std::fabs(lhs[index].r - rhs[index].r));
    error = std::max(error, std::fabs(lhs[index].g - rhs[index].g));
    error = std::max(error, std::fabs(lhs[index].b - rhs[index].b));
    error = std::max(error, std::fabs(lhs[index].a - rhs[index].a));
  }
  return error;
}

auto HostRgbaIsFinite(const std::shared_ptr<ImageBuffer>& image) -> bool {
  if (!image || !image->cpu_data_valid_) {
    return false;
  }
  const auto& mat = image->GetCPUData();
  if (mat.empty() || mat.type() != CV_32FC4) {
    return false;
  }
  for (int row = 0; row < mat.rows; ++row) {
    const auto* pixels = mat.ptr<cv::Vec4f>(row);
    for (int col = 0; col < mat.cols; ++col) {
      for (int channel = 0; channel < 4; ++channel) {
        if (!std::isfinite(pixels[col][channel])) {
          return false;
        }
      }
    }
  }
  return true;
}

auto CompareHostRgba(const std::shared_ptr<ImageBuffer>& left,
                     const std::shared_ptr<ImageBuffer>& right, float max_abs) -> bool {
  if (!left || !right || !left->cpu_data_valid_ || !right->cpu_data_valid_) {
    return false;
  }
  const auto& a = left->GetCPUData();
  const auto& b = right->GetCPUData();
  if (a.empty() || b.empty() || a.size() != b.size() || a.type() != CV_32FC4 ||
      b.type() != CV_32FC4) {
    return false;
  }
  for (int row = 0; row < a.rows; ++row) {
    const auto* pa = a.ptr<cv::Vec4f>(row);
    const auto* pb = b.ptr<cv::Vec4f>(row);
    for (int col = 0; col < a.cols; ++col) {
      for (int channel = 0; channel < 3; ++channel) {
        if (!std::isfinite(pa[col][channel]) || !std::isfinite(pb[col][channel])) {
          return false;
        }
        if (std::abs(pa[col][channel] - pb[col][channel]) > max_abs) {
          return false;
        }
      }
    }
  }
  return true;
}

auto Download(OpenClRenderDevice& device, const GraphValueId& id) -> std::vector<Rgba> {
  device.WaitIdle();
  const auto* lease = device.Workspace().Images().Find(id);
  EXPECT_NE(lease, nullptr);
  if (lease == nullptr) {
    return {};
  }
  const auto&       texture = lease->Texture();
  std::vector<Rgba> pixels(static_cast<std::size_t>(texture.Width()) * texture.Height());
  device.Workspace().Device().DownloadTexture2D(
      texture,
      std::span<std::byte>(reinterpret_cast<std::byte*>(pixels.data()),
                           pixels.size() * sizeof(Rgba)),
      device.CommandContext());
  return pixels;
}

#ifdef HAVE_CUDA
auto Download(CudaRenderDevice& device, const GraphValueId& id) -> std::vector<Rgba> {
  device.WaitIdle();
  const auto* lease = device.Workspace().Images().Find(id);
  EXPECT_NE(lease, nullptr);
  if (lease == nullptr) {
    return {};
  }
  const auto&       texture = lease->Texture();
  std::vector<Rgba> pixels(static_cast<std::size_t>(texture.Width()) * texture.Height());
  device.Workspace().Device().DownloadTexture2D(
      texture,
      std::span<std::byte>(reinterpret_cast<std::byte*>(pixels.data()),
                           pixels.size() * sizeof(Rgba)),
      device.CommandContext());
  return pixels;
}
#endif

class OpenClDrtFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    if (!HasOpenClImageDevice()) {
      GTEST_SKIP() << "No OpenCL image device available.";
    }
    document_ = test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::OpenDrt);
    gpu_dag_test::EnsureTestCameraProfile(document_);
    input_  = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(16, 12),
                                            gpu_dag_test::FullSensor(16, 12));
    plan_   = GraphCompiler::Compile(document_, input_.CompileSource(), RenderRequest{});
    device_ = std::make_unique<OpenClRenderDevice>();
  }

  auto Render() -> GraphValueId { return device_->Execute(plan_, input_, document_); }

  auto RenderDarkChromaticNoise(DrtMethod method, float saturation, float sharpen_amount)
      -> std::vector<Rgba> {
    constexpr std::uint32_t width  = 64;
    constexpr std::uint32_t height = 48;
    document_ = test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::OpenDrt);
    gpu_dag_test::EnsureTestCameraProfile(document_);
    auto drt_params   = document_.Drt()->Params().Params();
    drt_params.method = method;
    document_.Drt()->Params().ReplaceParams(drt_params);
    auto* saturation_model = dynamic_cast<SaturationModel*>(
        document_.PrimaryGrade()->FindAdjustmentByType(type_ids::Saturation()));
    if (saturation_model == nullptr) {
      ADD_FAILURE() << "Default pipeline is missing saturation";
      return {};
    }
    saturation_model->SetValue(saturation);
    if (sharpen_amount > 0.0f) {
      auto* sharpen_model =
          dynamic_cast<SharpenModel*>(document_.Drt()->FindAdjustmentByType(type_ids::Sharpen()));
      if (sharpen_model == nullptr) {
        ADD_FAILURE() << "Default pipeline is missing sharpen";
        return {};
      }
      sharpen_model->SetAmount(sharpen_amount);
      sharpen_model->SetRadius(3.0f);
      sharpen_model->SetThreshold(0.0f);
    }
    input_ = RawInputLoader::FromDirectRgb(
        gpu_dag_test::MakeDarkChromaticNoisePlane(width, height, 0.0015f),
        gpu_dag_test::FullSensor(width, height));
    plan_ = GraphCompiler::Compile(document_, input_.CompileSource(), RenderRequest{});
    return Download(*device_, Render());
  }

  void RenderCrushedExposureAndExpectDark(DrtMethod method, float exposure_ev, HostImagePlane plane,
                                          std::uint32_t width, std::uint32_t height,
                                          float max_rgb_ceiling) {
    document_ = test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::OpenDrt);
    gpu_dag_test::EnsureTestCameraProfile(document_);
    auto drt_params   = document_.Drt()->Params().Params();
    drt_params.method = method;
    document_.Drt()->Params().ReplaceParams(drt_params);
    auto* exposure = dynamic_cast<ExposureModel*>(
        document_.PrimaryGrade()->FindAdjustmentByType(type_ids::Exposure()));
    ASSERT_NE(exposure, nullptr);
    exposure->SetValue(exposure_ev);
    input_ =
        RawInputLoader::FromDirectRgb(std::move(plane), gpu_dag_test::FullSensor(width, height));
    plan_             = GraphCompiler::Compile(document_, input_.CompileSource(), RenderRequest{});
    const auto pixels = Download(*device_, Render());
    ASSERT_EQ(pixels.size(), static_cast<std::size_t>(width) * height);
    ASSERT_TRUE(AllFinite(pixels));
    EXPECT_EQ(IsolatedBrightCount(pixels, width, height, 0.98f, 0.25f), 0U)
        << "max_display=" << MaxRgb(pixels);
    EXPECT_LT(MaxRgb(pixels), max_rgb_ceiling);
  }

  PipelineDocument                    document_;
  PreparedRawInput                    input_;
  ExecutionPlan                       plan_;
  std::unique_ptr<OpenClRenderDevice> device_;
};

// ALDRT has a Vulkan implementation only (aldrt_display_transform_plan.md, section 2.6).
TEST_F(OpenClDrtFixture, OpenClDrtReportsThatAldrtIsNotImplemented) {
  auto params   = document_.Drt()->Params().Params();
  params.method = DrtMethod::Aldrt;
  document_.Drt()->Params().ReplaceParams(params);
  plan_ = GraphCompiler::Compile(document_, input_.CompileSource(), RenderRequest{});
  try {
    (void)Render();
    FAIL() << "OpenCL rendered a document with ALDRT";
  } catch (const std::runtime_error& error) {
    EXPECT_NE(std::string(error.what()).find("ALDRT is not implemented on OpenCL."),
              std::string::npos)
        << error.what();
  }
  EXPECT_FALSE(device_->Workspace().IsRendering());
  // The device renders the next document; the failure left no state behind.
  params.method = DrtMethod::Aces20;
  document_.Drt()->Params().ReplaceParams(params);
  plan_             = GraphCompiler::Compile(document_, input_.CompileSource(), RenderRequest{});
  const auto pixels = Download(*device_, Render());
  ASSERT_FALSE(pixels.empty());
  EXPECT_TRUE(AllFinite(pixels));
}

TEST_F(OpenClDrtFixture, NegativeScanOnOpenClReportsThatAldrtIsNotImplemented) {
  // The Negative Scan form of Film Print shows its linear AP1 through ALDRT (ALDRT plan, phase
  // AL3), so OpenCL refuses it as it refuses method ALDRT.
  if (!std::filesystem::exists(FilmPrintResourceDirectory() / "manifest.json")) {
    GTEST_SKIP() << "No film print resources at " << FilmPrintResourceDirectory().string()
                 << ". Configure with ALCEDO_FILM_PRINT_RESOURCE_DIR. This is not a pass.";
  }
  DrtParameterUpdate scan;
  scan.method              = DrtMethod::FilmPrint;
  scan.film_negative       = std::string{"kodak_5207"};
  scan.film_print_material = std::string{kFilmNegativeScanId};
  scan.film_scene_light    = std::string{"reference"};
  document_.Drt()->Params().ApplyUpdate(scan);
  plan_ = GraphCompiler::Compile(document_, input_.CompileSource(), RenderRequest{});
  try {
    (void)Render();
    FAIL() << "OpenCL rendered a document with Negative Scan";
  } catch (const std::runtime_error& error) {
    EXPECT_NE(std::string(error.what()).find("ALDRT is not implemented on OpenCL."),
              std::string::npos)
        << error.what();
  }
  EXPECT_FALSE(device_->Workspace().IsRendering());
  // A print of the same negative renders: the failure left no state behind.
  DrtParameterUpdate print;
  print.film_print_material = std::string{"kodak_2383"};
  document_.Drt()->Params().ApplyUpdate(print);
  plan_             = GraphCompiler::Compile(document_, input_.CompileSource(), RenderRequest{});
  const auto pixels = Download(*device_, Render());
  ASSERT_FALSE(pixels.empty());
  EXPECT_TRUE(AllFinite(pixels));
}

TEST_F(OpenClDrtFixture, FilmPrintMatchesCudaReferenceWithinTolerance) {
#ifndef HAVE_CUDA
  GTEST_SKIP() << "CUDA reference is not enabled in this build.";
#else
  if (!HasCudaDevice()) {
    GTEST_SKIP() << "No CUDA device available for the reference render.";
  }
  if (!std::filesystem::exists(FilmPrintResourceDirectory() / "manifest.json")) {
    GTEST_SKIP() << "No film print resources at " << FilmPrintResourceDirectory().string()
                 << ". Configure with ALCEDO_FILM_PRINT_RESOURCE_DIR. This is not a pass.";
  }
  constexpr std::uint32_t kWidth  = 1024;
  constexpr std::uint32_t kHeight = 768;
  input_ = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(kWidth, kHeight),
                                         gpu_dag_test::FullSensor(kWidth, kHeight));
  // A tungsten stock on Cine Look has a negative grade, and a daylight stock has neither step.
  for (const auto* negative : {"kodak_5207", "kodak_5219", "kodak_portra_400"}) {
    for (const auto* material : {"kodak_2383", "cine_look"}) {
      SCOPED_TRACE(std::string{negative} + " on " + material);
      auto document = test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::OpenDrt);
      gpu_dag_test::EnsureTestCameraProfile(document);
      DrtParameterUpdate update;
      update.method              = DrtMethod::FilmPrint;
      update.encoding_space      = DrtColorSpace::Rec709;
      update.encoding_eotf       = DrtEotf::SrgbPiecewise;
      update.film_negative       = negative;
      update.film_print_material = material;
      update.film_light_spread   = 2.5f;
      update.film_halation       = 4.0f;
      update.film_enlarger_flare = 0.05f;
      document.Drt()->Params().ApplyUpdate(update);
      const auto plan   = GraphCompiler::Compile(document, input_.CompileSource(), RenderRequest{});
      const auto opencl = Download(*device_, device_->Execute(plan, input_, document));
      CudaRenderDevice cuda_device;
      const auto       cuda = Download(cuda_device, cuda_device.Execute(plan, input_, document));
      ASSERT_EQ(opencl.size(), cuda.size());
      ASSERT_TRUE(AllFinite(opencl));
      EXPECT_LT(MaxAbsError(opencl, cuda), 1.0f / 255.0f);
    }
  }
#endif
}

TEST_F(OpenClDrtFixture, ReversalFilmPrintMatchesCudaReferenceWithinTolerance) {
#ifndef HAVE_CUDA
  GTEST_SKIP() << "CUDA reference is not enabled in this build.";
#else
  if (!HasCudaDevice()) {
    GTEST_SKIP() << "No CUDA device available for the reference render.";
  }
  if (!std::filesystem::exists(FilmPrintResourceDirectory() / "manifest.json")) {
    GTEST_SKIP() << "No film print resources at " << FilmPrintResourceDirectory().string()
                 << ". Configure with ALCEDO_FILM_PRINT_RESOURCE_DIR. This is not a pass.";
  }
  constexpr std::uint32_t kWidth  = 1024;
  constexpr std::uint32_t kHeight = 768;
  input_ = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(kWidth, kHeight),
                                         gpu_dag_test::FullSensor(kWidth, kHeight));
  // The light table form, with the loupe flare and a scene light that keeps its cast.
  for (const auto film : kFilmReversalIds) {
    SCOPED_TRACE(std::string{film});
    auto document = test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::OpenDrt);
    gpu_dag_test::EnsureTestCameraProfile(document);
    DrtParameterUpdate update;
    update.method              = DrtMethod::FilmPrint;
    update.encoding_space      = DrtColorSpace::Rec709;
    update.encoding_eotf       = DrtEotf::SrgbPiecewise;
    update.film_negative       = std::string{film};
    update.film_scene_light    = "tungsten";
    update.film_light_spread   = 2.5f;
    update.film_halation       = 4.0f;
    update.film_enlarger_flare = 0.05f;
    document.Drt()->Params().ApplyUpdate(update);
    const auto plan   = GraphCompiler::Compile(document, input_.CompileSource(), RenderRequest{});
    const auto opencl = Download(*device_, device_->Execute(plan, input_, document));
    CudaRenderDevice cuda_device;
    const auto       cuda = Download(cuda_device, cuda_device.Execute(plan, input_, document));
    ASSERT_EQ(opencl.size(), cuda.size());
    ASSERT_TRUE(AllFinite(opencl));
    const auto largest = MaxAbsError(opencl, cuda);
    std::cout << film << ": OpenCL against CUDA, largest " << largest * 255.0f << " codes\n";
    EXPECT_LT(largest, 1.0f / 255.0f);
  }
#endif
}

TEST_F(OpenClDrtFixture, NegativeScanFilmPrintMatchesCudaReferenceWithinTolerance) {
#ifndef HAVE_CUDA
  GTEST_SKIP() << "CUDA reference is not enabled in this build.";
#else
  if (!HasCudaDevice()) {
    GTEST_SKIP() << "No CUDA device available for the reference render.";
  }
  if (!std::filesystem::exists(FilmPrintResourceDirectory() / "manifest.json")) {
    GTEST_SKIP() << "No film print resources at " << FilmPrintResourceDirectory().string()
                 << ". Configure with ALCEDO_FILM_PRINT_RESOURCE_DIR. This is not a pass.";
  }
  constexpr std::uint32_t kWidth  = 1024;
  constexpr std::uint32_t kHeight = 768;
  input_ = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(kWidth, kHeight),
                                         gpu_dag_test::FullSensor(kWidth, kHeight));
  // Negative Scan (issue 664) on a negative with both parts of the inhibition, one with no
  // inhibition, and a tungsten stock under a scene light that keeps its cast; auto colour off and
  // Neutral; As Shot at a colour temperature between grid lights; another scanner; and an HDR
  // encoding. Negative Scan shows through ALDRT, which OpenCL and CUDA do not implement (ALDRT
  // plan, phase AL3), so the comparison reads the linear AP1 of the scan stages; the encoding does
  // not change it.
  struct Case {
    const char* negative;
    const char* light;
    const char* auto_colour;
    bool        other_scanner;
    bool        hdr;
  };
  for (const auto& [negative, light, auto_colour, other_scanner, hdr] :
       {Case{"kodak_5207", "reference", "off", false, false},
        Case{"kodak_gold_200", "reference", "neutral", false, false},
        Case{"kodak_5219", "daylight", "neutral", false, false},
        Case{"kodak_5219", "as_shot", "off", true, false},
        Case{"kodak_portra_400", "as_shot", "neutral", false, true}}) {
    SCOPED_TRACE(std::string{negative} + " under " + light + ", auto " + auto_colour +
                 (other_scanner ? ", another scanner" : "") + (hdr ? ", Rec. 2020 PQ" : ""));
    auto document = test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::OpenDrt);
    gpu_dag_test::EnsureTestCameraProfile(document);
    auto develop        = document.Develop()->Params().Params();
    develop.wb_mode     = "as_shot";
    develop.as_shot_cct = 5650.0f;
    document.Develop()->Params().ReplaceParams(std::move(develop));
    DrtParameterUpdate update;
    update.method              = DrtMethod::FilmPrint;
    update.encoding_space      = hdr ? DrtColorSpace::Rec2020 : DrtColorSpace::Rec709;
    update.encoding_eotf       = hdr ? DrtEotf::St2084 : DrtEotf::SrgbPiecewise;
    update.peak_luminance      = hdr ? 1000.0f : 100.0f;
    update.film_negative       = std::string{negative};
    update.film_print_material = std::string{kFilmNegativeScanId};
    update.film_scene_light    = std::string{light};
    update.film_scan_auto      = std::string{auto_colour};
    update.film_light_spread   = 2.5f;
    update.film_halation       = 4.0f;
    if (other_scanner) {
      update.film_scanner_red_nm   = 630.0f;
      update.film_scanner_width_nm = 60.0f;
      update.film_scanner_light    = std::string{"equal_energy"};
    }
    document.Drt()->Params().ApplyUpdate(update);
    auto plan = GraphCompiler::Compile(document, input_.CompileSource(), RenderRequest{});
    plan.film_scan_linear_output = true;
    const auto       opencl      = Download(*device_, device_->Execute(plan, input_, document));
    CudaRenderDevice cuda_device;
    const auto       cuda = Download(cuda_device, cuda_device.Execute(plan, input_, document));
    ASSERT_EQ(opencl.size(), cuda.size());
    ASSERT_TRUE(AllFinite(opencl));
    const auto largest = MaxAbsError(opencl, cuda);
    std::cout << negative << " on Negative Scan (linear AP1), auto " << auto_colour
              << ": OpenCL against CUDA, largest " << largest * 255.0f << " codes\n";
    EXPECT_LT(largest, 1.0f / 255.0f);
  }
#endif
}

TEST_F(OpenClDrtFixture, BothDrtMethodsKeepHighSaturationDarkNoiseBelowWhite) {
  for (const auto method : {DrtMethod::Aces20, DrtMethod::OpenDrt}) {
    SCOPED_TRACE(method == DrtMethod::Aces20 ? "ACES 2.0" : "OpenDRT");
    const auto pixels = RenderDarkChromaticNoise(method, 2.0f, 0.0f);
    ASSERT_TRUE(AllFinite(pixels));
    float maximum = 0.0f;
    for (const auto& pixel : pixels)
      maximum = std::max(maximum, std::max({pixel.r, pixel.g, pixel.b}));
    EXPECT_LT(maximum, 0.45f);
  }
}

TEST_F(OpenClDrtFixture, BothDrtMethodsApplySharpenAfterDisplayTransformWithoutWhitePixels) {
  for (const auto method : {DrtMethod::Aces20, DrtMethod::OpenDrt}) {
    SCOPED_TRACE(method == DrtMethod::Aces20 ? "ACES 2.0" : "OpenDRT");
    const auto pixels = RenderDarkChromaticNoise(method, 1.0f, 100.0f);
    ASSERT_TRUE(AllFinite(pixels));
    float maximum = 0.0f;
    for (const auto& pixel : pixels)
      maximum = std::max(maximum, std::max({pixel.r, pixel.g, pixel.b}));
    EXPECT_LT(maximum, 0.98f);
  }
}

TEST_F(OpenClDrtFixture, Aces20CrushedExposureHueWheelHasNoIsolatedWhitePixels) {
  constexpr std::uint32_t kHues = 72;
  RenderCrushedExposureAndExpectDark(DrtMethod::Aces20, -8.0f,
                                     gpu_dag_test::MakeSaturatedHueWheelPlane(kHues, 0.18f), kHues,
                                     1, 0.55f);
}

TEST_F(OpenClDrtFixture, OpenDrtCrushedExposureHueWheelHasNoIsolatedWhitePixels) {
  constexpr std::uint32_t kHues = 72;
  RenderCrushedExposureAndExpectDark(DrtMethod::OpenDrt, -8.0f,
                                     gpu_dag_test::MakeSaturatedHueWheelPlane(kHues, 0.18f), kHues,
                                     1, 0.55f);
}

TEST_F(OpenClDrtFixture, Aces20CrushedExposureChromaticSceneHasNoIsolatedWhitePixels) {
  constexpr std::uint32_t kWidth  = 48;
  constexpr std::uint32_t kHeight = 32;
  RenderCrushedExposureAndExpectDark(
      DrtMethod::Aces20, -10.0f, gpu_dag_test::MakeDarkChromaticNoisePlane(kWidth, kHeight, 0.18f),
      kWidth, kHeight, 0.45f);
}

TEST_F(OpenClDrtFixture, OpenDrtCrushedExposureChromaticSceneHasNoIsolatedWhitePixels) {
  constexpr std::uint32_t kWidth  = 48;
  constexpr std::uint32_t kHeight = 32;
  RenderCrushedExposureAndExpectDark(
      DrtMethod::OpenDrt, -10.0f, gpu_dag_test::MakeDarkChromaticNoisePlane(kWidth, kHeight, 0.18f),
      kWidth, kHeight, 0.45f);
}

TEST_F(OpenClDrtFixture, OpenClDrtAcesMatchesCudaReferenceWithinTolerance) {
#ifndef HAVE_CUDA
  GTEST_SKIP() << "CUDA reference is not enabled in this build.";
#else
  if (!HasCudaDevice()) {
    GTEST_SKIP() << "No CUDA device available for the reference render.";
  }

  auto aces   = document_.Drt()->Params().Params();
  aces.method = DrtMethod::Aces20;
  document_.Drt()->Params().ReplaceParams(aces);
  const auto opencl_pixels = Download(*device_, Render());

  auto       cuda_document = test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::OpenDrt);
  gpu_dag_test::EnsureTestCameraProfile(cuda_document);
  cuda_document.Drt()->Params().ReplaceParams(aces);
  CudaRenderDevice cuda_device;
  const auto       cuda_plan = GraphCompiler::Compile(cuda_document, input_.CompileSource(), {});
  const auto       cuda_pixels =
      Download(cuda_device, cuda_device.Execute(cuda_plan, input_, cuda_document));

  ASSERT_EQ(opencl_pixels.size(), cuda_pixels.size());
  ASSERT_TRUE(AllFinite(opencl_pixels));
  ASSERT_TRUE(AllFinite(cuda_pixels));
  EXPECT_LT(MaxAbsError(opencl_pixels, cuda_pixels), 5.0e-3f);
#endif
}

TEST_F(OpenClDrtFixture, OpenClDrtOpenDrtMatchesCudaReferenceWithinTolerance) {
#ifndef HAVE_CUDA
  GTEST_SKIP() << "CUDA reference is not enabled in this build.";
#else
  if (!HasCudaDevice()) {
    GTEST_SKIP() << "No CUDA device available for the reference render.";
  }

  const auto opencl_pixels = Download(*device_, Render());
  auto       cuda_document = test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::OpenDrt);
  gpu_dag_test::EnsureTestCameraProfile(cuda_document);
  CudaRenderDevice cuda_device;
  const auto       cuda_plan = GraphCompiler::Compile(cuda_document, input_.CompileSource(), {});
  const auto       cuda_pixels =
      Download(cuda_device, cuda_device.Execute(cuda_plan, input_, cuda_document));

  ASSERT_EQ(opencl_pixels.size(), cuda_pixels.size());
  ASSERT_TRUE(AllFinite(opencl_pixels));
  ASSERT_TRUE(AllFinite(cuda_pixels));
  EXPECT_LT(MaxAbsError(opencl_pixels, cuda_pixels), 5.0e-3f);
#endif
}

TEST_F(OpenClDrtFixture, Aces20HueSweepStaysFiniteWithoutIsolatedBlackPixels) {
  constexpr std::uint32_t kHues = 360;
  auto                    aces  = document_.Drt()->Params().Params();
  aces.method                   = DrtMethod::Aces20;
  document_.Drt()->Params().ReplaceParams(aces);
  input_ = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeSaturatedHueWheelPlane(kHues, 4.0f),
                                         gpu_dag_test::FullSensor(kHues, 1));
  plan_  = GraphCompiler::Compile(document_, input_.CompileSource(), RenderRequest{});
  const auto pixels = Download(*device_, Render());
  ASSERT_EQ(pixels.size(), static_cast<std::size_t>(kHues));
  ASSERT_TRUE(AllFinite(pixels));

  auto        luma = [](const Rgba& p) { return 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b; };
  std::size_t isolated_black = 0;
  for (std::uint32_t i = 0; i < kHues; ++i) {
    const float prev           = luma(pixels[(i + kHues - 1) % kHues]);
    const float curr           = luma(pixels[i]);
    const float next           = luma(pixels[(i + 1) % kHues]);
    const float neighbor_floor = std::min(prev, next);
    if (neighbor_floor > 0.08f && curr < 0.25f * neighbor_floor) {
      ++isolated_black;
    }
  }
  EXPECT_EQ(isolated_black, 0U);
}

TEST_F(OpenClDrtFixture, OpenClDrtPackedWriteDoesNotCopyFullDto) {
  OperatorModelFullDtoCopyCount::Reset();
  (void)Render();
  EXPECT_EQ(OperatorModelFullDtoCopyCount::Peek(), 0);
}

TEST_F(OpenClDrtFixture, OpenClDrtEditReexecutesGradesAndRunsDisplayTransform) {
  (void)Download(*device_, Render());
  device_->ResetPassStats();
  device_->Workspace().Device().ResetCounters();

  auto params           = document_.Drt()->Params().Params();
  params.peak_luminance = 200.0f;
  document_.Drt()->Params().ReplaceParams(params);
  ASSERT_TRUE(AllFinite(Download(*device_, Render())));
  const auto stats = device_->PassStats();
  EXPECT_EQ(stats.source_h2d_count, 0U);
  EXPECT_EQ(stats.sensor_develop_execute, 0U);
  EXPECT_EQ(stats.geometry_execute, 0U);
  EXPECT_EQ(stats.camera_color_execute, 0U);
  EXPECT_EQ(stats.primary_grade_execute, 1U);
  EXPECT_EQ(stats.drt_execute, 1U);
  EXPECT_EQ(stats.drt_skip, 0U);

  device_->ResetPassStats();
  device_->Workspace().Device().ResetCounters();
  ASSERT_TRUE(AllFinite(Download(*device_, Render())));
  EXPECT_EQ(device_->PassStats().drt_execute, 0U);
  EXPECT_EQ(device_->PassStats().drt_skip, 1U);
  EXPECT_EQ(device_->Workspace().Device().TextureCreateCount(), 0U);
  EXPECT_EQ(device_->Workspace().Device().BufferCreateCount(), 0U);
}

enum class PresentEvent {
  Bind,
  Ensure,
  Map,
  Unmap,
  Submit,
  Notify,
};

class RecordingOpenClPresentSink : public IFrameSink {
 public:
  explicit RecordingOpenClPresentSink(bool compatible = true) : compatible_(compatible) {}

  ~RecordingOpenClPresentSink() override { ReleaseImage(); }

  void EnsureSize(int width, int height) override {
    events_.push_back(PresentEvent::Ensure);
    if (width_ != width || height_ != height) {
      ReleaseImage();
      width_  = width;
      height_ = height;
      cl_image_format format{};
      format.image_channel_order     = CL_RGBA;
      format.image_channel_data_type = CL_FLOAT;
      cl_image_desc descriptor{};
      descriptor.image_type   = CL_MEM_OBJECT_IMAGE2D;
      descriptor.image_width  = static_cast<std::size_t>(width);
      descriptor.image_height = static_cast<std::size_t>(height);
      cl_int error            = CL_SUCCESS;
      image_ = clCreateImage(OpenClContext::Instance().Context(), CL_MEM_READ_WRITE, &format,
                             &descriptor, nullptr, &error);
      if (error != CL_SUCCESS || image_ == nullptr) {
        throw std::runtime_error("RecordingOpenClPresentSink: clCreateImage failed");
      }
    }
  }

  auto MapResourceForWrite(FrameMemoryDomain preferred_domain) -> FrameWriteMapping override {
    events_.push_back(PresentEvent::Map);
    preferred_domain_ = preferred_domain;
    mapped_           = true;
    FrameWriteMapping mapping;
    mapping.data         = reinterpret_cast<void*>(image_);
    mapping.row_bytes    = compatible_ ? static_cast<std::size_t>(width_) * sizeof(float) * 4U : 0;
    mapping.pixel_format = FramePixelFormat::RGBA32F;
    mapping.memory_domain =
        compatible_ ? FrameMemoryDomain::OpenClDevice : FrameMemoryDomain::HostVisible;
    mapping.target_type =
        compatible_ ? FrameWriteTargetType::OpenClImage : FrameWriteTargetType::LinearBuffer;
    mapping.native_object = reinterpret_cast<std::uintptr_t>(image_);
    return mapping;
  }

  void UnmapResource() override {
    events_.push_back(PresentEvent::Unmap);
    mapped_ = false;
  }

  void BindFrameSubmission(const FrameCompletionSubmission& submission) override {
    events_.push_back(PresentEvent::Bind);
    last_bound_ = submission;
  }

  void SubmitFinalDisplayFrame(const FinalDisplayFrameView& frame) override {
    events_.push_back(PresentEvent::Submit);
    submitted_while_mapped_ = mapped_;
    last_frame_             = frame;
    ++submit_count_;
  }

  void NotifyFrameReady(const FrameCompletionSubmission& submission) override {
    events_.push_back(PresentEvent::Notify);
    last_notified_ = submission;
    ++notify_count_;
  }

  auto                      GetWidth() const -> int override { return width_; }
  auto                      GetHeight() const -> int override { return height_; }

  std::vector<PresentEvent> events_;
  FinalDisplayFrameView     last_frame_{};
  FrameCompletionSubmission last_bound_{};
  FrameCompletionSubmission last_notified_{};
  FrameMemoryDomain         preferred_domain_       = FrameMemoryDomain::HostVisible;
  int                       submit_count_           = 0;
  int                       notify_count_           = 0;
  bool                      submitted_while_mapped_ = false;

 private:
  void ReleaseImage() {
    if (image_ != nullptr) {
      (void)clFinish(OpenClContext::Instance().ProductQueue());
      (void)clReleaseMemObject(image_);
      image_ = nullptr;
    }
  }

  cl_mem image_      = nullptr;
  int    width_      = 0;
  int    height_     = 0;
  bool   mapped_     = false;
  bool   compatible_ = true;
};

// A display without device sharing supplies writable host storage. The GPU renderer
// must read back the completed DRT image and retain the GPU scope tap.
class RecordingOpenClHostSink : public RecordingOpenClPresentSink {
 public:
  void EnsureSize(int width, int height) override {
    RecordingOpenClPresentSink::EnsureSize(width, height);
    pixels.resize(static_cast<std::size_t>(width) * height * 4);
  }
  auto MapResourceForWrite(FrameMemoryDomain preferred_domain) -> FrameWriteMapping override {
    events_.push_back(PresentEvent::Map);
    preferred_domain_ = preferred_domain;
    FrameWriteMapping mapping;
    mapping.data          = pixels.data();
    mapping.row_bytes     = static_cast<std::size_t>(GetWidth()) * sizeof(float) * 4;
    mapping.memory_domain = FrameMemoryDomain::HostVisible;
    mapping.target_type   = FrameWriteTargetType::LinearBuffer;
    return mapping;
  }
  std::vector<float> pixels;
};

class OpenClRendererFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    if (!HasOpenClImageDevice()) {
      GTEST_SKIP() << "No OpenCL image device available.";
    }
    document_ = std::make_shared<PipelineDocument>(
        test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::OpenDrt));
    gpu_dag_test::EnsureTestCameraProfile(*document_);
    source_         = std::make_unique<test::RenderSnapshotSource>(document_);
    renderer_       = std::make_unique<OpenClRenderer>(ExecutorRole::Interactive, MakeUnpacker());
    batch_renderer_ = std::make_unique<OpenClRenderer>(ExecutorRole::Batch, MakeUnpacker());
    image_          = MakeEncodedImage(91);
  }

  auto RenderHost(bool interactive = true) -> std::shared_ptr<ImageBuffer> {
    auto& renderer = interactive ? *renderer_ : *batch_renderer_;
    return renderer.Render(*source_->Freeze(), image_, DecodeRes::FULL, RenderRequest{}, nullptr,
                           {}, true);
  }

  auto RenderTo(IFrameSink& sink, const FrameCompletionSubmission& submission = {})
      -> std::shared_ptr<ImageBuffer> {
    return renderer_->Render(*source_->Freeze(), image_, DecodeRes::FULL, RenderRequest{}, &sink,
                             submission, false);
  }

  auto RenderRole(FrameRole role, std::uint32_t max_edge) -> std::shared_ptr<ImageBuffer> {
    RenderRequest request;
    request.resolution.max_edge = max_edge;
    FrameCompletionSubmission submission;
    submission.metadata.frame_role = role;
    return renderer_->Render(*source_->Freeze(), image_, DecodeRes::FULL, request, nullptr,
                             submission, true);
  }

  auto GeometryId() const -> GraphValueId { return {NodeId{"geometry"}, PortId{"scene_source"}}; }
  auto SensorId() const -> GraphValueId { return {NodeId{"develop"}, PortId{"sensor_linear"}}; }

  auto Exposure() -> ExposureModel* {
    return dynamic_cast<ExposureModel*>(
        document_->PrimaryGrade()->FindAdjustmentByType(type_ids::Exposure()));
  }

  std::shared_ptr<PipelineDocument>           document_;
  std::unique_ptr<test::RenderSnapshotSource> source_;
  std::unique_ptr<OpenClRenderer>             renderer_;
  std::unique_ptr<OpenClRenderer>             batch_renderer_;
  std::shared_ptr<ImageBuffer>                image_;
};

TEST_F(OpenClRendererFixture, HostPresentationReadsBackGpuPixelsAndKeepsGpuScopeImage) {
  OpenClApiCounterScope counter_scope(true);
  ResetOpenClApiCounters();
  RecordingOpenClHostSink   sink;
  FrameCompletionSubmission submission;
  submission.metadata.presentation_request_id = 231;
  submission.metadata.image_identity          = 18;
  submission.metadata.session_epoch           = 4;
  submission.metadata.scope_update_allowed    = true;
  const auto before                           = SnapshotOpenClApiCounters();
  ASSERT_NE(RenderTo(sink, submission), nullptr);
  renderer_->Device().WaitIdle();
  const auto delta = DeltaOpenClApiCounters(before, SnapshotOpenClApiCounters());
  EXPECT_EQ(delta.d2h_bytes, sink.pixels.size() * sizeof(float));
  EXPECT_EQ(sink.notify_count_, 1);
  EXPECT_EQ(sink.last_notified_.metadata.presentation_request_id, 231u);
  EXPECT_EQ(sink.last_frame_.image.backend, GpuBackend::OpenCL);
  EXPECT_EQ(sink.last_frame_.image.resource_type, FrameWriteTargetType::OpenClImage);
  auto expected = RenderHost();
  ASSERT_TRUE(HostRgbaIsFinite(expected));
  const auto& pixels = expected->GetCPUData();
  ASSERT_EQ(pixels.total() * pixels.channels(), sink.pixels.size());
  const auto* reference = pixels.ptr<float>();
  for (std::size_t i = 0; i < sink.pixels.size(); ++i) {
    ASSERT_TRUE(std::isfinite(sink.pixels[i]));
    ASSERT_NEAR(sink.pixels[i], reference[i], 1e-5f) << "channel " << i;
  }
}

TEST_F(OpenClRendererFixture, OpenClRendererPresentsWorkspaceImageWithoutHostDownload) {
  OpenClApiCounterScope counter_scope(true);
  ResetOpenClApiCounters();
  RecordingOpenClPresentSink sink;
  FrameCompletionSubmission  submission;
  submission.metadata.image_identity          = 18;
  submission.metadata.session_epoch           = 4;
  submission.metadata.presentation_request_id = 249;
  submission.metadata.scope_update_allowed    = true;

  const auto before                           = SnapshotOpenClApiCounters();
  ASSERT_NE(RenderTo(sink, submission), nullptr);
  renderer_->Device().WaitIdle();
  const auto delta = DeltaOpenClApiCounters(before, SnapshotOpenClApiCounters());

  const std::vector<PresentEvent> expected = {PresentEvent::Bind,   PresentEvent::Ensure,
                                              PresentEvent::Map,    PresentEvent::Unmap,
                                              PresentEvent::Submit, PresentEvent::Notify};
  EXPECT_EQ(sink.events_, expected);
  EXPECT_EQ(sink.preferred_domain_, FrameMemoryDomain::OpenClDevice);
  EXPECT_EQ(sink.submit_count_, 1);
  EXPECT_EQ(sink.notify_count_, 1);
  EXPECT_FALSE(sink.submitted_while_mapped_);
  EXPECT_EQ(sink.last_bound_.metadata.presentation_request_id, 249U);
  EXPECT_EQ(sink.last_notified_.metadata.presentation_request_id, 249U);
  EXPECT_EQ(delta.d2h_bytes, 0U);

  const auto& frame = sink.last_frame_;
  ASSERT_TRUE(static_cast<bool>(frame));
  EXPECT_EQ(frame.image.backend, GpuBackend::OpenCL);
  EXPECT_EQ(frame.image.resource_type, FrameWriteTargetType::OpenClImage);
  EXPECT_EQ(frame.format, FramePixelFormat::RGBA32F);
  EXPECT_EQ(frame.domain, AnalysisDomain::DisplayEncoded);
  EXPECT_EQ(frame.width, sink.GetWidth());
  EXPECT_EQ(frame.height, sink.GetHeight());
  ASSERT_NE(frame.image.resource, nullptr);
  ASSERT_NE(frame.ready_signal.resource, nullptr);
  EXPECT_EQ(frame.ready_signal.backend, GpuBackend::OpenCL);
  const auto* image =
      static_cast<const scope::opencl_detail::OpenClImageResource*>(frame.image.resource.get());
  const auto* signal = static_cast<const scope::opencl_detail::OpenClEventSignalResource*>(
      frame.ready_signal.resource.get());
  ASSERT_NE(image, nullptr);
  ASSERT_NE(signal, nullptr);
  EXPECT_NE(image->image, nullptr);
  EXPECT_NE(signal->event, nullptr);
  EXPECT_EQ(image->width, frame.width);
  EXPECT_EQ(image->height, frame.height);
}

TEST_F(OpenClRendererFixture, OpenClScopeTapUsesTheFinalDisplayImageAndSubmissionEvent) {
  auto analyzer = CreateOpenClScopeAnalyzer();
  ASSERT_NE(analyzer, nullptr);
  RecordingOpenClPresentSink downstream;
  FinalDisplayFrameTapSink   tap(&downstream, analyzer);
  ScopeRequest               request;
  request.enabled_mask        = static_cast<uint32_t>(ScopeType::Histogram);
  request.histogram_bins      = 64;
  request.analysis_downsample = 1;
  request.target_fps          = 0;
  tap.SetScopeRequest(request);
  tap.SetScopeActive(true);

  FrameCompletionSubmission submission;
  submission.metadata.image_identity          = 7;
  submission.metadata.session_epoch           = 2;
  submission.metadata.presentation_request_id = 88;
  submission.metadata.scope_update_allowed    = true;
  ASSERT_NE(RenderTo(tap, submission), nullptr);

  const auto display = tap.GetCurrentDisplayFrameView();
  const auto scope   = tap.GetCurrentScopeFrameView();
  ASSERT_TRUE(static_cast<bool>(display));
  ASSERT_TRUE(static_cast<bool>(scope));
  EXPECT_EQ(display.image.backend, GpuBackend::OpenCL);
  EXPECT_EQ(scope.image.backend, GpuBackend::OpenCL);
  EXPECT_EQ(display.image.resource_type, FrameWriteTargetType::OpenClImage);
  EXPECT_EQ(scope.image.resource_type, FrameWriteTargetType::OpenClImage);
  EXPECT_NE(display.image.resource.get(), scope.image.resource.get());
  EXPECT_NE(display.ready_signal.resource.get(), scope.ready_signal.resource.get());
  EXPECT_EQ(display.image_identity, 7U);
  EXPECT_EQ(display.session_epoch, 2U);
  EXPECT_EQ(display.display_generation, 88U);
  EXPECT_EQ(downstream.submit_count_, 1);
  EXPECT_EQ(downstream.last_frame_.display_config, display.display_config);
  EXPECT_EQ(downstream.last_frame_.image_identity, 7u);
  ASSERT_NE(scope.ready_signal.resource, nullptr);
  const auto* signal = static_cast<const scope::opencl_detail::OpenClEventSignalResource*>(
      scope.ready_signal.resource.get());
  ASSERT_NE(signal, nullptr);
  EXPECT_NE(signal->event, nullptr);
  EXPECT_GE(signal->slot_index, 0);

  (void)clFinish(OpenClContext::Instance().ProductQueue());
  (void)clFinish(OpenClContext::Instance().ScopeQueue());
  const auto output = analyzer->GetLatestOutput();
  EXPECT_GT(output.generation, 0U);
  EXPECT_TRUE(output.histogram_valid);
  EXPECT_EQ(output.image_identity, 7U);
  EXPECT_EQ(output.session_epoch, 2U);
}

TEST_F(OpenClRendererFixture, OpenClBatchRenderLeavesInteractiveCachesAndReleasesItsResults) {
  ASSERT_NE(RenderHost(true), nullptr);
  const auto interactive_before = renderer_->Resources();
  ASSERT_GT(interactive_before.published_result_count, 0U);
  renderer_->ResetStats();

  ASSERT_NE(RenderHost(false), nullptr);
  const auto batch = batch_renderer_->Resources();
  EXPECT_EQ(batch.published_result_count, 0U);
  EXPECT_EQ(batch.texture_pool_entry_count, 0U);
  EXPECT_EQ(batch.prepared_source_entry_count, 0U);
  EXPECT_TRUE(batch.session_value_ids.empty());
  EXPECT_NE(batch_renderer_->DebugDeviceIdentity(), renderer_->DebugDeviceIdentity());
  EXPECT_EQ(batch_renderer_->Stats().prepared_source_hits, 0U);
  EXPECT_EQ(batch_renderer_->Stats().plan_cache_hits, 0U);

  const auto interactive_after = renderer_->Resources();
  EXPECT_EQ(interactive_after.published_result_count, interactive_before.published_result_count);
  EXPECT_EQ(interactive_after.prepared_source_entry_count,
            interactive_before.prepared_source_entry_count);
  EXPECT_EQ(interactive_after.session_value_ids, interactive_before.session_value_ids);
  EXPECT_EQ(renderer_->Stats().prepared_source_hits, 0U);
  EXPECT_EQ(renderer_->Stats().plan_cache_hits, 0U);
  EXPECT_EQ(renderer_->Stats().pass.sensor_develop_execute, 0U);
}

// Plan §3.3: a batch task is one binding. A batch render that fails inside Execute releases its
// result textures, transients, and parameter slots before it throws, not at the next successful
// batch render, and keeps its device. The test fails each upload of the render in turn (#288).
TEST_F(OpenClRendererFixture, OpenClBatchRenderFailureDuringExecuteReleasesEveryResultResource) {
  ASSERT_TRUE(HostRgbaIsFinite(RenderHost(false)));
  const auto device = batch_renderer_->DebugDeviceIdentity();
  ASSERT_NE(device, 0U);
  auto&         backend         = batch_renderer_->Device().Workspace().Device();
  std::uint32_t failed_renders  = 0;
  bool          render_finished = false;
  // The render finishes once the armed failure lies past the last upload of the render.
  for (std::uint32_t uploads_to_pass = 0; uploads_to_pass < 256 && !render_finished;
       ++uploads_to_pass) {
    SCOPED_TRACE(uploads_to_pass);
    backend.FailUploadAfter(uploads_to_pass);
    try {
      render_finished = HostRgbaIsFinite(RenderHost(false));
      ASSERT_TRUE(render_finished);
    } catch (const std::runtime_error& ex) {
      ++failed_renders;
      EXPECT_NE(std::string(ex.what()).find("injected failure"), std::string::npos) << ex.what();
      const auto resources = batch_renderer_->Resources();
      EXPECT_EQ(resources.published_result_count, 0U);
      EXPECT_TRUE(resources.session_value_ids.empty());
      EXPECT_EQ(resources.texture_pool_used_bytes, 0U);
      EXPECT_EQ(resources.texture_pool_entry_count, 0U);
      EXPECT_EQ(resources.transient_used_bytes, 0U);
      EXPECT_EQ(resources.transient_capacity_bytes, 0U);
      EXPECT_EQ(resources.transient_slab_count, 0U);
      EXPECT_EQ(resources.parameter_slot_count, 0U);
      EXPECT_EQ(resources.parameter_capacity_bytes, 0U);
      EXPECT_EQ(batch_renderer_->Device().Workspace().Images().UnpublishedCount(), 0U);
      EXPECT_FALSE(batch_renderer_->Device().Workspace().IsRendering());
      EXPECT_EQ(batch_renderer_->DebugDeviceIdentity(), device);
    }
  }
  EXPECT_TRUE(render_finished);
  EXPECT_GT(failed_renders, 1U);
}

TEST_F(OpenClRendererFixture, OpenClParallelBatchRendersCompleteAndReleaseWorkspaces) {
  // Regression: parallel thumbnail renders each own a batch renderer device.
  // Shared command-queue submission and shared cl_kernel argument state used to
  // fail with OpenCL error -5 (CL_OUT_OF_RESOURCES) on
  // OpenClBackend::UploadDeviceMemory.
  constexpr int kWorkers = 4;
  struct Worker {
    std::unique_ptr<OpenClRenderer>              renderer;
    std::shared_ptr<const PipelineGraphSnapshot> snapshot;
    std::shared_ptr<ImageBuffer>                 image;
    bool                                         finite          = false;
    std::uintptr_t                               device_identity = 0;
    std::uintptr_t                               queue_identity  = 0;
    std::size_t                                  published       = 1;
    std::size_t                                  pool_bytes      = 1;
    std::size_t                                  pool_entries    = 1;
    std::uint64_t                                source_hits     = 1;
    std::uint64_t                                source_misses   = 1;
    std::string                                  error;
  };

  std::vector<Worker> workers(static_cast<std::size_t>(kWorkers));
  for (int i = 0; i < kWorkers; ++i) {
    auto document = std::make_shared<PipelineDocument>(
        test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::OpenDrt));
    gpu_dag_test::EnsureTestCameraProfile(*document);
    workers[static_cast<std::size_t>(i)].renderer =
        std::make_unique<OpenClRenderer>(ExecutorRole::Batch, MakeUnpackerFor(1024, 768));
    workers[static_cast<std::size_t>(i)].snapshot = test::FreezeInNewLineage(*document);
    workers[static_cast<std::size_t>(i)].image =
        MakeEncodedImage(static_cast<std::uint8_t>(90 + i));
  }

  std::promise<void> start;
  const auto         go = start.get_future().share();
  std::atomic<int>   ready{0};
  std::vector<std::thread> threads;
  threads.reserve(static_cast<std::size_t>(kWorkers));
  for (int i = 0; i < kWorkers; ++i) {
    threads.emplace_back([&, i] {
      auto& worker = workers[static_cast<std::size_t>(i)];
      ready.fetch_add(1, std::memory_order_relaxed);
      go.wait();
      try {
        const auto output = worker.renderer->Render(*worker.snapshot, worker.image, DecodeRes::FULL,
                                                    RenderRequest{}, nullptr, {}, true);
        worker.finite          = HostRgbaIsFinite(output);
        worker.device_identity = worker.renderer->DebugDeviceIdentity();
        worker.queue_identity  = worker.renderer->DebugQueueIdentity();
        const auto batch       = worker.renderer->Resources();
        worker.published       = batch.published_result_count;
        worker.pool_bytes      = batch.texture_pool_used_bytes;
        worker.pool_entries    = batch.texture_pool_entry_count;
        worker.source_hits     = worker.renderer->Stats().prepared_source_hits;
        worker.source_misses   = worker.renderer->Stats().prepared_source_misses;
      } catch (const std::exception& ex) {
        worker.error = ex.what();
      } catch (...) {
        worker.error = "unknown parallel batch render failure";
      }
    });
  }

  while (ready.load(std::memory_order_relaxed) < kWorkers) {
    std::this_thread::yield();
  }
  start.set_value();
  for (auto& thread : threads) {
    thread.join();
  }

  const auto product_queue =
      reinterpret_cast<std::uintptr_t>(OpenClContext::Instance().ProductQueue());
  for (int i = 0; i < kWorkers; ++i) {
    SCOPED_TRACE(i);
    const auto& worker = workers[static_cast<std::size_t>(i)];
    EXPECT_TRUE(worker.error.empty()) << worker.error;
    EXPECT_TRUE(worker.finite);
    EXPECT_NE(worker.device_identity, 0U);
    EXPECT_NE(worker.queue_identity, 0U);
    EXPECT_NE(worker.queue_identity, product_queue);
    EXPECT_EQ(worker.published, 0U);
    EXPECT_EQ(worker.pool_bytes, 0U);
    EXPECT_EQ(worker.pool_entries, 0U);
    EXPECT_EQ(worker.source_hits, 0U);
    EXPECT_EQ(worker.source_misses, 0U);
    for (int j = i + 1; j < kWorkers; ++j) {
      EXPECT_NE(worker.device_identity, workers[static_cast<std::size_t>(j)].device_identity);
      EXPECT_NE(worker.queue_identity, workers[static_cast<std::size_t>(j)].queue_identity);
    }
  }
}

TEST_F(OpenClRendererFixture, OpenClPipelineReturnReleasesSessionResourcesAfterGpuCompletion) {
  ASSERT_NE(RenderHost(true), nullptr);
  ASSERT_GT(renderer_->Resources().published_result_count, 0U);
  renderer_->ReleaseBinding();
  const auto resources = renderer_->Resources();
  EXPECT_FALSE(renderer_->Binding().has_value());
  EXPECT_EQ(resources.published_result_count, 0U);
  EXPECT_EQ(resources.texture_pool_entry_count, 0U);
  EXPECT_EQ(resources.prepared_source_entry_count, 0U);
  EXPECT_TRUE(resources.session_value_ids.empty());
  EXPECT_FALSE(renderer_->Device().Workspace().IsRendering());
}

TEST_F(OpenClRendererFixture, OpenClBackendFailureDoesNotEnterCpuOrLegacyOpenClExecution) {
  ASSERT_NE(RenderHost(true), nullptr);
  const auto published_before = renderer_->Resources().published_result_count;
  auto       params           = document_->Drt()->Params().Params();
  params.peak_luminance       = 200.0f;
  document_->Drt()->Params().ReplaceParams(params);
  renderer_->Device().Workspace().Device().FailNextUpload();

  EXPECT_THROW(RenderHost(true), std::runtime_error);
  EXPECT_EQ(renderer_->Resources().published_result_count, published_before);
  EXPECT_EQ(renderer_->Device().Workspace().Images().UnpublishedCount(), 0U);
  EXPECT_FALSE(renderer_->Device().Workspace().IsRendering());
}

TEST_F(OpenClRendererFixture, OpenClRealRawEditorUsesTheThreeNodeDag) {
  EXPECT_EQ(document_->Graph().Nodes().size(), 3U);
  EXPECT_EQ(document_->Graph().Edges().size(), 2U);
  ASSERT_NE(document_->Develop(), nullptr);
  ASSERT_NE(document_->PrimaryGrade(), nullptr);
  ASSERT_NE(document_->Drt(), nullptr);
  auto develop            = document_->Develop()->Params().Params();
  develop.demosaic_method = "legacy";
  document_->Develop()->Params().ReplaceParams(develop);

  ASSERT_NE(RenderHost(true), nullptr);
  EXPECT_EQ(renderer_->Stats().pass.drt_execute, 1U);
  EXPECT_EQ(document_->Graph().Nodes().size(), 3U);
  EXPECT_EQ(document_->Graph().Edges().size(), 2U);
}

TEST_F(OpenClRendererFixture, OpenClPresentRejectsAnIncompatibleSinkWithoutHostSubmission) {
  RecordingOpenClPresentSink sink(false);
  EXPECT_THROW(RenderTo(sink), std::runtime_error);
  EXPECT_EQ(sink.submit_count_, 0);
  EXPECT_EQ(sink.notify_count_, 0);
  EXPECT_EQ(renderer_->Resources().published_result_count, 0U);
  EXPECT_EQ(renderer_->Device().Workspace().Images().UnpublishedCount(), 0U);
  EXPECT_FALSE(renderer_->Device().Workspace().IsRendering());
}

TEST_F(OpenClRendererFixture, QualityBaseBypassesEveryResultCacheAfterSensorDevelop) {
  auto* shadows = dynamic_cast<ShadowsModel*>(
      document_->PrimaryGrade()->FindAdjustmentByType(type_ids::Shadows()));
  ASSERT_NE(shadows, nullptr);
  shadows->SetValue(40.0f);
  ASSERT_TRUE(HostRgbaIsFinite(RenderRole(FrameRole::InteractivePrimary, 16)));
  auto&      images           = renderer_->Device().Workspace().Images();
  const auto geometry_handle  = images.Find(GeometryId())->Handle();
  const auto geometry_rev     = images.PublishedRevision(GeometryId());
  const auto publishes_before = images.PersistentPublishCount();
  const auto values_before    = renderer_->Device().Workspace().Values().Size();
  renderer_->ResetStats();
  ASSERT_TRUE(HostRgbaIsFinite(RenderRole(FrameRole::QualityBase, 32)));
  const auto stats = renderer_->Stats();
  EXPECT_EQ(stats.pass.sensor_develop_execute, 0U);
  EXPECT_EQ(stats.pass.sensor_develop_skip, 1U);
  EXPECT_EQ(stats.pass.geometry_skip, 0U);
  EXPECT_GE(stats.pass.geometry_execute, 1U);
  EXPECT_EQ(stats.pass.camera_color_skip, 0U);
  EXPECT_EQ(stats.pass.primary_grade_skip, 0U);
  EXPECT_EQ(stats.pass.drt_skip, 0U);
  EXPECT_GT(stats.pass.result_policy_bypass, 0U);
  EXPECT_EQ(stats.pass.persistent_result_lookups, 1U);
  EXPECT_EQ(images.PersistentPublishCount(), publishes_before);
  EXPECT_EQ(images.UnpublishedCount(), 0U);
  EXPECT_EQ(images.Find(GeometryId())->Handle(), geometry_handle);
  EXPECT_EQ(images.PublishedRevision(GeometryId()), geometry_rev);
  EXPECT_EQ(images.PublishedRepresentation(GeometryId()).extent.width, 16U);
  EXPECT_EQ(renderer_->Device().Workspace().Values().Size(), values_before);
}

TEST_F(OpenClRendererFixture, InteractiveAfterQualityReusesKeyStagesAndReexecutesUnpublishedGrade) {
  ASSERT_TRUE(HostRgbaIsFinite(RenderRole(FrameRole::InteractivePrimary, 16)));
  auto&      images          = renderer_->Device().Workspace().Images();
  const auto geometry_handle = images.Find(GeometryId())->Handle();
  const auto geometry_rev    = images.PublishedRevision(GeometryId());
  const auto geometry_repr   = images.PublishedRepresentation(GeometryId());
  ASSERT_TRUE(HostRgbaIsFinite(RenderRole(FrameRole::QualityBase, 32)));
  EXPECT_EQ(images.Find(GeometryId())->Handle(), geometry_handle);
  EXPECT_EQ(images.PublishedRevision(GeometryId()), geometry_rev);
  EXPECT_EQ(images.PublishedRepresentation(GeometryId()).extent, geometry_repr.extent);
  renderer_->ResetStats();
  ASSERT_TRUE(HostRgbaIsFinite(RenderRole(FrameRole::InteractivePrimary, 16)));
  const auto stats = renderer_->Stats();
  EXPECT_EQ(stats.pass.sensor_develop_execute, 0U);
  EXPECT_EQ(stats.pass.geometry_execute, 0U);
  EXPECT_EQ(stats.pass.camera_color_execute, 0U);
  EXPECT_EQ(stats.pass.primary_grade_execute, 1U);
  EXPECT_EQ(stats.pass.drt_execute, 0U);
  EXPECT_EQ(images.Find(GraphValueId{NodeId{"grade.primary"}, PortId{"image"}}), nullptr);
  EXPECT_EQ(images.PublishedRepresentation(GeometryId()).extent.width, 16U);
}

TEST_F(OpenClRendererFixture, QualityBasePixelsMatchFreshExecutionWithinDeclaredTolerance) {
  auto* shadows = dynamic_cast<ShadowsModel*>(
      document_->PrimaryGrade()->FindAdjustmentByType(type_ids::Shadows()));
  ASSERT_NE(shadows, nullptr);
  shadows->SetValue(35.0f);
  document_->Geometry().SetCropRect({0.05f, 0.05f, 0.9f, 0.9f});
  auto* exposure = Exposure();
  ASSERT_NE(exposure, nullptr);
  exposure->SetValue(0.4f);
  ASSERT_TRUE(HostRgbaIsFinite(RenderRole(FrameRole::InteractivePrimary, 16)));
  const auto quality = RenderRole(FrameRole::QualityBase, 32);
  ASSERT_TRUE(HostRgbaIsFinite(quality));
  RenderRequest fresh_request;
  fresh_request.resolution.max_edge = 32;
  const auto fresh = batch_renderer_->Render(*source_->Freeze(), image_, DecodeRes::FULL,
                                             fresh_request, nullptr, {}, true);
  ASSERT_TRUE(HostRgbaIsFinite(fresh));
  EXPECT_EQ(quality->GetCPUData().cols, fresh->GetCPUData().cols);
  EXPECT_EQ(quality->GetCPUData().rows, fresh->GetCPUData().rows);
  EXPECT_TRUE(CompareHostRgba(quality, fresh, 1.0e-4f));
}

}  // namespace
}  // namespace alcedo
