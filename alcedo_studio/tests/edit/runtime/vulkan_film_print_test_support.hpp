//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// Support of the Vulkan film print tests (#1036, phases VK13 and VK14): the documents, the views,
// the scene fields, one render of the DRT pass on Vulkan or on the reference backend of the same
// GPU (CUDA on an NVIDIA GPU of a build with ALCEDO_VULKAN_FILM_PRINT_CUDA_REFERENCE, else OpenCL
// on Windows and Metal on macOS), and the fixtures. One test source of each executable includes it.

#pragma once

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

namespace alcedo::vulkan_film_print_test {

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
/// The linear AP1 of Negative Scan (`film_scan_linear_output`) with an image plane.
constexpr Tolerance kScanLinearTolerance      = {1.0e-4, 1.0e-4, 0, 5.0e-6};
/// The linear AP1 of Negative Scan on the point row: largest 5e-4, rms 1e-5. The point at input
/// level 6 and chroma 1.5 differs from CUDA by 2.5e-4 at a scan value of 0.32 (a relative 8e-4)
/// with the scan contrast 1.3 of the 5219 case, and the row rms is 6.8e-6 (AL3 record of the
/// ALDRT plan). The other point cases and the image plane stay below 2.5e-5.
constexpr Tolerance kScanPointLinearTolerance = {5.0e-4, 5.0e-4, 0, 1.0e-5};

/// The tolerance of a comparison with the reference backend @p name for @p plan.
inline auto         ToleranceFor(const char* name, const ExecutionPlan& plan) -> Tolerance {
  const auto& reference = plan.geometry.full_reference_extent;
  const bool  image_plane =
      (std::min)(reference.width, reference.height) >= kFilmImagePlaneSmallestEdge;
  if (image_plane && std::string(name) == "Metal") {
    return kMetalImagePlaneTolerance;
  }
  // The linear AP1 of Negative Scan (a test output) has no display encoding to compress the
  // differences of scene light above 1: rms 5e-6 (measured 1.0e-6 against CUDA, 2.3e-6 against
  // the fast math of Metal on the point row, VK14 record of the plan).
  if (plan.film_scan_linear_output) {
    return image_plane ? kScanLinearTolerance : kScanPointLinearTolerance;
  }
  return kFilmTolerance;
}

const GraphValueId kSceneId{NodeId{"grade.primary"}, PortId{"image"}};

inline auto        FilmDocument(const std::string& negative = "kodak_5207",
                                const std::string& material = "kodak_2383",
                                DrtEotf            eotf = DrtEotf::SrgbPiecewise) -> PipelineDocument {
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
inline auto NegativeGradeStock() -> std::string {
  const auto& bundle = SharedFilmPrintTables().Bundle();
  for (const auto& name : bundle.Negatives()) {
    if (!bundle.IsReversal(name.id) && bundle.Negative(name.id).negative_grade) {
      return name.id;
    }
  }
  return {};
}

/// Render @p render pixels of a @p reference frame (the view of `OpenClFilmPrintFixture`).
inline void SetView(ExecutionPlan& plan, Extent2D reference, Extent2D render,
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
inline auto PatchField(std::uint32_t width, std::uint32_t height, std::uint32_t x0,
                       std::uint32_t y0, std::uint32_t size) -> std::vector<float> {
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
inline auto PointInputs() -> std::vector<float> {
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
inline auto RenderFilm(Device& device, const ExecutionPlan& plan, const PipelineDocument& document,
                       const std::vector<float>& linear, bool publish = true)
    -> std::vector<float> {
  const auto&      extent = plan.geometry.render_extent;
  PreparedRawInput input;
  device.ResetPassStats();
  device.BeginRender();
  std::vector<float> display;
  try {
    auto& workspace = device.Workspace();
    workspace.PrepareResultValidity(plan, document, input);
    // A DRT/Post write (Film Grain of ACES 2.0 and OpenDRT) writes a scene-work member first.
    if (!plan.drt.post_adjustments.empty()) {
      workspace.EnsureSceneWorkImages({extent.width, extent.height});
    }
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
/// With @p unit_range false (the linear AP1 of Negative Scan), only values below 0 count.
inline void ExpectDisplayRange(const std::string& label, const std::vector<float>& display,
                               float alpha, bool unit_range = true) {
  std::size_t bad       = 0;
  std::size_t bad_alpha = 0;
  for (std::size_t index = 0; index < display.size(); ++index) {
    const float value = display[index];
    if (index % 4 == 3) {
      bad_alpha += value != alpha ? 1U : 0U;
    } else if (!std::isfinite(value) || value < 0.0f || (unit_range && value > 1.0f + 1e-6f)) {
      ++bad;
    }
  }
  EXPECT_EQ(bad, 0U) << label;
  EXPECT_EQ(bad_alpha, 0U) << label;
}

/// A Negative Scan document of @p negative with auto colour @p auto_colour (`off`: Neutral Scan).
inline auto ScanDocument(const std::string& negative    = "kodak_5207",
                         const std::string& auto_colour = "off",
                         DrtEotf            eotf = DrtEotf::SrgbPiecewise) -> PipelineDocument {
  auto               document = FilmDocument(negative, std::string{kFilmNegativeScanId}, eotf);
  DrtParameterUpdate update;
  update.film_scan_auto = auto_colour;
  document.Drt()->Params().ApplyUpdate(update);
  return document;
}

/// The right half of @p field (@p width x @p height) at twice its pixel size: the scene of the
/// region of `SetView(plan, {width, height}, {width, height * 2}, Translate(width / 2, 0) *
/// Scale(0.5))`.
inline auto ZoomRightHalf(const std::vector<float>& field, std::uint32_t width,
                          std::uint32_t height) -> std::vector<float> {
  std::vector<float> zoomed(static_cast<std::size_t>(width) * height * 2 * 4);
  for (std::uint32_t y = 0; y < height * 2; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const auto from = (static_cast<std::size_t>(y / 2) * width + width / 2 + x / 2) * 4;
      const auto to   = (static_cast<std::size_t>(y) * width + x) * 4;
      std::copy_n(field.begin() + static_cast<std::ptrdiff_t>(from), 4,
                  zoomed.begin() + static_cast<std::ptrdiff_t>(to));
    }
  }
  return zoomed;
}

/// The view of the right half of a @p width x @p height frame at twice its pixel size.
inline void SetZoomedRightHalf(ExecutionPlan& plan, std::uint32_t width, std::uint32_t height) {
  SetView(plan, {width, height}, {width, height * 2},
          Matrix3x3::Translate(static_cast<float>(width / 2), 0.0f) * Matrix3x3::Scale(0.5f, 0.5f));
}

inline auto ImagePlaneOf(const ExecutionPlan& plan, const PipelineDocument& document)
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
      ExpectDisplayRange(label, vulkan, 0.75f, !plan.film_scan_linear_output);
      ExpectEqualToReference(label, reference, vulkan, plan.geometry.render_extent.width,
                             ToleranceFor(name, plan), name);
    });
  }

  bool use_cuda_ = false;
};

}  // namespace alcedo::vulkan_film_print_test
