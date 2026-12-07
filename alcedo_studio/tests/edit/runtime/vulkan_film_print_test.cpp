//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The film print on the Vulkan backend (#1036, phases VK13 and VK14): the display output of a
// print, of a colour reversal film on the light table, and of print material Negative Scan against
// the film print of a reference backend on the same GPU (decision B9): CUDA on an NVIDIA GPU of a
// build with CUDA (the user's request for phase VK13), else OpenCL on Windows and Metal on macOS.
// The cases: the point stages alone, the image plane (spread, Halation, inhibitor at full and half
// size, Enlarger flare and loupe flare, the negative grade), Negative Scan with and without auto
// colour, and a region of interest that samples the published canvases and the prescan; the
// canonical results, the steady state, the recording rule, and the errors before a command. The
// grain of the negative is in vulkan_film_grain_test.cpp.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "color/color_encoding_math.h"
#include "edit/graph/aldrt_params.hpp"
#include "edit/runtime/drt/aldrt_runtime.hpp"
#include "edit/runtime/drt/drt_output_resolver.hpp"
#include "vulkan_film_print_test_support.hpp"

namespace alcedo {
namespace {

using namespace vulkan_film_print_test;
using namespace vulkan_reference;

// ---- Comparisons with the reference backend -----------------------------------------------------

TEST_F(VulkanFilmPrintComparisonTest, PointStagesEqualTheReferenceBackend) {
  // One row has no image plane (rule 'no_image_plane_steps_on_ramps'): only the point stages run.
  const auto    linear = PointInputs();
  const auto    width  = static_cast<std::uint32_t>(linear.size() / 4);
  ExecutionPlan plan;
  SetView(plan, {width, 1}, {width, 1});
  const auto grade = NegativeGradeStock();
  ASSERT_FALSE(grade.empty());
  struct Case {
    std::string negative;
    std::string material;
    DrtEotf     eotf;
  };
  // kodak_gold_200 has no inhibition; the others have it. The reversal films have the light table
  // form: Astia 100F has no spread and no inhibition, and E100 has no inhibition.
  std::vector<Case> cases = {{"kodak_5207", "kodak_2383", DrtEotf::SrgbPiecewise},
                             {"kodak_5207", "kodak_2383", DrtEotf::Gamma22},
                             {"kodak_portra_400", "kodak_2383", DrtEotf::Bt1886},
                             {"kodak_gold_200", "kodak_2383", DrtEotf::SrgbPiecewise},
                             {"fuji_eterna_500", "kodak_2383", DrtEotf::SrgbPiecewise},
                             {grade, "cine_look", DrtEotf::SrgbPiecewise},
                             {"fuji_velvia_50", "kodak_2383", DrtEotf::SrgbPiecewise},
                             {"fuji_astia_100f", "kodak_2383", DrtEotf::Gamma22},
                             {"kodak_ektachrome_e100", "kodak_2383", DrtEotf::SrgbPiecewise}};
  for (const auto& c : cases) {
    const auto label = "point " + c.negative + " " + c.material + " eotf " +
                       std::to_string(static_cast<int>(c.eotf));
    SCOPED_TRACE(label);
    ExpectEqualRenders(label, FilmDocument(c.negative, c.material, c.eotf), plan, linear);
  }
}

TEST_F(VulkanFilmPrintComparisonTest, ImagePlaneEqualsTheReferenceBackend) {
  constexpr std::uint32_t kWidth  = 320;
  constexpr std::uint32_t kHeight = 200;
  const auto              linear  = PatchField(kWidth, kHeight, 150, 80, 12);
  ExecutionPlan           plan;
  SetView(plan, {kWidth, kHeight}, {kWidth, kHeight});
  const auto grade = NegativeGradeStock();
  struct Case {
    std::string label;
    std::string negative;
    std::string material;
    float       spread   = -1.0f;  ///< Below 0: the stored value
    float       halation = -1.0f;
    float       flare    = -1.0f;
  };
  const std::vector<Case> cases = {
      {"5207 with Halation and Enlarger flare", "kodak_5207", "kodak_2383"},
      {"5207 with the fused spread of slider 3", "kodak_5207", "kodak_2383", 3.0f},
      {"Portra 400: inhibition with an image part", "kodak_portra_400", "kodak_2383", -1, 8, 0.1f},
      {"Gold 200: no spread, no inhibition", "kodak_gold_200", "kodak_2383"},
      {"Eterna 500: no image part", "fuji_eterna_500", "kodak_2383", -1, 0, 0},
      {"negative grade and cinema look", grade, "cine_look"},
      {"Velvia 50: light table with the loupe flare", "fuji_velvia_50", "kodak_2383"},
      {"Astia 100F: light table, no spread", "fuji_astia_100f", "kodak_2383", -1, 3, 0.05f},
  };
  for (const auto& c : cases) {
    SCOPED_TRACE(c.label);
    auto               document = FilmDocument(c.negative, c.material);
    DrtParameterUpdate update;
    if (c.spread >= 0.0f) update.film_light_spread = c.spread;
    if (c.halation >= 0.0f) update.film_halation = c.halation;
    if (c.flare >= 0.0f) update.film_enlarger_flare = c.flare;
    document.Drt()->Params().ApplyUpdate(update);
    ExpectEqualRenders(c.label, document, plan, linear);
  }
}

TEST_F(VulkanFilmPrintComparisonTest, HalfSizeInhibitorAndReducedFlareEqualTheReferenceBackend) {
  // A long edge of 4200 gives the half-size inhibitor; an odd height has a last cell of three rows.
  constexpr std::uint32_t kWidth        = 4200;
  const auto              grade         = NegativeGradeStock();
  bool                    reduced_flare = false;
  for (const std::uint32_t height : {256U, 301U}) {
    ExecutionPlan plan;
    SetView(plan, {kWidth, height}, {kWidth, height});
    const auto linear = PatchField(kWidth, height, 2000, 100, 40);
    for (const auto& [negative, material] : std::vector<std::pair<std::string, std::string>>{
             {"kodak_portra_400", "kodak_2383"}, {grade, "cine_look"}}) {
      auto               document = FilmDocument(negative, material);
      DrtParameterUpdate update;
      update.film_enlarger_flare = 0.1f;
      document.Drt()->Params().ApplyUpdate(update);
      const auto image = ImagePlaneOf(plan, document);
      EXPECT_TRUE(image.inhibitor_half_size);
      reduced_flare = reduced_flare || image.flare_extent.width != image.canvas_extent.width;
      const auto label =
          negative + " " + material + " " + std::to_string(kWidth) + "x" + std::to_string(height);
      SCOPED_TRACE(label);
      ExpectEqualRenders(label, document, plan, linear);
    }
  }
  std::printf("flare canvas reduced a second time: %s\n", reduced_flare ? "yes" : "no");
}

TEST_F(VulkanFilmPrintComparisonTest, RegionAfterAFullFrameEqualsTheReferenceBackend) {
  // A full frame publishes the Halation and flare canvases; the zoomed region samples them.
  constexpr std::uint32_t kWidth  = 512;
  constexpr std::uint32_t kHeight = 384;
  for (const auto* negative : {"kodak_5207", "fuji_velvia_50"}) {
    SCOPED_TRACE(negative);
    WithReference([&]<class Reference>(const char* name) {
      const auto         document = FilmDocument(negative);
      const auto         field    = PatchField(kWidth, kHeight, 300, 200, 16);
      VulkanRenderDevice vulkan_device;
      Reference          reference_device;
      ExecutionPlan      full;
      SetView(full, {kWidth, kHeight}, {kWidth, kHeight});
      (void)RenderFilm(vulkan_device, full, document, field);
      (void)RenderFilm(reference_device, full, document, field);

      // The right half of the frame at twice its pixel size.
      ExecutionPlan region;
      SetView(region, {kWidth, kHeight}, {kWidth, kHeight * 2},
              Matrix3x3::Translate(static_cast<float>(kWidth / 2), 0.0f) *
                  Matrix3x3::Scale(0.5f, 0.5f));
      std::vector<float> zoomed(static_cast<std::size_t>(kWidth) * kHeight * 2 * 4);
      for (std::uint32_t y = 0; y < kHeight * 2; ++y) {
        for (std::uint32_t x = 0; x < kWidth; ++x) {
          const auto from = (static_cast<std::size_t>(y / 2) * kWidth + kWidth / 2 + x / 2) * 4;
          const auto to   = (static_cast<std::size_t>(y) * kWidth + x) * 4;
          std::copy_n(field.begin() + static_cast<std::ptrdiff_t>(from), 4,
                      zoomed.begin() + static_cast<std::ptrdiff_t>(to));
        }
      }
      const auto vulkan    = RenderFilm(vulkan_device, region, document, zoomed);
      const auto samples   = vulkan_device.PassStats().film_canvas_sample;
      const auto reference = RenderFilm(reference_device, region, document, zoomed);
      EXPECT_EQ(samples, reference_device.PassStats().film_canvas_sample);
      EXPECT_EQ(samples, 2U);
      ExpectEqualToReference(std::string("region ") + negative, reference, vulkan, kWidth,
                             ToleranceFor(name, region), name);
    });
  }
}

// ---- Vulkan rules -------------------------------------------------------------------------------

TEST_F(VulkanFilmPrintTest, OutputIsFiniteAndKeepsTheAlphaOfTheScene) {
  const auto    linear = PointInputs();
  const auto    width  = static_cast<std::uint32_t>(linear.size() / 4);
  ExecutionPlan plan;
  SetView(plan, {width, 1}, {width, 1});
  for (const auto* negative :
       {"kodak_5207", "kodak_portra_400", "kodak_gold_200", "fuji_velvia_50", "fuji_velvia_100",
        "fuji_provia_100f", "fuji_astia_100f", "kodak_ektachrome_e100"}) {
    VulkanRenderDevice device;
    ExpectDisplayRange(negative, RenderFilm(device, plan, FilmDocument(negative), linear), 0.75f);
  }
}

TEST_F(VulkanFilmPrintTest, CanonicalResultsFollowTheFilm) {
  constexpr std::uint32_t kSize = 128;
  const auto              field = PatchField(kSize, kSize, 40, 40, 8);
  ExecutionPlan           plan;
  SetView(plan, {kSize, kSize}, {kSize, kSize});
  const auto& node = plan.drt.node_id;
  {
    // A print publishes the Halation and the Enlarger flare canvases.
    VulkanRenderDevice device;
    (void)RenderFilm(device, plan, FilmDocument("kodak_5207"), field);
    EXPECT_EQ(device.PassStats().film_canvas_rebuild, 2U);
    auto& images = device.Workspace().Images();
    EXPECT_NE(images.PublishedLastWriter(FilmHalationResultId(node)), 0U);
    EXPECT_NE(images.PublishedLastWriter(FilmFlareResultId(node)), 0U);
    EXPECT_EQ(images.PublishedLastWriter(FilmLoupeFlareResultId(node)), 0U);
  }
  {
    // A reversal film publishes the loupe flare and not the print flare.
    VulkanRenderDevice device;
    (void)RenderFilm(device, plan, FilmDocument("fuji_velvia_50"), field);
    auto& images = device.Workspace().Images();
    EXPECT_NE(images.PublishedLastWriter(FilmHalationResultId(node)), 0U);
    EXPECT_NE(images.PublishedLastWriter(FilmLoupeFlareResultId(node)), 0U);
    EXPECT_EQ(images.PublishedLastWriter(FilmFlareResultId(node)), 0U);
  }
  {
    // A region of interest with no published result builds temporary canvases and publishes none.
    VulkanRenderDevice device;
    ExecutionPlan      region;
    SetView(
        region, {kSize, kSize}, {kSize, kSize * 2},
        Matrix3x3::Translate(static_cast<float>(kSize / 2), 0.0f) * Matrix3x3::Scale(0.5f, 0.5f));
    (void)RenderFilm(device, region, FilmDocument("kodak_5207"),
                     PatchField(kSize, kSize * 2, 40, 40, 8));
    EXPECT_EQ(device.PassStats().film_canvas_rebuild, 2U);
    EXPECT_EQ(device.PassStats().film_canvas_sample, 0U);
    auto& images = device.Workspace().Images();
    EXPECT_EQ(images.PublishedLastWriter(FilmHalationResultId(node)), 0U);
    EXPECT_EQ(images.PublishedLastWriter(FilmFlareResultId(node)), 0U);
  }
}

TEST_F(VulkanFilmPrintTest, FusedSpreadMatchesSeparatePassesAndSceneWorkMatchesImages) {
  constexpr std::uint32_t kWidth   = 1024;
  constexpr std::uint32_t kHeight  = 768;
  auto                    document = FilmDocument();
  DrtParameterUpdate      update;
  update.film_light_spread = 3.0f;
  document.Drt()->Params().ApplyUpdate(update);
  const auto    field = PatchField(kWidth, kHeight, 400, 400, 8);
  ExecutionPlan plan;
  SetView(plan, {kWidth, kHeight}, {kWidth, kHeight});
  ASSERT_TRUE(ImagePlaneOf(plan, document).spread_narrow_fused);

  VulkanRenderDevice device;
  PreparedRawInput   input;
  /// One RecordVulkanFilmPrint from a cached image or a scene-work member.
  const auto         record = [&](bool separate, bool work) {
    device.BeginRender();
    auto& workspace = device.Workspace();
    workspace.PrepareResultValidity(plan, document, input);
    auto&              backend = workspace.Device();
    std::vector<float> pixels(field.size());
    if (work) {
      workspace.EnsureSceneWorkImages({kWidth, kHeight});
      auto& source = workspace.SceneWork().Member(SceneWorkMember::Member0);
      auto& output = workspace.SceneWork().Member(SceneWorkMember::Member1);
      backend.UploadBufferRange(source.Storage(), 0, std::as_bytes(std::span(field)),
                                        device.CommandContext());
      RecordVulkanFilmPrint(device, plan, *document.Drt(), std::nullopt,
                                    FrameSceneBinding::WorkImage(SceneWorkMember::Member0),
                                    FrameSceneBinding::WorkImage(SceneWorkMember::Member1), kWidth, kHeight,
                                    0.0f, nullptr, separate);
      backend.DownloadBufferRange(output.Storage(), 0, std::as_writable_bytes(std::span(pixels)),
                                          device.CommandContext());
    } else {
      auto& scene =
          workspace.AcquireImageForWrite(kSceneId, {kWidth, kHeight, TextureFormat::Rgba32f});
      backend.UploadTexture2D(scene.Texture(), std::as_bytes(std::span(field)),
                                      device.CommandContext());
      auto&                    display = workspace.AcquireImageForWrite(plan.display_output,
                                                                                {kWidth, kHeight, TextureFormat::Rgba32f});
      std::vector<std::string> names;
      RecordVulkanFilmPrint(device, plan, *document.Drt(), std::nullopt,
                                    FrameSceneBinding::CachedImage(kSceneId),
                                    FrameSceneBinding::CachedImage(plan.display_output), kWidth, kHeight,
                                    0.0f, &names, separate);
      const bool fused = std::any_of(names.begin(), names.end(), [](const std::string& name) {
        return name.find("narrow Gaussian") != std::string::npos;
      });
      EXPECT_EQ(fused, !separate);
      backend.DownloadTexture2D(display.Texture(), std::as_writable_bytes(std::span(pixels)),
                                        device.CommandContext());
    }
    device.CancelRender();
    return pixels;
  };
  const auto fused    = record(false, false);
  const auto separate = record(true, false);
  const auto work     = record(false, true);
  // The OpenCL test allows 0.01 of an 8-bit code between the two forms of the spread.
  ExpectEqualToReference("separate spread passes", fused, separate, kWidth, Uniform(0.01 / 255.0),
                         "fused spread");
  ExpectEqualToReference("scene-work buffers", fused, work, kWidth, Uniform(0.0), "images");
}

TEST_F(VulkanFilmPrintTest, StableRenderUploadsNoTableAndCreatesNothing) {
  constexpr std::uint32_t kWidth   = 256;
  constexpr std::uint32_t kHeight  = 192;
  const auto              field    = PatchField(kWidth, kHeight, 100, 90, 10);
  const auto              document = FilmDocument("kodak_portra_400");
  ExecutionPlan           plan;
  SetView(plan, {kWidth, kHeight}, {kWidth, kHeight});
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  const auto         first   = RenderFilm(device, plan, document, field);
  const auto         tables  = backend.LutUploadBytes();
  EXPECT_GT(tables, 0U);

  // The same frame again: no table upload, and no new pipeline, buffer, or image.
  const auto before = vulkan::ReadVulkanApiCounters();
  const auto second = RenderFilm(device, plan, document, field);
  const auto delta  = vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters());
  EXPECT_EQ(backend.LutUploadBytes(), tables);
  EXPECT_EQ(delta.pipeline_creations, 0U);
  EXPECT_EQ(delta.module_loads, 0U);
  EXPECT_EQ(delta.buffer_creations, 0U);
  EXPECT_EQ(delta.image_creations, 0U);
  EXPECT_EQ(second, first);

  // A new display curve renders with the tables that the backend holds.
  const auto curve = FilmDocument("kodak_portra_400", "kodak_2383", DrtEotf::Gamma22);
  const auto gamma = RenderFilm(device, plan, curve, field);
  EXPECT_EQ(backend.LutUploadBytes(), tables);
  EXPECT_NE(gamma, first);
}

TEST_F(VulkanFilmPrintTest, FilmPrintRecordsIntoTheOpenRecordingWithoutASubmission) {
  constexpr std::uint32_t kWidth   = 256;
  constexpr std::uint32_t kHeight  = 192;
  const auto              field    = PatchField(kWidth, kHeight, 100, 90, 10);
  const auto              document = FilmDocument("kodak_portra_400");
  ExecutionPlan           plan;
  SetView(plan, {kWidth, kHeight}, {kWidth, kHeight});
  VulkanRenderDevice device;
  (void)RenderFilm(device, plan, document, field, false);  // pipelines and tables

  PreparedRawInput input;
  device.BeginRender();
  auto& workspace = device.Workspace();
  workspace.PrepareResultValidity(plan, document, input);
  auto& scene = workspace.AcquireImageForWrite(kSceneId, {kWidth, kHeight, TextureFormat::Rgba32f});
  auto& backend = workspace.Device();
  backend.UploadTexture2D(scene.Texture(), std::as_bytes(std::span(field)),
                          device.CommandContext());
  const auto submits = backend.SubmitCount();
  const auto waits   = backend.WaitCount();
  const auto before  = vulkan::ReadVulkanApiCounters();
  const auto result =
      ExecuteVulkanDrt(device, plan, document, FrameSceneBinding::CachedImage(kSceneId));
  const auto delta = vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters());
  EXPECT_TRUE(device.CommandContext().IsRecording());
  EXPECT_EQ(backend.SubmitCount(), submits);
  EXPECT_EQ(backend.WaitCount(), waits);
  EXPECT_EQ(delta.submits, 0U);
  EXPECT_EQ(delta.waits, 0U);
  EXPECT_EQ(delta.pipeline_creations, 0U);
  EXPECT_GT(delta.dispatches, 5U);
  EXPECT_EQ(result.output, plan.display_output);
  device.EndRender();
  device.WaitIdle();
  device.PublishResults();
}

TEST_F(VulkanFilmPrintTest, HdrOutputAndARenderThatHasNotBegunFailBeforeACommand) {
  constexpr std::uint32_t kSize = 64;
  ExecutionPlan           view;
  SetView(view, {kSize, kSize}, {kSize, kSize});
  VulkanRenderDevice device;
  PreparedRawInput   empty;

  {
    // A print has no HDR form; Negative Scan shows its linear AP1 through ALDRT, which has one.
    auto               document = FilmDocument();
    DrtParameterUpdate update;
    update.encoding_space = DrtColorSpace::Rec2020;
    update.encoding_eotf  = DrtEotf::St2084;
    document.Drt()->Params().ApplyUpdate(update);
    const auto field = PatchField(kSize, kSize, 20, 20, 8);
    device.BeginRender();
    auto& workspace = device.Workspace();
    workspace.PrepareResultValidity(view, document, empty);
    auto& scene = workspace.AcquireImageForWrite(kSceneId, {kSize, kSize, TextureFormat::Rgba32f});
    workspace.Device().UploadTexture2D(scene.Texture(), std::as_bytes(std::span(field)),
                                       device.CommandContext());
    const auto before = vulkan::ReadVulkanApiCounters();
    try {
      (void)ExecuteVulkanDrt(device, view, document, FrameSceneBinding::CachedImage(kSceneId));
      ADD_FAILURE() << "HDR output: no error";
    } catch (const std::runtime_error& error) {
      std::printf("HDR output: %s\n", error.what());
      EXPECT_NE(std::string(error.what()).find("film print"), std::string::npos) << error.what();
    }
    EXPECT_EQ(vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters()).dispatches,
              0U);
    device.CancelRender();
  }

  // The direct call refuses a render that has not begun, and a grain strength outside [0, 2].
  const auto document = FilmDocument();
  EXPECT_THROW(RecordVulkanFilmPrint(device, view, *document.Drt(), std::nullopt,
                                     FrameSceneBinding::CachedImage(kSceneId),
                                     FrameSceneBinding::CachedImage(view.display_output), kSize,
                                     kSize, 0.0f),
               std::runtime_error);
  device.BeginRender();
  const auto before = vulkan::ReadVulkanApiCounters();
  EXPECT_THROW(RecordVulkanFilmPrint(device, view, *document.Drt(), std::nullopt,
                                     FrameSceneBinding::CachedImage(kSceneId),
                                     FrameSceneBinding::CachedImage(view.display_output), kSize,
                                     kSize, 3.0f),
               std::invalid_argument);
  EXPECT_EQ(vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters()).dispatches, 0U);
  device.CancelRender();
}

// ---- Negative Scan (phase VK14) -----------------------------------------------------------------
//
// Negative Scan shows its linear AP1 through ALDRT with the ALDRT values and the encoding of the
// document (aldrt_display_transform_plan.md, phase AL3). ALDRT has a Vulkan implementation only, so
// a comparison with the reference backend reads the linear AP1 of the scan stages (the test output
// `film_scan_linear_output`), and the display on Vulkan is compared with the host ALDRT
// (aldrt::RenderPixel) of that linear AP1.

/// The largest difference of the display-linear value from aldrt::RenderPixel, relative to the
/// peak: the limit of the ALDRT kernel of phase AL1.
constexpr double kScanAldrtTolerance = 2.0e-4;

/// Display-linear light of one channel encoded with @p eotf: 1.0 = reference white.
auto             DisplayLinear(ColorUtils::EOTF eotf, float code) -> double {
  const double light = CeDecode(static_cast<int>(eotf), code);
  if (eotf == ColorUtils::EOTF::ST2084) {
    return light * CE_PQ_PEAK_NITS / aldrt::kHdrReferenceWhiteNits;
  }
  return light;
}

/// The linear AP1 (the test output before the display transform) and the display of one Negative
/// Scan render on Vulkan.
struct ScanRenders {
  std::vector<float> linear;
  std::vector<float> display;
};

/// Renders Negative Scan of @p document on @p device twice: the linear AP1, then the display.
auto RenderScan(VulkanRenderDevice& device, const PipelineDocument& document, ExecutionPlan plan,
                const std::vector<float>& field) -> ScanRenders {
  ScanRenders renders;
  plan.film_scan_linear_output = true;
  renders.linear               = RenderFilm(device, plan, document, field);
  plan.film_scan_linear_output = false;
  renders.display              = RenderFilm(device, plan, document, field);
  return renders;
}

/// The largest difference of the display of @p renders from the host ALDRT of its linear AP1, with
/// the ALDRT values and the encoding of @p document, relative to the peak. Each display value is
/// finite, and the alpha is that of the linear AP1.
auto ScanDisplayDifferenceFromHostAldrt(const std::string& label, const PipelineDocument& document,
                                        const ScanRenders& renders) -> double {
  const auto resolved = DrtOutputResolver::ResolveNode(*document.Drt(), std::nullopt, label);
  EXPECT_EQ(resolved.method_, ColorUtils::ODTMethod::ALDRT) << label;
  EXPECT_EQ(renders.linear.size(), renders.display.size()) << label;
  const auto& runtime = resolved.aldrt_params_;
  double      largest = 0.0;
  for (std::size_t i = 0; i + 3 < renders.display.size() && i + 3 < renders.linear.size(); i += 4) {
    const auto expected = aldrt::RenderPixel(runtime, {static_cast<double>(renders.linear[i]),
                                                       static_cast<double>(renders.linear[i + 1]),
                                                       static_cast<double>(renders.linear[i + 2])});
    for (std::size_t c = 0; c < 3; ++c) {
      const float code = renders.display[i + c];
      if (!std::isfinite(code)) {
        ADD_FAILURE() << label << ": a non-finite display value at texel " << i / 4;
        return INFINITY;
      }
      largest = (std::max)(
          largest, std::abs(DisplayLinear(resolved.eotf_, code) - expected[c]) / runtime.headroom);
    }
    EXPECT_EQ(renders.display[i + 3], renders.linear[i + 3]) << label;
  }
  return largest;
}

/// Expects the display of Negative Scan on Vulkan to be the host ALDRT of its linear AP1.
void ExpectScanDisplayIsAldrtOfItsLinearAp1(const std::string&        label,
                                            const PipelineDocument&   document,
                                            const ExecutionPlan&      plan,
                                            const std::vector<float>& field) {
  VulkanRenderDevice device;
  const auto         renders    = RenderScan(device, document, plan, field);
  const double       difference = ScanDisplayDifferenceFromHostAldrt(label, document, renders);
  std::printf("%s: display against the host ALDRT of the scan, largest %.3g of the peak\n",
              label.c_str(), difference);
  EXPECT_LE(difference, kScanAldrtTolerance) << label;
}

TEST_F(VulkanFilmPrintComparisonTest, NegativeScanPointStagesEqualTheReferenceBackend) {
  // One row has no image plane: FP1 without the entry compression, FP4, FP5, the scanner table,
  // and the scan form, compared as linear AP1; then ALDRT of the document on Vulkan. Auto colour
  // is off: a row has too few pixels for the prescan rule.
  const auto    linear = PointInputs();
  const auto    width  = static_cast<std::uint32_t>(linear.size() / 4);
  ExecutionPlan plan;
  SetView(plan, {width, 1}, {width, 1});
  ExecutionPlan linear_plan           = plan;
  linear_plan.film_scan_linear_output = true;
  struct Case {
    std::string        label;
    std::string        negative;
    DrtEotf            eotf;
    DrtParameterUpdate update;
  };
  std::vector<Case> cases;
  cases.push_back({"5207 sRGB", "kodak_5207", DrtEotf::SrgbPiecewise, {}});
  cases.push_back({"Portra 400 BT.1886", "kodak_portra_400", DrtEotf::Bt1886, {}});
  {
    DrtParameterUpdate update;
    update.film_scan_contrast       = 1.3f;
    update.film_scan_exposure_stops = 0.7f;
    update.film_scan_cyan           = 0.05f;
    update.film_scan_yellow         = -0.04f;
    update.film_scan_black          = 0.4f;
    cases.push_back({"5219 with the rendering settings", "kodak_5219", DrtEotf::Gamma22, update});
  }
  {
    DrtParameterUpdate update;
    update.film_scanner_red_nm   = 640.0f;
    update.film_scanner_width_nm = 30.0f;
    update.film_scanner_light    = std::string{kFilmScannerLightIds[1]};
    cases.push_back(
        {"Gold 200 with a scanner setting", "kodak_gold_200", DrtEotf::SrgbPiecewise, update});
  }
  for (const auto& c : cases) {
    SCOPED_TRACE(c.label);
    auto document = ScanDocument(c.negative, "off", c.eotf);
    document.Drt()->Params().ApplyUpdate(c.update);
    ExpectEqualRenders("scan point linear AP1, " + c.label, document, linear_plan, linear);
    ExpectScanDisplayIsAldrtOfItsLinearAp1("scan point " + c.label, document, plan, linear);
  }
}

TEST_F(VulkanFilmPrintComparisonTest, NegativeScanImagePlaneAndAutoColourEqualTheReferenceBackend) {
  // The image plane before FP6 is that of a print; FP6 reads the scanner table. Auto colour builds
  // the prescan, and the host computes the shift from it on each backend. The comparison reads the
  // linear AP1; the display on Vulkan is the host ALDRT of it.
  constexpr std::uint32_t kWidth  = 320;
  constexpr std::uint32_t kHeight = 200;
  const auto              linear  = PatchField(kWidth, kHeight, 150, 80, 12);
  ExecutionPlan           plan;
  SetView(plan, {kWidth, kHeight}, {kWidth, kHeight});
  ExecutionPlan linear_plan           = plan;
  linear_plan.film_scan_linear_output = true;
  struct Case {
    const char* negative;
    const char* auto_colour;
    DrtEotf     eotf;
  };
  for (const auto& c : {Case{"kodak_5207", "off", DrtEotf::SrgbPiecewise},
                        Case{"kodak_5207", "neutral", DrtEotf::SrgbPiecewise},
                        Case{"kodak_portra_400", "warm", DrtEotf::Gamma22},
                        Case{"kodak_5219", "cool", DrtEotf::SrgbPiecewise}}) {
    const auto label    = std::string("scan ") + c.negative + " auto " + c.auto_colour;
    const auto document = ScanDocument(c.negative, c.auto_colour, c.eotf);
    SCOPED_TRACE(label);
    ExpectEqualRenders(label + ", linear AP1", document, linear_plan, linear);
    ExpectScanDisplayIsAldrtOfItsLinearAp1(label, document, plan, linear);
  }
  {
    // Rec. 2020 ST 2084: ALDRT gives Negative Scan an HDR form.
    auto               document = ScanDocument("kodak_5207", "neutral");
    DrtParameterUpdate update;
    update.encoding_space = DrtColorSpace::Rec2020;
    update.encoding_eotf  = DrtEotf::St2084;
    update.peak_luminance = 1000.0f;
    document.Drt()->Params().ApplyUpdate(update);
    ExpectScanDisplayIsAldrtOfItsLinearAp1("scan HDR", document, plan, linear);
  }
}

TEST_F(VulkanFilmPrintComparisonTest, NegativeScanRegionAfterAFullFrameEqualsTheReferenceBackend) {
  // A full frame publishes the Halation canvas and the prescan; the zoomed region samples both, so
  // it has the shift of the full frame. The comparison reads the linear AP1 of the scan.
  constexpr std::uint32_t kWidth   = 512;
  constexpr std::uint32_t kHeight  = 384;
  const auto              document = ScanDocument("kodak_5207", "neutral");
  const auto              field    = PatchField(kWidth, kHeight, 300, 200, 16);
  WithReference([&]<class Reference>(const char* name) {
    VulkanRenderDevice vulkan_device;
    Reference          reference_device;
    ExecutionPlan      full;
    SetView(full, {kWidth, kHeight}, {kWidth, kHeight});
    full.film_scan_linear_output = true;
    (void)RenderFilm(vulkan_device, full, document, field);
    (void)RenderFilm(reference_device, full, document, field);
    const auto shift = vulkan_device.PassStats().film_scan_auto_shift;
    std::printf("auto shift of the full frame: Vulkan %.9g %.9g %.9g, %s %.9g %.9g %.9g\n",
                shift[0], shift[1], shift[2], name,
                reference_device.PassStats().film_scan_auto_shift[0],
                reference_device.PassStats().film_scan_auto_shift[1],
                reference_device.PassStats().film_scan_auto_shift[2]);
    for (std::size_t k = 0; k < 3; ++k) {
      EXPECT_NEAR(shift[k], reference_device.PassStats().film_scan_auto_shift[k], 1e-5) << k;
    }

    ExecutionPlan region;
    SetZoomedRightHalf(region, kWidth, kHeight);
    region.film_scan_linear_output = true;
    const auto zoomed              = ZoomRightHalf(field, kWidth, kHeight);
    const auto vulkan    = RenderFilm(vulkan_device, region, document, zoomed);
    const auto reference = RenderFilm(reference_device, region, document, zoomed);
    EXPECT_EQ(vulkan_device.PassStats().film_canvas_sample, 2U);
    EXPECT_EQ(vulkan_device.PassStats().film_canvas_rebuild, 0U);
    EXPECT_EQ(vulkan_device.PassStats().film_scan_auto_shift, shift);
    ExpectEqualToReference("scan region", reference, vulkan, kWidth, ToleranceFor(name, region),
                           name);
  });
}

TEST_F(VulkanFilmPrintTest, NegativeScanAutoColourReadsThePrescanOnceAndPublishesIt) {
  constexpr std::uint32_t kWidth  = 256;
  constexpr std::uint32_t kHeight = 192;
  const auto              field   = PatchField(kWidth, kHeight, 60, 50, 24);
  ExecutionPlan           plan;
  SetView(plan, {kWidth, kHeight}, {kWidth, kHeight});
  const auto&        node = plan.drt.node_id;
  VulkanRenderDevice device;
  auto&              backend      = device.Workspace().Device();

  // Neutral Scan: no enlarger, so only the Halation canvas; no prescan and no submission.
  const auto         neutral_scan = ScanDocument("kodak_5207", "off");
  (void)RenderFilm(device, plan, neutral_scan, field);
  EXPECT_EQ(device.PassStats().film_canvas_rebuild, 1U);
  EXPECT_EQ(device.PassStats().film_scan_prescan_reads, 0U);
  auto& images = device.Workspace().Images();
  EXPECT_NE(images.PublishedLastWriter(FilmHalationResultId(node)), 0U);
  EXPECT_EQ(images.PublishedLastWriter(FilmFlareResultId(node)), 0U);
  EXPECT_EQ(images.PublishedLastWriter(FilmScanPrescanResultId(node)), 0U);

  // Auto colour builds the prescan, reads it once, and publishes it.
  auto       auto_colour = ScanDocument("kodak_5207", "neutral");
  const auto submits     = backend.SubmitCount();
  const auto waits       = backend.WaitCount();
  const auto pixels      = RenderFilm(device, plan, auto_colour, field);
  EXPECT_EQ(device.PassStats().film_scan_prescan_reads, 1U);
  EXPECT_NE(images.PublishedLastWriter(FilmScanPrescanResultId(node)), 0U);
  const auto shift = device.PassStats().film_scan_auto_shift;
  EXPECT_GT(std::abs(shift[0]) + std::abs(shift[1]) + std::abs(shift[2]), 1e-4);
  // The render: the prescan read and the download of the test, each a submission and a wait, and
  // the end of the render.
  std::printf("submissions %llu, waits %llu\n",
              static_cast<unsigned long long>(backend.SubmitCount() - submits),
              static_cast<unsigned long long>(backend.WaitCount() - waits));
  ExpectDisplayRange("auto colour", pixels, 0.75f);

  // A rendering setting reads the kept prescan: the shift changes, no canonical result is built.
  DrtParameterUpdate contrast;
  contrast.film_scan_contrast = 1.25f;
  auto_colour.Drt()->Params().ApplyUpdate(contrast);
  (void)RenderFilm(device, plan, auto_colour, field);
  EXPECT_EQ(device.PassStats().film_canvas_rebuild, 0U);
  EXPECT_EQ(device.PassStats().film_canvas_sample, 2U);
  EXPECT_EQ(device.PassStats().film_scan_prescan_reads, 1U);
  EXPECT_NE(device.PassStats().film_scan_auto_shift, shift);
}

TEST_F(VulkanFilmPrintTest, NegativeScanWithAutoColourOffRecordsWithoutASubmission) {
  constexpr std::uint32_t kWidth   = 256;
  constexpr std::uint32_t kHeight  = 192;
  const auto              field    = PatchField(kWidth, kHeight, 100, 90, 10);
  const auto              document = ScanDocument("kodak_portra_400", "off");
  ExecutionPlan           plan;
  SetView(plan, {kWidth, kHeight}, {kWidth, kHeight});
  VulkanRenderDevice device;
  (void)RenderFilm(device, plan, document, field, false);  // pipelines and tables

  PreparedRawInput input;
  device.BeginRender();
  auto& workspace = device.Workspace();
  workspace.PrepareResultValidity(plan, document, input);
  auto& scene = workspace.AcquireImageForWrite(kSceneId, {kWidth, kHeight, TextureFormat::Rgba32f});
  auto& backend = workspace.Device();
  backend.UploadTexture2D(scene.Texture(), std::as_bytes(std::span(field)),
                          device.CommandContext());
  const auto submits = backend.SubmitCount();
  const auto before  = vulkan::ReadVulkanApiCounters();
  (void)ExecuteVulkanDrt(device, plan, document, FrameSceneBinding::CachedImage(kSceneId));
  const auto delta = vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters());
  EXPECT_TRUE(device.CommandContext().IsRecording());
  EXPECT_EQ(backend.SubmitCount(), submits);
  EXPECT_EQ(delta.submits, 0U);
  EXPECT_EQ(delta.waits, 0U);
  EXPECT_EQ(delta.pipeline_creations, 0U);
  EXPECT_GT(delta.dispatches, 3U);
  device.EndRender();
  device.WaitIdle();
  device.PublishResults();
}

/// The grey of the scan of a grey frame at the balance light, against 0.18, and the display grey
/// against the Mid Grey, relative. Phase AL3 measured a scan grey of 0.1829 (the balance of the
/// scan form) and a display grey 1.4% above Mid Grey 0.10 and 1.5% above 0.14 (the slope of ALDRT
/// at the scan grey); each tolerance is about twice the measured difference.
constexpr double kScanGreyTolerance    = 0.006;
constexpr double kDisplayGreyTolerance = 0.03;

TEST_F(VulkanFilmPrintTest, NegativeScanMidGreyEqualsTheAldrtMidGrey) {
  // A grey frame at the balance light of the stock scans to about 0.18 (the scan form puts the grey
  // of the balance light at 0.18), and ALDRT renders scene 0.18 to its Mid Grey: the display-linear
  // grey of the scan is the Mid Grey of the document, for the default and for another value.
  constexpr std::uint32_t kWidth = 16;
  std::vector<float>      field;
  for (std::uint32_t x = 0; x < kWidth; ++x) {
    field.insert(field.end(), {0.18f, 0.18f, 0.18f, 0.75f});
  }
  ExecutionPlan plan;
  SetView(plan, {kWidth, 1}, {kWidth, 1});
  for (const float mid_grey : {kAldrtFieldSpecs[1].default_value, 0.14f}) {
    auto document = ScanDocument("kodak_5207", "off");
    document.Drt()->Params().ApplyAldrtValue(AldrtField::MidGrey, mid_grey);
    VulkanRenderDevice device;
    const auto         renders = RenderScan(device, document, plan, field);
    const auto         label   = "Mid Grey " + std::to_string(mid_grey);
    EXPECT_LE(ScanDisplayDifferenceFromHostAldrt(label, document, renders), kScanAldrtTolerance);
    double scan_grey    = 0.0;
    double display_grey = 0.0;
    for (std::uint32_t x = 0; x < kWidth; ++x) {
      for (std::size_t c = 0; c < 3; ++c) {
        scan_grey += renders.linear[4 * x + c] / (3.0 * kWidth);
        display_grey +=
            DisplayLinear(ColorUtils::EOTF::SRGB_PIECEWISE, renders.display[4 * x + c]) /
            (3.0 * kWidth);
      }
    }
    std::printf("%s: scan grey %.6f, display grey %.6f\n", label.c_str(), scan_grey, display_grey);
    EXPECT_NEAR(scan_grey, 0.18, kScanGreyTolerance) << label;
    EXPECT_NEAR(display_grey, mid_grey, kDisplayGreyTolerance * mid_grey) << label;
  }
}

TEST_F(VulkanFilmPrintTest, NegativeScanAldrtSliderChangesTheScanRendering) {
  // An ALDRT value changes the display transform after the scan: the display changes and equals the
  // host ALDRT with the new value; the linear AP1 of the scan does not change, and the render
  // samples the kept Halation canvas.
  constexpr std::uint32_t kWidth  = 128;
  constexpr std::uint32_t kHeight = 96;
  const auto              field   = PatchField(kWidth, kHeight, 40, 30, 12);
  ExecutionPlan           plan;
  SetView(plan, {kWidth, kHeight}, {kWidth, kHeight});
  auto               document = ScanDocument("kodak_portra_400", "off");
  VulkanRenderDevice device;
  const auto         before = RenderScan(device, document, plan, field);
  struct Change {
    AldrtField field;
    float      value;
  };
  for (const auto& change : {Change{AldrtField::Purity, 1.8f}, Change{AldrtField::Contrast, 1.5f},
                             Change{AldrtField::MidGrey, 0.14f}}) {
    const auto label =
        std::string{AldrtFieldSpecOf(change.field).key} + " " + std::to_string(change.value);
    SCOPED_TRACE(label);
    auto changed = ScanDocument("kodak_portra_400", "off");
    changed.Drt()->Params().ApplyAldrtValue(change.field, change.value);
    const auto after = RenderScan(device, changed, plan, field);
    EXPECT_EQ(device.PassStats().film_canvas_rebuild, 0U);
    ASSERT_EQ(after.linear.size(), before.linear.size());
    double linear_change  = 0.0;
    double display_change = 0.0;
    for (std::size_t i = 0; i < after.linear.size(); ++i) {
      linear_change  = (std::max)(linear_change,
                                 static_cast<double>(std::abs(after.linear[i] - before.linear[i])));
      display_change = (std::max)(
          display_change, static_cast<double>(std::abs(after.display[i] - before.display[i])));
    }
    std::printf("%s: largest display change %.4g\n", label.c_str(), display_change);
    EXPECT_EQ(linear_change, 0.0);
    EXPECT_GT(display_change, 0.01);
    EXPECT_LE(ScanDisplayDifferenceFromHostAldrt(label, changed, after), kScanAldrtTolerance);
  }
}

}  // namespace
}  // namespace alcedo
