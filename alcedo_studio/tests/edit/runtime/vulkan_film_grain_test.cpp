//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The film grain on the Vulkan backend (#1036, phase VK14): the DRT/Post Film Grain of ACES 2.0
// and OpenDRT, and the grain in the negative of the film print (a print, a colour reversal film on
// the light table, Negative Scan). The display output of the DRT pass against the reference backend
// of the same GPU (decision B9: CUDA on an NVIDIA GPU of a build with CUDA, else OpenCL on Windows
// and Metal on macOS); the statistical checks that the OpenCL and CUDA tests run
// (film_grain_post_checks.hpp, film_grain_negative_checks.hpp, film_print_grain_checks.hpp; no
// stored pixels); the recording rule and the steady state.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "edit/runtime/vulkan/vulkan_film_grain_pass.hpp"
#include "film_grain_negative_checks.hpp"
#include "film_grain_post_checks.hpp"
#include "film_print_grain_checks.hpp"
#include "vulkan_film_print_test_support.hpp"

namespace alcedo {
namespace {

using namespace vulkan_film_print_test;
using namespace vulkan_reference;

/// A document with method @p method (OpenDRT or ACES 2.0), Film Grain at @p strength, and the film
/// format @p format.
auto PostGrainDocument(DrtMethod method, float strength, FilmFormat format,
                       DrtEotf eotf = DrtEotf::SrgbPiecewise) -> PipelineDocument {
  auto               document = CreateDefaultPipelineDocument();
  DrtParameterUpdate update;
  update.method         = method;
  update.encoding_space = DrtColorSpace::Rec709;
  update.encoding_eotf  = eotf;
  document.Drt()->Params().ApplyUpdate(update);
  document.Drt()->Params().ApplyFilmFormat(format);
  auto* grain =
      dynamic_cast<FilmGrainModel*>(document.Drt()->FindAdjustmentByType(type_ids::FilmGrain()));
  if (grain == nullptr) throw std::runtime_error("The document has no Film Grain");
  grain->SetValue(strength);
  return document;
}

/// The view of `film_print_grain_test::Plan` (a render at reference pixel (700, 500) of a 6000 x
/// 4000 frame) with @p width x @p height render pixels of @p reference_per_render reference pixels
/// each, and the compiled DRT/Post adjustments of @p document.
auto GrainPlan(const PipelineDocument& document, std::uint32_t width, std::uint32_t height,
               float reference_per_render = 1.0f) -> ExecutionPlan {
  auto  plan                   = film_print_grain_test::Plan(document, width);
  auto& geometry               = plan.geometry;
  geometry.render_extent       = {width, height};
  geometry.render_to_reference = Matrix3x3::Translate(700.0f, 500.0f) *
                                 Matrix3x3::Scale(reference_per_render, reference_per_render);
  geometry.reference_to_render = InvertAffine(geometry.render_to_reference);
  geometry.edit_to_render      = geometry.reference_to_render;
  return plan;
}

/// The grain fields of a test change from texel to texel; the reference backends evaluate the same
/// hash, the same Gaussian, and the same sums, with log, exp, and the order of a fused multiply-add
/// as their last-bit differences. Largest 1e-4 and rms 2e-6 of the film print comparisons.
constexpr Tolerance kGrainTolerance = {1.0e-4, 1.0e-4, 0, 2.0e-6};

/// The display values of a post grain render are finite and keep the alpha of the scene. The grain
/// can lift a code near white a little above 1 (a brighter cloud where the tone form is not yet 0),
/// on every backend; the count is printed for the record.
void ExpectPostGrainDisplay(const std::string& label, const std::vector<float>& display,
                            float alpha) {
  std::size_t bad       = 0;
  std::size_t bad_alpha = 0;
  std::size_t above     = 0;
  float       largest   = 0.0f;
  for (std::size_t index = 0; index < display.size(); ++index) {
    const float value = display[index];
    if (index % 4 == 3) {
      bad_alpha += value != alpha ? 1U : 0U;
    } else if (!std::isfinite(value) || value < 0.0f) {
      ++bad;
    } else if (value > 1.0f) {
      ++above;
      largest = (std::max)(largest, value);
    }
  }
  std::printf("%s: %zu display values above 1, largest %.9g\n", label.c_str(), above,
              static_cast<double>(largest));
  EXPECT_EQ(bad, 0U) << label;
  EXPECT_EQ(bad_alpha, 0U) << label;
}

/// Negative Scan of 5207 with Film Grain at 100 % and auto colour off (no prescan read).
auto ScanGrainDocument() -> PipelineDocument {
  auto document =
      film_print_grain_test::Document("kodak_5207", std::string{kFilmNegativeScanId}, 1.0f);
  DrtParameterUpdate update;
  update.film_scan_auto = std::string{"off"};
  document.Drt()->Params().ApplyUpdate(update);
  return document;
}

class VulkanFilmGrainTest : public VulkanFilmPrintTest {
 protected:
  void SetUp() override {
    VulkanFilmPrintTest::SetUp();
    if (IsSkipped()) {
      return;
    }
    device_ = std::make_unique<VulkanRenderDevice>();
  }

  void TearDown() override {
    device_.reset();
    VulkanFilmPrintTest::TearDown();
  }

  /// The post grain pass from one image to another.
  auto PostRenderer() -> film_grain_post_test::Render {
    return [this](const FilmGrainPlan& plan, const ResolvedRenderGeometry& geometry,
                  const std::vector<film_grain_post_test::Rgba>& source,
                  FilmGrainDisplayEncoding                       encoding) {
      const auto width  = geometry.render_extent.width;
      const auto height = geometry.render_extent.height;
      device_->BeginRender();
      auto& workspace = device_->Workspace();
      auto  src       = workspace.Textures().Acquire({width, height, TextureFormat::Rgba32f});
      auto  dst       = workspace.Textures().Acquire({width, height, TextureFormat::Rgba32f});
      workspace.Device().UploadTexture2D(src.Texture(), std::as_bytes(std::span(source)),
                                         device_->CommandContext());
      RecordVulkanFilmGrainPost(*device_, plan, geometry, encoding, ImageView(src.Texture()),
                                ImageView(dst.Texture()), width, height);
      std::vector<film_grain_post_test::Rgba> output(source.size());
      workspace.Device().DownloadTexture2D(dst.Texture(), std::as_writable_bytes(std::span(output)),
                                           device_->CommandContext());
      device_->EndRender();
      device_->WaitIdle();
      return output;
    };
  }

  /// The grain step of the negative alone, in place on a buffer of dye amounts.
  auto NegativeRenderer() -> film_grain_negative_test::Render {
    return [this](const FilmGrainPlan& plan, const ResolvedRenderGeometry& geometry,
                  std::span<const double>                               dye_max,
                  const std::vector<film_grain_negative_test::Amounts>& record) {
      auto& backend = device_->Workspace().Device();
      auto buffer = backend.CreateBuffer(record.size() * sizeof(film_grain_negative_test::Amounts));
      device_->BeginRender();
      backend.UploadBufferRange(buffer, 0, std::as_bytes(std::span(record)),
                                device_->CommandContext());
      RecordVulkanFilmGrainNegative(*device_, plan, geometry, dye_max, buffer.DeviceAddress(),
                                    geometry.render_extent.width, geometry.render_extent.height);
      std::vector<film_grain_negative_test::Amounts> output(record.size());
      backend.DownloadBufferRange(buffer, 0, std::as_writable_bytes(std::span(output)),
                                  device_->CommandContext());
      device_->EndRender();
      device_->WaitIdle();
      return output;
    };
  }

  /// The film print with the Film Grain of the document, through the DRT pass.
  auto FilmPrintRenderer() -> film_print_grain_test::Render {
    return [this](const ExecutionPlan& plan, const PipelineDocument& document, float grey) {
      using film_print_grain_test::Rgba;
      const auto              width  = plan.geometry.render_extent.width;
      const auto              height = plan.geometry.render_extent.height;
      const std::vector<Rgba> scene(static_cast<std::size_t>(width) * height,
                                    Rgba{grey, grey, grey, 1.0f});
      device_->ResetPassStats();
      device_->BeginRender();
      auto& workspace = device_->Workspace();
      workspace.PrepareResultValidity(plan, document, input_);
      workspace.EnsureSceneWorkImages({width, height});
      auto& lease =
          workspace.AcquireImageForWrite(kSceneId, {width, height, TextureFormat::Rgba32f});
      workspace.Device().UploadTexture2D(lease.Texture(), std::as_bytes(std::span(scene)),
                                         device_->CommandContext());
      const auto result =
          ExecuteVulkanDrt(*device_, plan, document, FrameSceneBinding::CachedImage(kSceneId));
      film_print_grain_test::Frame frame;
      frame.post_count = result.post_neighborhood_count;
      frame.pixels.resize(scene.size());
      auto* display = workspace.Images().Find(result.output);
      EXPECT_NE(display, nullptr);
      workspace.Device().DownloadTexture2D(display->Texture(),
                                           std::as_writable_bytes(std::span(frame.pixels)),
                                           device_->CommandContext());
      device_->CancelRender();
      frame.grain_negative_passes = device_->PassStats().film_grain_negative;
      return frame;
    };
  }

  static auto ImageView(const VulkanBackend::Texture2D& texture) -> VulkanSceneView {
    return VulkanSceneView{&texture, 0, texture.Width(), texture.Height()};
  }

  std::unique_ptr<VulkanRenderDevice> device_;
  PreparedRawInput                    input_;
};

class VulkanFilmGrainComparisonTest : public VulkanFilmPrintComparisonTest {
 protected:
  /// Renders @p linear with @p plan on both backends with fresh devices and expects the outputs
  /// equal; the count of grain passes of the negative on both is @p negative.
  void ExpectEqualGrainRenders(const std::string& label, const PipelineDocument& document,
                               const ExecutionPlan& plan, const std::vector<float>& linear,
                               std::uint64_t negative) {
    WithReference([&]<class Reference>(const char* name) {
      VulkanRenderDevice vulkan_device;
      Reference          reference_device;
      const auto         vulkan    = RenderFilm(vulkan_device, plan, document, linear);
      const auto         reference = RenderFilm(reference_device, plan, document, linear);
      EXPECT_EQ(vulkan_device.PassStats().film_grain_negative, negative) << label;
      EXPECT_EQ(reference_device.PassStats().film_grain_negative, negative) << label;
      const bool film_print = document.Drt()->Params().Method() == DrtMethod::FilmPrint;
      if (film_print) {
        ExpectDisplayRange(label, vulkan, 0.75f, !plan.film_scan_linear_output);
      } else {
        ExpectPostGrainDisplay(label + " (" + name + ")", reference, 0.75f);
        ExpectPostGrainDisplay(label + " (Vulkan)", vulkan, 0.75f);
      }
      const auto tolerance = film_print ? ToleranceFor(name, plan) : kGrainTolerance;
      ExpectEqualToReference(label, reference, vulkan, plan.geometry.render_extent.width, tolerance,
                             name);
    });
  }
};

// ---- Comparisons with the reference backend -----------------------------------------------------

TEST_F(VulkanFilmGrainComparisonTest, PostFilmGrainEqualsTheReferenceBackend) {
  // The display transform, then the Film Grain write to the display image. 200 x 136 render pixels
  // end inside the last tile on both axes; the zoomed view reads half a reference pixel per render
  // pixel, the fit view two (rule 'grain_aggregate': k = 2).
  constexpr std::uint32_t kWidth  = 200;
  constexpr std::uint32_t kHeight = 136;
  const auto              linear  = PatchField(kWidth, kHeight, 90, 60, 12);
  struct Case {
    const char* label;
    DrtMethod   method;
    FilmFormat  format;
    DrtEotf     eotf;
    float       reference_per_render;
  };
  for (const auto& c : {Case{"OpenDRT 35mm sRGB", DrtMethod::OpenDrt, FilmFormat::Film35mm,
                             DrtEotf::SrgbPiecewise, 1.0f},
                        Case{"OpenDRT 16mm gamma 2.2", DrtMethod::OpenDrt, FilmFormat::Film16mm,
                             DrtEotf::Gamma22, 1.0f},
                        Case{"ACES 2.0 70mm BT.1886", DrtMethod::Aces20, FilmFormat::Film70mm,
                             DrtEotf::Bt1886, 1.0f},
                        Case{"OpenDRT 35mm zoomed", DrtMethod::OpenDrt, FilmFormat::Film35mm,
                             DrtEotf::SrgbPiecewise, 0.5f},
                        Case{"OpenDRT 16mm fit view", DrtMethod::OpenDrt, FilmFormat::Film16mm,
                             DrtEotf::SrgbPiecewise, 2.0f}}) {
    SCOPED_TRACE(c.label);
    const auto document = PostGrainDocument(c.method, 1.0f, c.format, c.eotf);
    ExpectEqualGrainRenders(c.label, document,
                            GrainPlan(document, kWidth, kHeight, c.reference_per_render), linear,
                            0U);
  }
}

TEST_F(VulkanFilmGrainComparisonTest, GrainOfTheNegativeEqualsTheReferenceBackend) {
  // FP6 with the grain: a print (with Halation and Enlarger flare: an image plane), a colour
  // reversal film on the light table, the negative grade, and Negative Scan with auto colour.
  constexpr std::uint32_t kWidth  = 200;
  constexpr std::uint32_t kHeight = 136;
  const auto              linear  = PatchField(kWidth, kHeight, 90, 60, 12);
  const auto              grade   = NegativeGradeStock();
  struct Case {
    std::string label;
    std::string negative;
    std::string material;
    FilmFormat  format;
    std::string auto_colour;
  };
  const std::vector<Case> cases = {
      {"5207 on 2383, 35mm", "kodak_5207", "kodak_2383", FilmFormat::Film35mm, ""},
      {"Portra 400 on 2383, 16mm", "kodak_portra_400", "kodak_2383", FilmFormat::Film16mm, ""},
      {"Velvia 50, light table", "fuji_velvia_50", "kodak_2383", FilmFormat::Film35mm, ""},
      {"negative grade", grade, "cine_look", FilmFormat::Film35mm, ""},
      {"Negative Scan of 5207, auto off", "kodak_5207", std::string{kFilmNegativeScanId},
       FilmFormat::Film35mm, "off"},
      {"Negative Scan of 5219, auto neutral, 16mm", "kodak_5219", std::string{kFilmNegativeScanId},
       FilmFormat::Film16mm, "neutral"},
  };
  for (const auto& c : cases) {
    SCOPED_TRACE(c.label);
    auto document = film_print_grain_test::Document(c.negative, c.material, 1.0f, c.format);
    if (!c.auto_colour.empty()) {
      DrtParameterUpdate update;
      update.film_scan_auto = c.auto_colour;
      document.Drt()->Params().ApplyUpdate(update);
    }
    auto plan                    = GrainPlan(document, kWidth, kHeight);
    // Negative Scan shows through ALDRT, which the reference backend does not implement (ALDRT
    // plan, phase AL3): the comparison reads the linear AP1 of the scan, after the grain.
    plan.film_scan_linear_output = c.material == kFilmNegativeScanId;
    ExpectEqualGrainRenders(c.label, document, plan, linear, 1U);
  }
}

// ---- The DRT/Post Film Grain: the checks of the OpenCL and CUDA tests ---------------------------

TEST_F(VulkanFilmGrainTest, PostPixelSigmaAtGreyMatchesTheEvaluatorForEachFormatAndSize) {
  const auto expected = film_grain_post_test::LoadLabValues();
  if (expected == nullptr) GTEST_SKIP() << "No lab grain__expected.bin. This is not a pass.";
  film_grain_post_test::ExpectPixelSigmaAtGreyMatchesTheEvaluator(PostRenderer(), *expected);
}

TEST_F(VulkanFilmGrainTest, PostHalfScaleRenderHasTheGrainOfTheFullRenderBoxDownscaled) {
  film_grain_post_test::ExpectHalfScaleRenderHasTheGrainOfTheFullRenderBoxDownscaled(
      PostRenderer());
}

TEST_F(VulkanFilmGrainTest, PostViewportRegionEqualsTheSameRegionOfTheFullRender) {
  film_grain_post_test::ExpectViewportRegionEqualsTheSameRegionOfTheFullRender(PostRenderer());
}

TEST_F(VulkanFilmGrainTest, PostChannelCorrelationAtGreyIsTheScanCorrelationOf660) {
  film_grain_post_test::ExpectChannelCorrelationAtGreyIsTheScanCorrelationOf660(PostRenderer());
}

TEST_F(VulkanFilmGrainTest, PostSt2084OutputGetsTheSameChangeOfLinearLightAsSrgbOutput) {
  film_grain_post_test::ExpectSt2084OutputGetsTheSameChangeOfLinearLightAsSrgbOutput(
      PostRenderer());
}

TEST_F(VulkanFilmGrainTest, PostKernelEqualsTheHostFormOfItsStepsAtTheTileEdges) {
  film_grain_post_test::ExpectKernelEqualsTheHostFormOfItsStepsAtTheTileEdges(PostRenderer());
}

TEST_F(VulkanFilmGrainTest, PostLargestBlurRadiusFitsTheSharedMemoryAndEqualsTheHostForm) {
  film_grain_post_test::ExpectLargestBlurRadiusEqualsTheHostForm(PostRenderer());
}

TEST_F(VulkanFilmGrainTest, PostSceneWorkBuffersGiveTheResultOfImages) {
  using namespace film_grain_post_test;
  constexpr std::uint32_t kWidth   = 70;
  constexpr std::uint32_t kHeight  = 45;
  const auto              geometry = TileGeometry(6000, 1.0f, 40.0f, 20.0f, kWidth, kHeight);
  const auto              plan     = film_grain_post_test::Plan(geometry, FilmFormat::Film35mm);
  const auto              input    = PostGrey(plan, geometry);
  const auto              images   = PostRenderer()(plan, geometry, input, kSrgb);

  device_->BeginRender();
  auto& workspace = device_->Workspace();
  workspace.EnsureSceneWorkImages({kWidth, kHeight});
  auto& backend = workspace.Device();
  auto& source  = workspace.SceneWork().Member(SceneWorkMember::Member0);
  auto& output  = workspace.SceneWork().Member(SceneWorkMember::Member1);
  backend.UploadBufferRange(source.Storage(), 0, std::as_bytes(std::span(input)),
                            device_->CommandContext());
  RecordVulkanFilmGrainPost(
      *device_, plan, geometry, kSrgb,
      VulkanBindScene(*device_, FrameSceneBinding::WorkImage(SceneWorkMember::Member0)),
      VulkanBindScene(*device_, FrameSceneBinding::WorkImage(SceneWorkMember::Member1)), kWidth,
      kHeight);
  std::vector<Rgba> buffers(input.size());
  backend.DownloadBufferRange(output.Storage(), 0, std::as_writable_bytes(std::span(buffers)),
                              device_->CommandContext());
  device_->CancelRender();
  EXPECT_EQ(LargestDifference(buffers, images), 0.0f);
}

TEST_F(VulkanFilmGrainTest, PostDisabledPlanAndTheSameStorageAreRejectedBeforeAnyKernel) {
  using namespace film_grain_post_test;
  const auto geometry = TileGeometry(6000, 1.0f, 0.0f, 0.0f, 64, 64);
  device_->BeginRender();
  auto&      workspace = device_->Workspace();
  auto       src       = workspace.Textures().Acquire({64, 64, TextureFormat::Rgba32f});
  auto       dst       = workspace.Textures().Acquire({64, 64, TextureFormat::Rgba32f});
  const auto before    = vulkan::ReadVulkanApiCounters();
  EXPECT_THROW(RecordVulkanFilmGrainPost(
                   *device_, film_grain_post_test::Plan(geometry, FilmFormat::Film35mm, 0.0f),
                   geometry, kSrgb, ImageView(src.Texture()), ImageView(dst.Texture()), 64, 64),
               std::invalid_argument);
  EXPECT_THROW(RecordVulkanFilmGrainPost(
                   *device_, film_grain_post_test::Plan(geometry, FilmFormat::Film35mm), geometry,
                   kSrgb, ImageView(src.Texture()), ImageView(src.Texture()), 64, 64),
               std::invalid_argument);
  EXPECT_THROW(
      RecordVulkanFilmGrainPost(
          *device_, film_grain_negative_test::Plan("kodak_5207", geometry, FilmFormat::Film35mm),
          geometry, kSrgb, ImageView(src.Texture()), ImageView(dst.Texture()), 64, 64),
      std::invalid_argument);
  EXPECT_EQ(vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters()).dispatches, 0U);
  device_->CancelRender();
}

// ---- The grain in the negative alone ------------------------------------------------------------

TEST_F(VulkanFilmGrainTest, NegativeDyeAmountSigmaMatchesTheDatasheetForEachPrintStock) {
  film_grain_negative_test::ExpectDyeAmountSigmaMatchesTheDatasheet(NegativeRenderer());
}

TEST_F(VulkanFilmGrainTest, NegativePixelSigmaFollowsThePlanForEachFormat) {
  film_grain_negative_test::ExpectPixelSigmaFollowsThePlanForEachFormat(NegativeRenderer());
}

TEST_F(VulkanFilmGrainTest, NegativeViewportRegionEqualsTheSameRegionOfTheFullRender) {
  film_grain_negative_test::ExpectViewportRegionEqualsTheSameRegionOfTheFullRender(
      NegativeRenderer());
}

TEST_F(VulkanFilmGrainTest, NegativeKernelEqualsTheHostFormOfItsStepsAtTheTileEdges) {
  film_grain_negative_test::ExpectKernelEqualsTheHostFormOfItsStepsAtTheTileEdges(
      NegativeRenderer());
}

TEST_F(VulkanFilmGrainTest, NegativeDisabledPlanAndPostPlanAreRejectedBeforeAnyKernel) {
  const auto geometry = film_grain_post_test::TileGeometry(6000, 1.0f, 0.0f, 0.0f, 64, 64);
  auto&      backend  = device_->Workspace().Device();
  auto       buffer   = backend.CreateBuffer(64U * 64U * 3U * sizeof(float));
  device_->BeginRender();
  const auto before = vulkan::ReadVulkanApiCounters();
  EXPECT_THROW(
      RecordVulkanFilmGrainNegative(
          *device_,
          film_grain_negative_test::Plan("kodak_5207", geometry, FilmFormat::Film35mm, 0.0f),
          geometry, {}, buffer.DeviceAddress(), 64, 64),
      std::invalid_argument);
  EXPECT_THROW(RecordVulkanFilmGrainNegative(
                   *device_, film_grain_post_test::Plan(geometry, FilmFormat::Film35mm), geometry,
                   {}, buffer.DeviceAddress(), 64, 64),
               std::invalid_argument);
  EXPECT_THROW(
      RecordVulkanFilmGrainNegative(
          *device_, film_grain_negative_test::Plan("kodak_5207", geometry, FilmFormat::Film35mm),
          geometry, {}, 0, 64, 64),
      std::invalid_argument);
  EXPECT_EQ(vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters()).dispatches, 0U);
  device_->CancelRender();
}

// ---- The grain of the negative through the film print ------------------------------------------

TEST_F(VulkanFilmGrainTest, NegativeScanChannelCorrelationIsTheScanCorrelationOf660) {
  film_print_grain_test::ExpectNegativeScanChannelCorrelationIsTheScanCorrelationOf660(
      FilmPrintRenderer());
}

TEST_F(VulkanFilmGrainTest, StrengthZeroEqualsTheFilmPrintWithNoGrainKernel) {
  film_print_grain_test::ExpectStrengthZeroEqualsTheFilmPrintWithNoGrainKernel(FilmPrintRenderer());
}

TEST_F(VulkanFilmGrainTest, FilmPrintSkipsThePostFilmGrainAndKeepsItsStoredValue) {
  film_print_grain_test::ExpectFilmPrintSkipsThePostFilmGrainAndKeepsItsStoredValue(
      FilmPrintRenderer());
}

TEST_F(VulkanFilmGrainTest, GrainMovesTheMeanOfAGreyRampOnlyInThePrintShadows) {
  film_print_grain_test::ExpectGrainMovesTheMeanOfAGreyRampOnlyInThePrintShadows(
      FilmPrintRenderer());
}

// ---- Vulkan rules -------------------------------------------------------------------------------

TEST_F(VulkanFilmGrainTest, DeviceHasTheSharedMemoryOfTheGrainKernels) {
  const auto limit =
      vulkan::VulkanContext::Instance().Capabilities().limits.maxComputeSharedMemorySize;
  std::printf("maxComputeSharedMemorySize %u bytes, the grain kernels take %zu\n", limit,
              kVulkanFilmGrainSharedBytes);
  EXPECT_GE(limit, kVulkanFilmGrainSharedBytes);
}

TEST_F(VulkanFilmGrainTest, GrainRecordsIntoTheOpenRecordingAndAStableRenderCreatesNothing) {
  // The post grain of OpenDRT and ACES 2.0 and the grain of the negative of a print: no submission
  // and no wait in the DRT pass; the same frame again creates no pipeline and no buffer, and the
  // texture pool does not grow. A full frame and a region of interest (the view of the other grain
  // tests). The images that a render takes from the pool are not counted: this harness writes and
  // publishes the scene each render, and a region builds temporary canvases of sizes that the pool
  // frees when no lease holds them (`TexturePool`); the grain itself takes no image.
  constexpr std::uint32_t kWidth  = 160;
  constexpr std::uint32_t kHeight = 96;
  const auto              field   = PatchField(kWidth, kHeight, 60, 40, 10);
  for (const bool region : {false, true}) {
    for (const auto& document :
         {PostGrainDocument(DrtMethod::OpenDrt, 1.0f, FilmFormat::Film35mm),
          PostGrainDocument(DrtMethod::Aces20, 1.0f, FilmFormat::Film70mm),
          film_print_grain_test::Document("kodak_5207", "kodak_2383", 1.0f), ScanGrainDocument()}) {
      auto plan = GrainPlan(document, kWidth, kHeight);
      if (!region) {
        SetView(plan, {kWidth, kHeight}, {kWidth, kHeight});
      }
      VulkanRenderDevice device;
      (void)RenderFilm(device, plan, document, field);
      const auto       first     = RenderFilm(device, plan, document, field);
      const auto       pool_peak = device.Workspace().Textures().PeakUsedBytes();

      PreparedRawInput input;
      device.ResetPassStats();
      device.BeginRender();
      auto& workspace = device.Workspace();
      workspace.PrepareResultValidity(plan, document, input);
      workspace.EnsureSceneWorkImages({kWidth, kHeight});
      auto& scene =
          workspace.AcquireImageForWrite(kSceneId, {kWidth, kHeight, TextureFormat::Rgba32f});
      auto& backend = workspace.Device();
      backend.UploadTexture2D(scene.Texture(), std::as_bytes(std::span(field)),
                              device.CommandContext());
      const auto submits = backend.SubmitCount();
      const auto waits   = backend.WaitCount();
      const auto before  = vulkan::ReadVulkanApiCounters();
      const auto result =
          ExecuteVulkanDrt(device, plan, document, FrameSceneBinding::CachedImage(kSceneId));
      const auto delta = vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters());
      std::printf(
          "%s, method %d, grain negative %llu, post %u: images %llu, buffers %llu, "
          "dispatches %llu\n",
          region ? "region" : "full frame", static_cast<int>(document.Drt()->Params().Method()),
          static_cast<unsigned long long>(device.PassStats().film_grain_negative),
          result.post_neighborhood_count, static_cast<unsigned long long>(delta.image_creations),
          static_cast<unsigned long long>(delta.buffer_creations),
          static_cast<unsigned long long>(delta.dispatches));
      EXPECT_EQ(result.post_neighborhood_count + device.PassStats().film_grain_negative, 1U);
      EXPECT_TRUE(device.CommandContext().IsRecording());
      EXPECT_EQ(backend.SubmitCount(), submits);
      EXPECT_EQ(backend.WaitCount(), waits);
      EXPECT_EQ(delta.submits, 0U);
      EXPECT_EQ(delta.waits, 0U);
      EXPECT_EQ(delta.pipeline_creations, 0U);
      EXPECT_EQ(delta.buffer_creations, 0U);
      const auto second = DownloadImage(device, result.output);
      device.EndRender();
      device.WaitIdle();
      device.PublishResults();
      EXPECT_EQ(device.Workspace().Textures().PeakUsedBytes(), pool_peak);
      EXPECT_EQ(second, first);
    }
  }
}

}  // namespace
}  // namespace alcedo
