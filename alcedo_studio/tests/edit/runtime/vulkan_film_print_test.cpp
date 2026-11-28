//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The film print on the Vulkan backend (#1036, phase VK13): the display output of a print and of a
// colour reversal film on the light table against the film print of a reference backend on the
// same GPU (decision B9): CUDA on an NVIDIA GPU of a build with CUDA (the user's request for this
// phase), else OpenCL on Windows and Metal on macOS. The cases: the point stages alone, the image
// plane (spread, Halation, inhibitor at full and half size, Enlarger flare and loupe flare, the
// negative grade), and a region of interest that samples the published canvases; the canonical
// results, the steady state, the recording rule, and the phase VK14 errors (Negative Scan, the
// grain of the negative).

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "../graph/test_camera_profile.hpp"
#include "../input/prepared_raw_test_support.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/film_print_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/input/prepared_raw_input.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/runtime/execution_plan.hpp"
#include "edit/runtime/film/film_print_resources.hpp"
#include "edit/runtime/film/film_print_tables.hpp"
#include "edit/runtime/film_print_plan.hpp"
#include "edit/runtime/frame_scene_binding.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/vulkan/vulkan_drt_pass.hpp"
#include "edit/runtime/vulkan/vulkan_film_print_pass.hpp"
#include "vulkan/vulkan_api_counters.hpp"
#include "vulkan/vulkan_context.hpp"
#include "vulkan_reference_backend_support.hpp"
#include "vulkan_workspace_test_support.hpp"

#if defined(ALCEDO_VULKAN_FILM_PRINT_CUDA_REFERENCE)
#include <cuda_runtime_api.h>

#include "edit/runtime/cuda/cuda_drt_pass.hpp"
#include "edit/runtime/cuda/cuda_render_device.hpp"
#endif

namespace alcedo {
namespace {

namespace fs = std::filesystem;
using namespace vulkan_reference;

/// The difference of a display value from CUDA and OpenCL, and from Metal with no image plane:
/// largest 1e-4, rms 2e-6 (measured at most 1.6e-5 on the three devices, VK13 record of the plan).
constexpr Tolerance kFilmTolerance            = {1.0e-4, 1.0e-4, 0, 2.0e-6};
/// The difference from the Metal film print with an image plane: the Metal pass keeps the Halation
/// and flare canvases, the inhibitor, and the blurred amounts of the negative grade in half
/// precision (metal_film_print_pass.mm, a relative step of 2^-11), so largest 1e-3 (a quarter of
/// an 8-bit code) and rms 1e-4. A film with none of these planes (Eterna 500 with no Halation and
/// no flare) differs by 1.3e-6.
constexpr Tolerance kMetalImagePlaneTolerance = {1.0e-3, 1.0e-3, 0, 1.0e-4};

/// The tolerance of a comparison with the reference backend @p name for @p plan.
auto                ToleranceFor(const char* name, const ExecutionPlan& plan) -> Tolerance {
  const auto& reference = plan.geometry.full_reference_extent;
  const bool  image_plane =
      (std::min)(reference.width, reference.height) >= kFilmImagePlaneSmallestEdge;
  return image_plane && std::string(name) == "Metal" ? kMetalImagePlaneTolerance : kFilmTolerance;
}

const GraphValueId kSceneId{NodeId{"grade.primary"}, PortId{"image"}};

auto               FilmDocument(const std::string& negative = "kodak_5207",
                                const std::string& material = "kodak_2383", DrtEotf eotf = DrtEotf::SrgbPiecewise)
    -> PipelineDocument {
  auto               document = CreateDefaultPipelineDocument();
  DrtParameterUpdate update;
  update.method              = DrtMethod::FilmPrint;
  update.encoding_space      = DrtColorSpace::Rec709;
  update.encoding_eotf       = eotf;
  update.film_negative       = negative;
  update.film_print_material = material;
  update.film_scene_light    = "reference";
  document.Drt()->Params().ApplyUpdate(update);
  return document;
}

/// The first negative with rule 'negative_show_grade' on print material cine_look.
auto NegativeGradeStock() -> std::string {
  const auto& bundle = SharedFilmPrintTables().Bundle();
  for (const auto& name : bundle.Negatives()) {
    if (!bundle.IsReversal(name.id) && bundle.Negative(name.id).negative_grade) {
      return name.id;
    }
  }
  return {};
}

/// Render @p render pixels of a @p reference frame (the view of `OpenClFilmPrintFixture`).
void SetView(ExecutionPlan& plan, Extent2D reference, Extent2D render,
             const Matrix3x3& render_to_reference = Matrix3x3::Identity()) {
  auto& geometry                 = plan.geometry;
  geometry.full_reference_extent = reference;
  geometry.edit_extent           = reference;
  geometry.render_extent         = render;
  geometry.reference_to_edit     = Matrix3x3::Identity();
  geometry.render_to_reference   = render_to_reference;
  geometry.reference_to_render   = InvertAffine(render_to_reference);
  geometry.edit_to_render        = geometry.reference_to_render;
}

/// A dim textured field with one bright square, as linear AP1 (RGBA, alpha 0.75).
auto PatchField(std::uint32_t width, std::uint32_t height, std::uint32_t x0, std::uint32_t y0,
                std::uint32_t size) -> std::vector<float> {
  std::vector<float> field(static_cast<std::size_t>(width) * height * 4);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const float ramp    = 0.01f + 0.3f * static_cast<float>(x + y) / static_cast<float>(width);
      const float texture = 1.0f + 0.2f * std::sin(0.7f * static_cast<float>(x)) *
                                       std::cos(0.45f * static_cast<float>(y));
      const bool  in    = x >= x0 && x < x0 + size && y >= y0 && y < y0 + size;
      const auto  index = (static_cast<std::size_t>(y) * width + x) * 4;
      const float hue   = 0.05f * static_cast<float>(y);
      field[index + 0]  = in ? 40.0f : ramp * texture * (1.0f + 0.4f * std::cos(hue));
      field[index + 1]  = in ? 30.0f : ramp * texture * (1.0f + 0.4f * std::cos(hue - 2.1f));
      field[index + 2]  = in ? 20.0f : ramp * texture * (1.0f + 0.4f * std::cos(hue + 2.1f));
      field[index + 3]  = 0.75f;
    }
  }
  return field;
}

/// One row of linear AP1 for the point stages: the edge cases of `FilmPrintOutputIsFinite`, a
/// neutral ramp of -10 to +10 stops, and the hue circle at four levels and three chromas (one
/// beyond AP1).
auto PointInputs() -> std::vector<float> {
  std::vector<float> values;
  auto add = [&](float r, float g, float b) { values.insert(values.end(), {r, g, b, 0.75f}); };
  for (const auto& rgb : std::vector<std::array<float, 3>>{{0.18f, 0.18f, 0.18f},
                                                           {-0.5f, 0.2f, 0.1f},
                                                           {0.2f, -0.5f, 0.1f},
                                                           {0.2f, 0.1f, -0.5f},
                                                           {-1.0f, -1.0f, -1.0f},
                                                           {0.0f, 0.0f, 0.0f},
                                                           {1.0e5f, 1.0e5f, 1.0e5f},
                                                           {1.0e5f, 0.0f, 0.0f},
                                                           {0.0f, 1.0e5f, 0.0f},
                                                           {0.0f, 0.0f, 1.0e5f},
                                                           {1.0e30f, -1.0e30f, 1.0f},
                                                           {1.0e-30f, 1.0e-30f, 1.0e-30f},
                                                           {1.0e-30f, 1.0f, -1.0f},
                                                           {1.0f, 1.0e-30f, 1.0e-30f},
                                                           {4.0f, 0.001f, 4.0f},
                                                           {0.001f, 4.0f, 4.0f}}) {
    add(rgb[0], rgb[1], rgb[2]);
  }
  for (int step = -40; step <= 40; ++step) {
    const float v = 0.18f * std::exp2(static_cast<float>(step) / 4.0f);
    add(v, v, v);
  }
  for (const float level : {0.02f, 0.18f, 0.9f, 6.0f}) {
    for (const float chroma : {0.3f, 0.8f, 1.5f}) {
      for (int hue = 0; hue < 24; ++hue) {
        const float h = 6.2831853f * static_cast<float>(hue) / 24.0f;
        add(level * (1.0f + chroma * std::cos(h)),
            level * (1.0f + chroma * std::cos(h - 2.0943951f)),
            level * (1.0f + chroma * std::cos(h + 2.0943951f)));
      }
    }
  }
  return values;
}

/// The DRT pass of @p device alone on @p linear (a cached RGBA32F image of the render extent of
/// @p plan); the display output. @p publish ends the render and publishes its results; otherwise
/// the render is cancelled.
template <class Device>
auto RenderFilm(Device& device, const ExecutionPlan& plan, const PipelineDocument& document,
                const std::vector<float>& linear, bool publish = true) -> std::vector<float> {
  const auto&      extent = plan.geometry.render_extent;
  PreparedRawInput input;
  device.ResetPassStats();
  device.BeginRender();
  std::vector<float> display;
  try {
    auto& workspace = device.Workspace();
    workspace.PrepareResultValidity(plan, document, input);
    auto& lease = workspace.AcquireImageForWrite(
        kSceneId, {extent.width, extent.height, TextureFormat::Rgba32f});
    workspace.Device().UploadTexture2D(lease.Texture(), std::as_bytes(std::span(linear)),
                                       device.CommandContext());
    const auto   scene = FrameSceneBinding::CachedImage(kSceneId);
    GraphValueId output{};
    if constexpr (std::is_same_v<Device, VulkanRenderDevice>) {
      output = ExecuteVulkanDrt(device, plan, document, scene).output;
#if defined(ALCEDO_VULKAN_FILM_PRINT_CUDA_REFERENCE)
    } else if constexpr (std::is_same_v<Device, CudaRenderDevice>) {
      output = ExecuteCudaDrt(device, plan, document, scene).output;
#endif
    } else {
      output = ExecuteReferenceDrt(device, plan, document, scene);
    }
    display = DownloadImage(device, output);
    if (publish) {
      device.EndRender();
      device.WaitIdle();
      device.PublishResults();
    } else {
      device.CancelRender();
    }
  } catch (...) {
    device.CancelRender();
    throw;
  }
  return display;
}

/// The count of non-finite display values and of values outside [0, 1]; the alpha of each texel.
void ExpectDisplayRange(const std::string& label, const std::vector<float>& display, float alpha) {
  std::size_t bad       = 0;
  std::size_t bad_alpha = 0;
  for (std::size_t index = 0; index < display.size(); ++index) {
    const float value = display[index];
    if (index % 4 == 3) {
      bad_alpha += value != alpha ? 1U : 0U;
    } else if (!std::isfinite(value) || value < 0.0f || value > 1.0f + 1e-6f) {
      ++bad;
    }
  }
  EXPECT_EQ(bad, 0U) << label;
  EXPECT_EQ(bad_alpha, 0U) << label;
}

auto ImagePlaneOf(const ExecutionPlan& plan, const PipelineDocument& document)
    -> FilmPrintImagePlan {
  const auto& bundle = SharedFilmPrintTables().Bundle();
  const auto  film   = document.Drt()->Params().FilmPrint();
  return MakeFilmPrintImagePlan(plan.geometry, bundle.ImagePlaneConstants(),
                                bundle.Film(film.negative).layer_spread_um, true, film,
                                document.Drt()->Params().FilmFormat());
}

class VulkanFilmPrintTest : public vulkan_workspace_test::VulkanWorkspaceFixture {
 protected:
  void SetUp() override {
    VulkanWorkspaceFixture::SetUp();
    if (IsSkipped()) {
      return;
    }
    if (!fs::exists(FilmPrintResourceDirectory() / "manifest.json")) {
      GTEST_SKIP() << "No film print resources at " << FilmPrintResourceDirectory().string()
                   << ". Configure with ALCEDO_FILM_PRINT_RESOURCE_DIR. This is not a pass.";
    }
  }
};

class VulkanFilmPrintComparisonTest : public VulkanFilmPrintTest {
 protected:
  void SetUp() override {
    VulkanFilmPrintTest::SetUp();
    if (IsSkipped()) {
      return;
    }
#if defined(ALCEDO_VULKAN_FILM_PRINT_CUDA_REFERENCE)
    constexpr std::uint32_t kNvidiaVendorId = 0x10DE;
    int                     cuda_devices    = 0;
    use_cuda_ = vulkan::VulkanContext::Instance().Capabilities().vendor_id == kNvidiaVendorId &&
                ::cudaGetDeviceCount(&cuda_devices) == cudaSuccess && cuda_devices > 0;
    if (use_cuda_) {
      std::printf("reference backend: CUDA\n");
      return;
    }
#endif
    const std::string reason = PrepareReferenceBackend();
    ASSERT_TRUE(reason.empty()) << reason;
    std::printf("reference backend: %s\n", kReferenceBackend);
  }

  /// Calls @p run with the device type and the name of the reference backend of this GPU.
  template <class Run>
  void WithReference(Run&& run) {
#if defined(ALCEDO_VULKAN_FILM_PRINT_CUDA_REFERENCE)
    if (use_cuda_) {
      run.template operator()<CudaRenderDevice>("CUDA");
      return;
    }
#endif
    run.template operator()<ReferenceRenderDevice>(kReferenceBackend);
  }

  /// Renders @p linear on both backends with fresh devices and expects the outputs equal.
  void ExpectEqualRenders(const std::string& label, const PipelineDocument& document,
                          const ExecutionPlan& plan, const std::vector<float>& linear) {
    WithReference([&]<class Reference>(const char* name) {
      VulkanRenderDevice vulkan_device;
      Reference          reference_device;
      const auto         vulkan    = RenderFilm(vulkan_device, plan, document, linear);
      const auto         reference = RenderFilm(reference_device, plan, document, linear);
      ExpectDisplayRange(label, vulkan, 0.75f);
      ExpectEqualToReference(label, reference, vulkan, plan.geometry.render_extent.width,
                             ToleranceFor(name, plan), name);
    });
  }

  bool use_cuda_ = false;
};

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

TEST_F(VulkanFilmPrintTest, NegativeScanTheGrainOfTheNegativeAndHdrFailBeforeACommand) {
  constexpr std::uint32_t kSize = 64;
  ExecutionPlan           view;
  SetView(view, {kSize, kSize}, {kSize, kSize});
  VulkanRenderDevice device;
  PreparedRawInput   empty;

  const auto expect_failure = [&](const std::string& label, const PipelineDocument& document,
                                  const ExecutionPlan& plan, const char* text) {
    const auto& extent = plan.geometry.render_extent;
    const auto  field  = PatchField(extent.width, extent.height, 20, 20, 8);
    device.BeginRender();
    auto& workspace = device.Workspace();
    workspace.PrepareResultValidity(plan, document, empty);
    auto& scene = workspace.AcquireImageForWrite(
        kSceneId, {extent.width, extent.height, TextureFormat::Rgba32f});
    workspace.Device().UploadTexture2D(scene.Texture(), std::as_bytes(std::span(field)),
                                       device.CommandContext());
    const auto before = vulkan::ReadVulkanApiCounters();
    try {
      (void)ExecuteVulkanDrt(device, plan, document, FrameSceneBinding::CachedImage(kSceneId));
      ADD_FAILURE() << label << ": no error";
    } catch (const std::runtime_error& error) {
      std::printf("%s: %s\n", label.c_str(), error.what());
      EXPECT_NE(std::string(error.what()).find(text), std::string::npos) << error.what();
    }
    const auto delta = vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters());
    EXPECT_EQ(delta.dispatches, 0U) << label;
    device.CancelRender();
  };

  expect_failure("Negative Scan",
                 FilmDocument("kodak_portra_400", std::string{kFilmNegativeScanId}), view, "VK14");
  {
    // The compiled plan holds the Film Grain of the DRT, whose value the film print reads for its
    // negative (decision U4).
    auto  document = FilmDocument();
    auto* grain =
        dynamic_cast<FilmGrainModel*>(document.Drt()->FindAdjustmentByType(type_ids::FilmGrain()));
    ASSERT_NE(grain, nullptr);
    grain->SetValue(0.5f);
    gpu_dag_test::EnsureTestCameraProfile(document);
    const auto input = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(64, 48),
                                                     gpu_dag_test::FullSensor(64, 48));
    const auto plan  = GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
    expect_failure("grain of the negative", document, plan, "VK14");
  }
  {
    auto               document = FilmDocument();
    DrtParameterUpdate update;
    update.encoding_space = DrtColorSpace::Rec2020;
    update.encoding_eotf  = DrtEotf::St2084;
    document.Drt()->Params().ApplyUpdate(update);
    expect_failure("HDR output", document, view, "film print");
  }

  // The direct call refuses the grain of the negative, and a render that has not begun.
  const auto document = FilmDocument();
  EXPECT_THROW(RecordVulkanFilmPrint(device, view, *document.Drt(), std::nullopt,
                                     FrameSceneBinding::CachedImage(kSceneId),
                                     FrameSceneBinding::CachedImage(view.display_output), kSize,
                                     kSize, 0.0f),
               std::runtime_error);
  device.BeginRender();
  const auto before = vulkan::ReadVulkanApiCounters();
  try {
    RecordVulkanFilmPrint(device, view, *document.Drt(), std::nullopt,
                          FrameSceneBinding::CachedImage(kSceneId),
                          FrameSceneBinding::CachedImage(view.display_output), kSize, kSize, 0.5f);
    ADD_FAILURE() << "direct call with grain: no error";
  } catch (const std::runtime_error& error) {
    EXPECT_NE(std::string(error.what()).find("VK14"), std::string::npos) << error.what();
  }
  EXPECT_EQ(vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters()).dispatches, 0U);
  device.CancelRender();
}

}  // namespace
}  // namespace alcedo
