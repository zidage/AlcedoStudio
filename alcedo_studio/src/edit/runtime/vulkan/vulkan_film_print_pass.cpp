//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#ifdef HAVE_VULKAN

#include "edit/runtime/vulkan/vulkan_film_print_pass.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "edit/runtime/diffusion_filter_plan.hpp"
#include "edit/runtime/drt/drt_output_resolver.hpp"
#include "edit/runtime/drt_post_film_grain.hpp"
#include "edit/runtime/film/film_negative_scan.hpp"
#include "edit/runtime/film/film_print_kernel_tables.hpp"
#include "edit/runtime/film/film_print_math.h"
#include "edit/runtime/film/film_print_resources.hpp"
#include "edit/runtime/film_print_plan.hpp"
#include "edit/runtime/runtime_invalidation.hpp"
#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/texture_pool.hpp"
#include "edit/runtime/vulkan/vulkan_film_print_layout.h"
#include "edit/runtime/vulkan/vulkan_kernel_dispatch.hpp"
#include "edit/runtime/vulkan/vulkan_scene_view.hpp"
#include "vulkan/vulkan_film_print_kernels.hpp"

namespace alcedo {
namespace {

namespace kernels                  = vulkan::film_print_kernels;

constexpr const char* kErrorPrefix = "RecordVulkanFilmPrint";

// The kernels read the fixed values by the word positions of vulkan_film_print_layout.h.
#define ALCEDO_CHECK_FP_WORD(member, word) \
  static_assert(offsetof(FilmKernelParams, member) == 4 * (word), #member)
ALCEDO_CHECK_FP_WORD(ap1_to_xyz, ALCEDO_VK_FP_AP1_TO_XYZ);
ALCEDO_CHECK_FP_WORD(locus_white, ALCEDO_VK_FP_LOCUS_WHITE);
ALCEDO_CHECK_FP_WORD(locus_keep, ALCEDO_VK_FP_LOCUS_KEEP);
ALCEDO_CHECK_FP_WORD(locus_inner_squared, ALCEDO_VK_FP_LOCUS_INNER_SQUARED);
ALCEDO_CHECK_FP_WORD(uv_scale, ALCEDO_VK_FP_UV_SCALE);
ALCEDO_CHECK_FP_WORD(layer_gain, ALCEDO_VK_FP_LAYER_GAIN);
ALCEDO_CHECK_FP_WORD(curve_offset, ALCEDO_VK_FP_CURVE_OFFSET);
ALCEDO_CHECK_FP_WORD(curve_step, ALCEDO_VK_FP_CURVE_STEP);
ALCEDO_CHECK_FP_WORD(inhibition_k, ALCEDO_VK_FP_INHIBITION_K);
ALCEDO_CHECK_FP_WORD(inhibition_image_k, ALCEDO_VK_FP_INHIBITION_IMAGE_K);
ALCEDO_CHECK_FP_WORD(inhibition_point_k, ALCEDO_VK_FP_INHIBITION_POINT_K);
ALCEDO_CHECK_FP_WORD(inhibition_offset, ALCEDO_VK_FP_INHIBITION_OFFSET);
ALCEDO_CHECK_FP_WORD(inhibition_step, ALCEDO_VK_FP_INHIBITION_STEP);
ALCEDO_CHECK_FP_WORD(print_start, ALCEDO_VK_FP_PRINT_START);
ALCEDO_CHECK_FP_WORD(print_step, ALCEDO_VK_FP_PRINT_STEP);
ALCEDO_CHECK_FP_WORD(xyz_to_display, ALCEDO_VK_FP_XYZ_TO_DISPLAY);
ALCEDO_CHECK_FP_WORD(gamut_threshold, ALCEDO_VK_FP_GAMUT_THRESHOLD);
ALCEDO_CHECK_FP_WORD(gamut_scale, ALCEDO_VK_FP_GAMUT_SCALE);
ALCEDO_CHECK_FP_WORD(gamut_power, ALCEDO_VK_FP_GAMUT_POWER);
ALCEDO_CHECK_FP_WORD(negative_grade_grey, ALCEDO_VK_FP_NEGATIVE_GRADE_GREY);
ALCEDO_CHECK_FP_WORD(display_luminance, ALCEDO_VK_FP_DISPLAY_LUMINANCE);
ALCEDO_CHECK_FP_WORD(display_surround_power, ALCEDO_VK_FP_DISPLAY_SURROUND_POWER);
ALCEDO_CHECK_FP_WORD(locus_facets, ALCEDO_VK_FP_LOCUS_FACETS);
ALCEDO_CHECK_FP_WORD(uv_nodes, ALCEDO_VK_FP_UV_NODES);
ALCEDO_CHECK_FP_WORD(curve_stored, ALCEDO_VK_FP_CURVE_STORED);
ALCEDO_CHECK_FP_WORD(curve_lengths, ALCEDO_VK_FP_CURVE_LENGTHS);
ALCEDO_CHECK_FP_WORD(inhibition_stored, ALCEDO_VK_FP_INHIBITION_STORED);
ALCEDO_CHECK_FP_WORD(inhibition_lengths, ALCEDO_VK_FP_INHIBITION_LENGTHS);
ALCEDO_CHECK_FP_WORD(inhibition_has_image, ALCEDO_VK_FP_INHIBITION_HAS_IMAGE);
ALCEDO_CHECK_FP_WORD(inhibition_has_point, ALCEDO_VK_FP_INHIBITION_HAS_POINT);
ALCEDO_CHECK_FP_WORD(print_edge, ALCEDO_VK_FP_PRINT_EDGE);
ALCEDO_CHECK_FP_WORD(curves_offset, ALCEDO_VK_FP_CURVES_OFFSET);
ALCEDO_CHECK_FP_WORD(inhibition_values_offset, ALCEDO_VK_FP_INHIBITION_VALUES_OFFSET);
ALCEDO_CHECK_FP_WORD(normals_offset, ALCEDO_VK_FP_NORMALS_OFFSET);
ALCEDO_CHECK_FP_WORD(room_offset, ALCEDO_VK_FP_ROOM_OFFSET);
ALCEDO_CHECK_FP_WORD(display_encoding, ALCEDO_VK_FP_DISPLAY_ENCODING);
ALCEDO_CHECK_FP_WORD(cinema_look, ALCEDO_VK_FP_CINEMA_LOOK);
ALCEDO_CHECK_FP_WORD(negative_grade, ALCEDO_VK_FP_NEGATIVE_GRADE);
ALCEDO_CHECK_FP_WORD(light_table, ALCEDO_VK_FP_LIGHT_TABLE);
ALCEDO_CHECK_FP_WORD(scan, ALCEDO_VK_FP_SCAN);
#undef ALCEDO_CHECK_FP_WORD
static_assert(sizeof(FilmKernelParams) == 4 * ALCEDO_VK_FP_WORDS);
static_assert(kFilmBlurMaxRadius + 1 == ALCEDO_VK_FP_BLUR_TAPS);
static_assert(offsetof(FilmBlurKernel, weights) == 4 * ALCEDO_VK_FP_BLUR_WEIGHTS);
static_assert(sizeof(FilmBlurKernel) == 4 * ALCEDO_VK_FP_BLUR_WORDS);
static_assert(kFilmNarrowSpreadMaxRadius + 1 == ALCEDO_VK_FP_NARROW_TAPS);
static_assert(offsetof(FilmNarrowKernel, x) == 4 * ALCEDO_VK_FP_NARROW_X);
static_assert(offsetof(FilmNarrowKernel, y) == 4 * ALCEDO_VK_FP_NARROW_Y);
static_assert(sizeof(FilmNarrowKernel) == 4 * ALCEDO_VK_FP_NARROW_WORDS);

/// The fixed values of one render, uploaded together: the form of the OpenCL pass.
struct FilmPrintDeviceData {
  FilmKernelParams params;
  FilmBlurKernel   spread_x[2];
  FilmBlurKernel   spread_y[2];
  FilmNarrowKernel spread_narrow;
  FilmBlurKernel   inhibitor_x;
  FilmBlurKernel   inhibitor_y;
  FilmBlurKernel   halation_x;
  FilmBlurKernel   halation_y;
  FilmBlurKernel   flare_x;
  FilmBlurKernel   flare_y;
};

using Texture = VulkanBackend::Texture2D;
using Lease   = ResourceLease<VulkanBackend>;

[[noreturn]] void Fail(const std::string& message) {
  throw std::runtime_error(std::string(kErrorPrefix) + ": " + message);
}

/// One image between the steps: 3 floats per pixel in the transient arena.
struct Plane {
  VkDeviceAddress address = 0;
};

/// The context of one recording.
struct Recording {
  VulkanRenderDevice& device;
  VkDeviceAddress     data = 0;  ///< The uploaded FilmPrintDeviceData

  [[nodiscard]] auto  Member(std::size_t offset) const -> VkDeviceAddress { return data + offset; }
  [[nodiscard]] auto  Params() const -> VkDeviceAddress {
    return Member(offsetof(FilmPrintDeviceData, params));
  }
};

/// The names of the kernel groups that a recording runs, for a test.
class PassNames {
 public:
  explicit PassNames(std::vector<std::string>* names) : names_(names) {}
  void Mark(const char* name) {
    if (names_ != nullptr) names_->emplace_back(name);
  }

 private:
  std::vector<std::string>* names_;
};

auto AllocatePlane(VulkanRenderDevice& device, std::uint32_t width, std::uint32_t height) -> Plane {
  const auto bytes   = static_cast<std::size_t>(width) * height * 3U * sizeof(float);
  void*      pointer = device.Workspace().TransientBuffers().Allocate(bytes);
  if (pointer == nullptr) {
    Fail("transient allocation failed");
  }
  return Plane{static_cast<VkDeviceAddress>(reinterpret_cast<std::uintptr_t>(pointer))};
}

void CopyAffine(float (&destination)[6], const Matrix3x3& matrix) {
  for (int index = 0; index < 6; ++index) {
    destination[index] = matrix.m[index];
  }
}

template <class PushConstants, std::size_t Count = 0>
void Dispatch(VulkanRenderDevice& device, const vulkan::VulkanKernelDescriptor& kernel,
              const PushConstants& push, std::uint32_t width, std::uint32_t height,
              const std::array<VulkanImageBinding, Count>& images = {}) {
  RecordKernelDispatch(device.Workspace().Device(), device.CommandContext(), kernel, images,
                       PushConstantBytes(push),
                       WorkgroupsCovering(width, height, kernels::kGroupSize, kernels::kGroupSize));
}

void BlurHorizontal(const Recording& r, const Plane& src, const Plane& dst, std::uint32_t width,
                    std::uint32_t height, std::size_t blur_member) {
  static const auto          kKernel = kernels::BlurHorizontalDescriptor();
  kernels::BlurPushConstants push;
  push.source      = src.address;
  push.destination = dst.address;
  push.blur        = r.Member(blur_member);
  push.width       = static_cast<std::int32_t>(width);
  push.height      = static_cast<std::int32_t>(height);
  Dispatch(r.device, kKernel, push, width, height);
}

void BlurVertical(const Recording& r, const Plane& src, const Plane& dst, std::uint32_t width,
                  std::uint32_t height, std::size_t blur_member, float weight, bool accumulate) {
  static const auto          kKernel = kernels::BlurVerticalDescriptor();
  kernels::BlurPushConstants push;
  push.source      = src.address;
  push.destination = dst.address;
  push.blur        = r.Member(blur_member);
  push.width       = static_cast<std::int32_t>(width);
  push.height      = static_cast<std::int32_t>(height);
  push.weight      = weight;
  push.accumulate  = accumulate ? 1 : 0;
  Dispatch(r.device, kKernel, push, width, height);
}

void BlurVerticalToImage(const Recording& r, const Plane& src, const Texture& dst,
                         std::uint32_t width, std::uint32_t height, std::size_t blur_member) {
  static const auto          kKernel = kernels::BlurVerticalToImageDescriptor();
  kernels::BlurPushConstants push;
  push.source = src.address;
  push.blur   = r.Member(blur_member);
  push.width  = static_cast<std::int32_t>(width);
  push.height = static_cast<std::int32_t>(height);
  Dispatch(r.device, kKernel, push, width, height,
           std::array<VulkanImageBinding, 1>{VulkanImageBinding{kernels::kResultBinding, &dst}});
}

void CanvasReduce(const Recording& r, const Plane& src, std::uint32_t width, std::uint32_t height,
                  const Plane& dst, ImageExtent extent, const Matrix3x3& canvas_to_render,
                  std::uint32_t samples, int mode, VkDeviceAddress print) {
  static const auto                  kKernel = kernels::CanvasReduceDescriptor();
  kernels::CanvasReducePushConstants push;
  push.source      = src.address;
  push.destination = dst.address;
  push.print       = print;
  push.params      = r.Params();
  CopyAffine(push.canvas_to_render, canvas_to_render);
  push.width      = static_cast<std::int32_t>(width);
  push.height     = static_cast<std::int32_t>(height);
  push.dst_width  = static_cast<std::int32_t>(extent.width);
  push.dst_height = static_cast<std::int32_t>(extent.height);
  push.samples    = static_cast<std::int32_t>(samples);
  push.mode       = mode;
  Dispatch(r.device, kKernel, push, extent.width, extent.height);
}

void BoxReduce(const Recording& r, const vulkan::VulkanKernelDescriptor& kernel, const Plane& src,
               std::uint32_t src_width, std::uint32_t src_height, const Plane& dst,
               ImageExtent extent) {
  kernels::ReducePushConstants push;
  push.source      = src.address;
  push.destination = dst.address;
  push.src_width   = static_cast<std::int32_t>(src_width);
  push.src_height  = static_cast<std::int32_t>(src_height);
  push.columns     = static_cast<std::int32_t>(extent.width);
  push.rows        = static_cast<std::int32_t>(extent.height);
  Dispatch(r.device, kernel, push, extent.width, extent.height);
}

/**
 * @brief The canonical result @p id: the published image, or an image from @p build (the rule of
 * `DecideDiffusionScatter` and of `ReadOrBuildCanvasResult` of the OpenCL pass).
 */
template <class Build>
auto ReadOrBuildCanvasResult(VulkanRenderDevice& device, const ExecutionPlan& plan,
                             const GraphValueId& id, ImageExtent extent, std::uint32_t long_edge,
                             std::optional<Lease>& temporary, Build&& build) -> const Texture* {
  auto&      workspace    = device.Workspace();
  auto&      invalidation = workspace.ResultInvalidation();
  const bool persist      = workspace.PersistsResult(id);
  const bool full_edit    = CoversFullEditSpace(plan.geometry);
  Lease*     canonical    = nullptr;
  if (persist) {
    const auto needed = invalidation.MakeImageRepresentation(
        id, extent, TextureFormat::Rgba32f, DiffusionScatterRequiredDetail(full_edit, long_edge));
    canonical = workspace.Images().BindValidResult(id, invalidation.RequiredRevision(id), needed,
                                                   workspace.Device().CompletedSubmission());
  } else {
    ++device.PassStats().result_policy_bypass;
  }
  const auto decision = DecideDiffusionScatter(persist, canonical != nullptr, full_edit, long_edge);
  if (decision.action == DiffusionScatterAction::SampleCanonical) {
    const auto& texture = canonical->Texture();
    if (texture.Format() != TextureFormat::Rgba32f || texture.Width() != extent.width ||
        texture.Height() != extent.height) {
      Fail("a published canvas is not an RGBA32F image of its extent");
    }
    ++device.PassStats().film_canvas_sample;
    return &texture;
  }
  const Texture* target = nullptr;
  if (decision.persist_canonical) {
    target =
        &workspace.AcquireImageForWrite(id, {extent.width, extent.height, TextureFormat::Rgba32f})
             .Texture();
  } else {
    temporary.emplace(
        workspace.Textures().Acquire({extent.width, extent.height, TextureFormat::Rgba32f}));
    target = &temporary->Texture();
  }
  build(*target);
  if (decision.persist_canonical) {
    const auto published = invalidation.MakeImageRepresentation(id, extent, TextureFormat::Rgba32f,
                                                                decision.current_long_edge);
    workspace.Images().RecordUnpublished(id, invalidation.RequiredRevision(id), published,
                                         device.CommandContext().SubmissionId(),
                                         decision.current_long_edge);
  }
  ++device.PassStats().film_canvas_rebuild;
  return target;
}

/// The value buffer of the fixed values of the DRT node @p drt_id, with the upload of @p data.
auto UploadDeviceData(VulkanRenderDevice& device, const NodeId& drt_id,
                      const FilmPrintDeviceData& data) -> VkDeviceAddress {
  auto&              workspace = device.Workspace();
  auto&              backend   = workspace.Device();
  const GraphValueId id{drt_id, PortId{"runtime.film_print"}};
  auto*              buffer = workspace.Values().Find(id);
  if (buffer == nullptr || buffer->Bytes() < sizeof(FilmPrintDeviceData)) {
    workspace.Values().Store(id, backend.CreateBuffer(sizeof(FilmPrintDeviceData)));
    buffer = workspace.Values().Find(id);
    if (buffer == nullptr) {
      Fail("the store of the fixed values failed");
    }
  }
  backend.UploadBufferRange(*buffer, 0,
                            std::as_bytes(std::span<const FilmPrintDeviceData, 1>(&data, 1)),
                            device.CommandContext());
  return buffer->DeviceAddress();
}

}  // namespace

void RequireVulkanFilmPrintPhase(const ExecutionPlan& plan, const DrtNodeModel& drt,
                                 float grain_strength, const char* caller) {
  const auto film = drt.Params().FilmPrint();
  if (IsFilmNegativeScan(film.negative, film.print_material)) {
    throw std::runtime_error(std::string(caller) +
                             ": print material Negative Scan is phase VK14 of the Vulkan backend");
  }
  if (grain_strength != 0.0f &&
      MakeDrtFilmPrintGrainPlan(drt, grain_strength, plan.geometry).enabled) {
    throw std::runtime_error(std::string(caller) +
                             ": the grain of the negative is phase VK14 of the Vulkan backend");
  }
}

void RecordVulkanFilmPrint(VulkanRenderDevice& device, const ExecutionPlan& plan,
                           const DrtNodeModel& drt, std::optional<FilmRawWhite> raw_white,
                           const FrameSceneBinding& scene, const FrameSceneBinding& display,
                           std::uint32_t width, std::uint32_t height, float grain_strength,
                           std::vector<std::string>* pass_names, bool separate_narrow_spread) {
  auto& workspace = device.Workspace();
  if (!workspace.IsRendering()) {
    Fail("BeginRender has not been called");
  }
  const auto resolved =
      DrtOutputResolver::ResolveNode(drt, plan.output_color_override, "ExecuteVulkanDrt");
  RequireVulkanFilmPrintPhase(plan, drt, grain_strength, kErrorPrefix);
  const auto scene_view   = VulkanBindScene(device, scene);
  const auto display_view = VulkanBindScene(device, display);
  if (scene_view.width != width || scene_view.height != height || display_view.width != width ||
      display_view.height != height) {
    Fail("the scene and the display output differ in size from the render");
  }

  const auto          film        = drt.Params().FilmPrint();
  auto&               tables      = SharedFilmPrintTables();
  const auto&         bundle      = tables.Bundle();
  const auto          light       = bundle.SceneLightMix(film.scene_light, raw_white);
  const auto          tables_data = tables.Resolve(film.negative, film.print_material, light);

  FilmPrintDeviceData uploaded{};
  film_print_kernel_tables::FillParams(bundle, film.negative, film.print_material, light,
                                       tables_data->edge, uploaded.params);
  uploaded.params.display_encoding = static_cast<std::uint32_t>(resolved.eotf_);
  const auto& params               = uploaded.params;

  const auto  negative             = bundle.Film(film.negative);
  const auto  image =
      MakeFilmPrintImagePlan(plan.geometry, bundle.ImagePlaneConstants(), negative.layer_spread_um,
                             params.inhibition_has_image != 0U || params.negative_grade != 0U, film,
                             drt.Params().FilmFormat());
  // With no blur, one dispatch computes the final amounts, so FP4 and FP5 need no other image.
  const bool inhibitor_blur = image.image_plane && params.inhibition_has_image != 0U;

  uploaded.spread_x[0]      = image.spread_x[0];
  uploaded.spread_x[1]      = image.spread_x[1];
  uploaded.spread_y[0]      = image.spread_y[0];
  uploaded.spread_y[1]      = image.spread_y[1];
  uploaded.spread_narrow    = image.spread_narrow;
  uploaded.inhibitor_x      = image.inhibitor_x;
  uploaded.inhibitor_y      = image.inhibitor_y;
  uploaded.halation_x       = image.halation_x;
  uploaded.halation_y       = image.halation_y;
  uploaded.flare_x          = image.flare_x;
  uploaded.flare_y          = image.flare_y;

  auto&      backend        = workspace.Device();
  auto&      context        = device.CommandContext();
  const auto print          = backend.AcquireLut(tables_data->print_key, tables_data->print_rgba,
                                                 tables_data->edge, context);
  const auto table          = backend.AcquireKeyedBuffer(
      tables_data->kernel_key, std::as_bytes(std::span(tables_data->kernel_values)), context);
  // BeginRender waited for the earlier render, so an idle slab has no queued work.
  workspace.TransientBuffers().ReleaseIdleSlabsWhenNoneHolds(static_cast<std::size_t>(width) *
                                                             height * 3U * sizeof(float));
  const Recording recording{device, UploadDeviceData(device, drt.Id(), uploaded)};
  const auto      params_address = recording.Params();
  const auto      values         = table.address;
  const auto      print_rgba     = print.address;
  const auto      w              = static_cast<std::int32_t>(width);
  const auto      h              = static_cast<std::int32_t>(height);
  const Texture&  unused_image   = backend.DummyStorageImage(TextureFormat::Rgba32f);
  PassNames       names(pass_names);

  // FP1.
  Plane           q = AllocatePlane(device, width, height);
  {
    static const auto              kKernel = kernels::ExposureDescriptor();
    kernels::ExposurePushConstants push;
    push.source = scene_view.buffer;
    push.q      = q.address;
    push.values = values;
    push.params = params_address;
    push.width  = width;
    push.height = height;
    Dispatch(device, kKernel, push, width, height,
             std::array<VulkanImageBinding, 1>{VulkanImageBinding{
                 kernels::kSceneBinding, VulkanSceneImageBinding(backend, scene_view)}});
  }
  names.Mark("FP1 exposure");

  // FP2, rule 'spread_per_layer_pass'. After the spread, the first image holds the amounts.
  std::optional<Plane> scratch;
  Plane                a{};
  if (image.spread_passes != 0U) {
    const Plane spread = AllocatePlane(device, width, height);
    scratch.emplace(AllocatePlane(device, width, height));
    if (image.spread_narrow_fused && !separate_narrow_spread) {
      BlurHorizontal(recording, q, *scratch, width, height,
                     offsetof(FilmPrintDeviceData, spread_x) + sizeof(FilmBlurKernel));
      names.Mark("FP2 wide horizontal");
      static const auto                    kKernel = kernels::SpreadVerticalDescriptor();
      kernels::SpreadVerticalPushConstants push;
      push.middle      = scratch->address;
      push.exposure    = q.address;
      push.destination = spread.address;
      push.wide =
          recording.Member(offsetof(FilmPrintDeviceData, spread_y) + sizeof(FilmBlurKernel));
      push.narrow        = recording.Member(offsetof(FilmPrintDeviceData, spread_narrow));
      push.width         = w;
      push.height        = h;
      push.wide_weight   = image.spread_weight[1];
      push.narrow_weight = image.spread_weight[0];
      Dispatch(device, kKernel, push, width, height);
      names.Mark("FP2 vertical, with the narrow Gaussian");
    } else {
      for (std::uint32_t pass = 0; pass < image.spread_passes; ++pass) {
        BlurHorizontal(recording, q, *scratch, width, height,
                       offsetof(FilmPrintDeviceData, spread_x) + pass * sizeof(FilmBlurKernel));
        BlurVertical(recording, *scratch, spread, width, height,
                     offsetof(FilmPrintDeviceData, spread_y) + pass * sizeof(FilmBlurKernel),
                     image.spread_weight[pass], pass != 0U);
      }
      names.Mark("FP2 spread, 2 separate passes");
    }
    a = q;
    q = spread;
  } else {
    a = AllocatePlane(device, width, height);
  }

  const auto           long_edge = (std::max)(width, height);
  const auto           canvas    = image.canvas_extent;

  // FP3: the canonical image, then a read of it per layer, in one dispatch with the first amounts.
  std::optional<Lease> temporary_halation;
  const Texture*       halation = &unused_image;
  if (image.halation_active) {
    halation = ReadOrBuildCanvasResult(
        device, plan, FilmHalationResultId(plan.drt.node_id), canvas, long_edge, temporary_halation,
        [&](const Texture& target) {
          const Plane reduced = AllocatePlane(device, canvas.width, canvas.height);
          const Plane middle  = AllocatePlane(device, canvas.width, canvas.height);
          CanvasReduce(recording, q, width, height, reduced, canvas, image.canvas_to_render,
                       image.canvas_samples, ALCEDO_VK_FP_CANVAS_VALUE, print_rgba);
          BlurHorizontal(recording, reduced, middle, canvas.width, canvas.height,
                         offsetof(FilmPrintDeviceData, halation_x));
          BlurVerticalToImage(recording, middle, target, canvas.width, canvas.height,
                              offsetof(FilmPrintDeviceData, halation_y));
        });
    names.Mark("FP3 canvas");
  }
  const std::array<VulkanImageBinding, 1> halation_binding = {
      VulkanImageBinding{kernels::kCanvasBinding, halation}};
  const auto fill_halation = [&](kernels::HalationPushConstants& push) {
    push.values = values;
    push.params = params_address;
    CopyAffine(push.render_to_canvas, image.render_to_canvas);
    for (std::size_t k = 0; k < 3; ++k) {
      push.strength[k] = image.halation_strength[k];
    }
    push.canvas_width  = static_cast<std::int32_t>(canvas.width);
    push.canvas_height = static_cast<std::int32_t>(canvas.height);
    push.width         = w;
    push.height        = h;
  };

  // FP4 and FP5, rules 'inhibition_two_steps' and 'inhibition_image_part'. After FP4, the image of
  // the exposure holds the log exposure that the steps read.
  if (inhibitor_blur && image.inhibitor_half_size) {
    // Only the last step writes full-size amounts. The first amounts and the first step write the
    // box mean directly.
    const auto  extent  = image.inhibitor_extent;
    const auto  columns = static_cast<std::int32_t>(extent.width);
    const auto  rows    = static_cast<std::int32_t>(extent.height);
    const Plane reduced = AllocatePlane(device, extent.width, extent.height);
    const Plane middle  = AllocatePlane(device, extent.width, extent.height);
    {
      static const auto              kKernel = kernels::ReducedFirstAmountsDescriptor();
      kernels::HalationPushConstants push;
      fill_halation(push);
      push.q       = q.address;
      push.a       = reduced.address;
      push.columns = columns;
      push.rows    = rows;
      push.flag    = image.halation_active ? 1 : 0;
      Dispatch(device, kKernel, push, extent.width, extent.height, halation_binding);
    }
    names.Mark("FP3 mix and FP4 first amounts, to half size");
    BlurHorizontal(recording, reduced, middle, extent.width, extent.height,
                   offsetof(FilmPrintDeviceData, inhibitor_x));
    BlurVertical(recording, middle, reduced, extent.width, extent.height,
                 offsetof(FilmPrintDeviceData, inhibitor_y), 1.0f, false);
    names.Mark("FP4 inhibitor blur");
    const auto step = [&](const vulkan::VulkanKernelDescriptor& kernel, const Plane& output,
                          std::uint32_t dispatch_width, std::uint32_t dispatch_height) {
      kernels::StepPushConstants push;
      push.log_q     = q.address;
      push.output    = output.address;
      push.inhibitor = reduced.address;
      push.values    = values;
      push.params    = params_address;
      push.width     = w;
      push.height    = h;
      push.columns   = columns;
      push.rows      = rows;
      Dispatch(device, kernel, push, dispatch_width, dispatch_height);
    };
    static const auto kStepToReduced = kernels::StepToReducedDescriptor();
    step(kStepToReduced, middle, extent.width, extent.height);
    names.Mark("FP5 first step, to half size");
    BlurHorizontal(recording, middle, reduced, extent.width, extent.height,
                   offsetof(FilmPrintDeviceData, inhibitor_x));
    // The vertical pass writes the blurred inhibitor of the last step into `middle`.
    BlurVertical(recording, reduced, middle, extent.width, extent.height,
                 offsetof(FilmPrintDeviceData, inhibitor_y), 1.0f, false);
    names.Mark("FP4 inhibitor blur");
    {
      static const auto          kKernel = kernels::StepHalfSizeDescriptor();
      kernels::StepPushConstants push;
      push.log_q     = q.address;
      push.output    = a.address;
      push.inhibitor = middle.address;
      push.values    = values;
      push.params    = params_address;
      push.width     = w;
      push.height    = h;
      push.columns   = columns;
      push.rows      = rows;
      Dispatch(device, kKernel, push, width, height);
    }
    names.Mark("FP5 last step");
  } else {
    if (image.halation_active) {
      static const auto              kKernel = kernels::HalationFirstAmountsDescriptor();
      kernels::HalationPushConstants push;
      fill_halation(push);
      push.q    = q.address;
      push.a    = a.address;
      push.flag = inhibitor_blur ? 1 : 0;
      Dispatch(device, kKernel, push, width, height, halation_binding);
      names.Mark("FP3 mix and FP4 amounts");
    } else {
      static const auto                  kKernel = kernels::FirstAmountsDescriptor();
      kernels::FirstAmountsPushConstants push;
      push.q              = q.address;
      push.a              = a.address;
      push.values         = values;
      push.params         = params_address;
      push.width          = width;
      push.height         = height;
      push.inhibitor_blur = inhibitor_blur ? 1 : 0;
      Dispatch(device, kKernel, push, width, height);
      names.Mark("FP4 amounts");
    }
    if (inhibitor_blur) {
      if (!scratch.has_value()) scratch.emplace(AllocatePlane(device, width, height));
      for (int pass = 0; pass < 2; ++pass) {
        BlurHorizontal(recording, a, *scratch, width, height,
                       offsetof(FilmPrintDeviceData, inhibitor_x));
        names.Mark("FP4 inhibitor horizontal");
        static const auto                  kKernel = kernels::StepVerticalDescriptor();
        kernels::StepVerticalPushConstants push;
        push.middle  = scratch->address;
        push.log_q   = q.address;
        push.amounts = a.address;
        push.blur    = recording.Member(offsetof(FilmPrintDeviceData, inhibitor_y));
        push.values  = values;
        push.params  = params_address;
        push.width   = w;
        push.height  = h;
        Dispatch(device, kKernel, push, width, height);
        names.Mark("FP4 vertical and FP5 inhibited step");
      }
    }
  }

  // Rule 'negative_show_grade': the blurred amounts, before the flare of FP6.
  std::optional<Plane> soft;
  if (image.image_plane && params.negative_grade != 0U) {
    const auto extent = image.inhibitor_extent;
    Plane      source = a;
    if (image.inhibitor_half_size) {
      static const auto kKernel = kernels::AmountsReduceDescriptor();
      const Plane       reduced = AllocatePlane(device, extent.width, extent.height);
      BoxReduce(recording, kKernel, a, width, height, reduced, extent);
      source = reduced;
    }
    const Plane middle = AllocatePlane(device, extent.width, extent.height);
    soft.emplace(AllocatePlane(device, extent.width, extent.height));
    BlurHorizontal(recording, source, middle, extent.width, extent.height,
                   offsetof(FilmPrintDeviceData, inhibitor_x));
    BlurVertical(recording, middle, *soft, extent.width, extent.height,
                 offsetof(FilmPrintDeviceData, inhibitor_y), 1.0f, false);
    names.Mark("FP6 blurred amounts of the negative grade");
  }

  // FP6: the canonical image of the blurred transmittance, or on a light table of the blurred
  // display light, then the fused point stages.
  std::optional<Lease> temporary_flare;
  const Texture*       flare       = &unused_image;
  const bool           light_table = params.light_table != 0U;
  if (image.flare_active) {
    const auto extent = image.flare_extent;
    const auto id     = light_table ? FilmLoupeFlareResultId(plan.drt.node_id)
                                    : FilmFlareResultId(plan.drt.node_id);
    flare             = ReadOrBuildCanvasResult(
        device, plan, id, extent, long_edge, temporary_flare, [&](const Texture& target) {
          const Plane reduced = AllocatePlane(device, canvas.width, canvas.height);
          CanvasReduce(
              recording, a, width, height, reduced, canvas, image.canvas_to_render,
              image.canvas_samples,
              light_table ? ALCEDO_VK_FP_CANVAS_DISPLAY_LIGHT : ALCEDO_VK_FP_CANVAS_TRANSMITTANCE,
              print_rgba);
          const Plane middle = AllocatePlane(device, extent.width, extent.height);
          // A canvas with a small flare sigma has no second reduction.
          Plane       source = reduced;
          if (extent.width != canvas.width || extent.height != canvas.height) {
            static const auto kKernel = kernels::BoxReduceDescriptor();
            source                    = AllocatePlane(device, extent.width, extent.height);
            BoxReduce(recording, kKernel, reduced, canvas.width, canvas.height, source, extent);
          }
          BlurHorizontal(recording, source, middle, extent.width, extent.height,
                                     offsetof(FilmPrintDeviceData, flare_x));
          BlurVerticalToImage(recording, middle, target, extent.width, extent.height,
                                          offsetof(FilmPrintDeviceData, flare_y));
        });
    names.Mark("FP6 flare canvas");
  }
  {
    static const auto             kKernel = kernels::DisplayDescriptor();
    kernels::DisplayPushConstants push;
    push.amounts     = a.address;
    push.scene       = scene_view.buffer;
    push.destination = display_view.buffer;
    push.print       = print_rgba;
    push.params      = params_address;
    push.soft        = soft.has_value() ? soft->address : 0;
    CopyAffine(push.render_to_flare, image.render_to_flare);
    push.flare_strength = image.flare;
    push.width          = w;
    push.height         = h;
    push.has_flare      = image.flare_active ? 1 : 0;
    push.flare_width    = static_cast<std::int32_t>(image.flare_extent.width);
    push.flare_height   = static_cast<std::int32_t>(image.flare_extent.height);
    push.soft_columns   = static_cast<std::int32_t>(image.inhibitor_extent.width);
    push.soft_rows      = static_cast<std::int32_t>(image.inhibitor_extent.height);
    push.soft_half_size = image.inhibitor_half_size ? 1 : 0;
    Dispatch(device, kKernel, push, width, height,
             std::array<VulkanImageBinding, 3>{
                 VulkanImageBinding{kernels::kSceneBinding,
                                    VulkanSceneImageBinding(backend, scene_view)},
                 VulkanImageBinding{kernels::kDestinationBinding,
                                    VulkanSceneImageBinding(backend, display_view)},
                 VulkanImageBinding{kernels::kCanvasBinding, flare}});
    names.Mark("FP6 display");
  }
}

}  // namespace alcedo

#endif  // HAVE_VULKAN
