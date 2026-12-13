//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#ifdef HAVE_VULKAN

#include "edit/runtime/vulkan/vulkan_neighbor_dispatch.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>

#include "edit/runtime/clarity_pyramid_plan.hpp"
#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/vulkan/vulkan_kernel_dispatch.hpp"
#include "edit/runtime/vulkan/vulkan_scene_view.hpp"
#include "gpu/transient_allocation_policy.hpp"
#include "vulkan/vulkan_clarity_kernels.hpp"
#include "vulkan/vulkan_local_tone_kernels.hpp"
#include "vulkan/vulkan_primary_grade_neighbor_kernels.hpp"
#include "vulkan/vulkan_sharpen_kernels.hpp"

namespace alcedo {
namespace {

namespace kernels                  = vulkan::primary_grade_neighbor_kernels;

constexpr const char* kErrorPrefix = "Vulkan neighborhood";

[[noreturn]] void     Fail(const std::string& message) {
  throw std::runtime_error(std::string(kErrorPrefix) + ": " + message);
}

/// The checks of @p params that come before a command: the behavior and the vertical radius that
/// the workgroup tile holds.
void RequireKernelParams(const GradeNeighborParams& params, const char* caller) {
  RequireVulkanNeighborhoodKernelBehavior(params, caller);
  const auto radius = NeighborhoodVerticalRadius(params);
  if (radius > kernels::kMaxRadius) {
    throw std::invalid_argument(std::string(caller) + ": the vertical radius " +
                                std::to_string(radius) + " is above " +
                                std::to_string(kernels::kMaxRadius));
  }
}

/// The scratch image of the horizontal pass, after a check of its format and size.
auto RequireScratch(const VulkanNeighborOps::HorizontalScratch& scratch, std::uint32_t width,
                    std::uint32_t height) -> const VulkanBackend::Texture2D& {
  if (scratch.Empty()) {
    Fail("the horizontal scratch image is empty");
  }
  const auto& texture = scratch.Texture();
  if (texture.Format() != TextureFormat::Rgba32f || texture.Width() < width ||
      texture.Height() < height) {
    Fail("the horizontal scratch image is not an RGBA32F image of the size");
  }
  return texture;
}

void RequireSize(const VulkanSceneView& view, std::uint32_t width, std::uint32_t height,
                 const char* name) {
  if (view.width != width || view.height != height) {
    Fail(std::string("the ") + name + " differs in size from the neighborhood");
  }
}

/// Uploads the parameter record of @p work into its node value; the record does not fit in the
/// push constants. Returns the buffer.
auto UploadParams(VulkanRenderDevice& device, const NeighborWork& work)
    -> const VulkanBackend::Buffer& {
  auto&      workspace = device.Workspace();
  auto&      backend   = workspace.Device();
  const auto id        = VulkanNeighborParamsValueId(work);
  auto*      params    = workspace.Values().Find(id);
  if (params == nullptr || params->Bytes() < sizeof(GradeNeighborParams)) {
    workspace.Values().Store(id, backend.CreateBuffer(sizeof(GradeNeighborParams)));
    params = workspace.Values().Find(id);
    if (params == nullptr) {
      Fail("the parameter buffer store failed");
    }
  }
  backend.UploadBufferRange(*params, 0,
                            std::as_bytes(std::span<const GradeNeighborParams, 1>(&work.params, 1)),
                            device.CommandContext());
  return *params;
}

/// The checks of Sharpen parameters that come before a command.
void RequireSharpenParams(const GradeNeighborParams& params) {
  constexpr const char* kCaller = "VulkanNeighborOps::ExecuteSharpen";
  if (static_cast<AdjustmentBehavior>(params.behavior) != AdjustmentBehavior::Sharpen) {
    throw std::invalid_argument(std::string(kCaller) + ": behavior " +
                                std::to_string(params.behavior) + " is not Sharpen");
  }
  if (params.radius == 0 || params.radius > kSharpenMaxSupport) {
    throw std::invalid_argument(std::string(kCaller) + ": the support " +
                                std::to_string(params.radius) + " is not 1 to " +
                                std::to_string(kSharpenMaxSupport));
  }
  if (!std::isfinite(params.sigma_x) || !(params.sigma_x > 0.0F)) {
    throw std::invalid_argument(std::string(kCaller) + ": the sigma is not positive and finite");
  }
}

/// One level of a Clarity pyramid: an R32F plane, or an RGBA32F plane of the four remap
/// corrections of a pass, in the transient arena, read by device address.
struct ClarityPlane {
  VkDeviceAddress address = 0;
  std::int32_t    width   = 0;
  std::int32_t    height  = 0;
};

/// The Clarity kernels and the two shared pyramid kernels of the group local_tone (#1493).
class ClarityRecorder {
 public:
  explicit ClarityRecorder(VulkanRenderDevice& device) : device_(device) {}

  auto Allocate(std::uint32_t width, std::uint32_t height, std::size_t channels = 1)
      -> ClarityPlane {
    if (width > static_cast<std::uint32_t>((std::numeric_limits<std::int32_t>::max)()) ||
        height > static_cast<std::uint32_t>((std::numeric_limits<std::int32_t>::max)())) {
      Fail("the Clarity plane is too large");
    }
    const auto bytes = static_cast<std::size_t>(width) * height * channels * sizeof(float);
    void*      plane = device_.Workspace().TransientBuffers().Allocate(bytes);
    if (plane == nullptr) {
      Fail("the Clarity plane allocation failed");
    }
    return {static_cast<VkDeviceAddress>(reinterpret_cast<std::uintptr_t>(plane)),
            static_cast<std::int32_t>(width), static_cast<std::int32_t>(height)};
  }

  template <class PushConstants>
  void Dispatch(const vulkan::VulkanKernelDescriptor& kernel,
                std::span<const VulkanImageBinding> images, const PushConstants& push,
                std::int32_t width, std::int32_t height) {
    RecordKernelDispatch(
        device_.Workspace().Device(), device_.CommandContext(), kernel, images,
        PushConstantBytes(push),
        WorkgroupsCovering(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
                           vulkan::clarity_kernels::kGroupSize,
                           vulkan::clarity_kernels::kGroupSize));
  }

  void Down(const ClarityPlane& source, const ClarityPlane& output) {
    static const auto kKernel = vulkan::local_tone_kernels::PyramidDownDescriptor();
    vulkan::local_tone_kernels::PyramidDownPushConstants push;
    push.source     = source.address;
    push.output     = output.address;
    push.src_width  = source.width;
    push.src_height = source.height;
    push.dst_width  = output.width;
    push.dst_height = output.height;
    Dispatch(kKernel, {}, push, output.width, output.height);
  }

  /// A level down of the RGBA32F remap planes of one pass; nothing when no texel of the band
  /// reads the pass.
  void Down4(const ClarityPlane& source, const ClarityPlane& output, VkDeviceAddress range,
             float gamma, float gamma_step, std::uint32_t flags) {
    static const auto                          kKernel = vulkan::clarity_kernels::DownDescriptor();
    vulkan::clarity_kernels::DownPushConstants push;
    push.source     = source.address;
    push.output     = output.address;
    push.range      = range;
    push.src_width  = source.width;
    push.src_height = source.height;
    push.dst_width  = output.width;
    push.dst_height = output.height;
    push.gamma      = gamma;
    push.gamma_step = gamma_step;
    push.flags      = flags;
    Dispatch(kKernel, {}, push, output.width, output.height);
  }

  void Collapse(const ClarityPlane& fine, const ClarityPlane& coarse, const ClarityPlane& output) {
    static const auto kKernel = vulkan::local_tone_kernels::CollapseDescriptor();
    vulkan::local_tone_kernels::CollapsePushConstants push;
    push.laplacian     = fine.address;
    push.coarse        = coarse.address;
    push.output        = output.address;
    push.width         = output.width;
    push.height        = output.height;
    push.coarse_width  = coarse.width;
    push.coarse_height = coarse.height;
    Dispatch(kKernel, {}, push, output.width, output.height);
  }

  void Expand(const ClarityPlane& coarse, const ClarityPlane& output) {
    static const auto kKernel = vulkan::clarity_kernels::ExpandDescriptor();
    vulkan::clarity_kernels::ExpandPushConstants push;
    push.coarse        = coarse.address;
    push.output        = output.address;
    push.width         = output.width;
    push.height        = output.height;
    push.coarse_width  = coarse.width;
    push.coarse_height = coarse.height;
    Dispatch(kKernel, {}, push, output.width, output.height);
  }

 private:
  VulkanRenderDevice& device_;
};

}  // namespace

void RequireVulkanNeighborhoodKernelBehavior(const GradeNeighborParams& params,
                                             const char*                caller) {
  const auto behavior = static_cast<AdjustmentBehavior>(params.behavior);
  if (behavior == AdjustmentBehavior::FilmGrain) {
    throw std::invalid_argument(std::string(caller) +
                                ": Film Grain has its own pass, not the neighborhood kernels");
  }
  if (behavior == AdjustmentBehavior::Sharpen) {
    throw std::invalid_argument(std::string(caller) +
                                ": Sharpen has its own kernels (ExecuteSharpen)");
  }
  if (behavior == AdjustmentBehavior::Clarity) {
    throw std::invalid_argument(std::string(caller) +
                                ": Clarity has its own kernels (ExecuteClarity)");
  }
  if (behavior != AdjustmentBehavior::Halation) {
    throw std::invalid_argument(std::string(caller) + ": behavior " +
                                std::to_string(params.behavior) + " is not Halation");
  }
}

auto VulkanNeighborParamsValueId(const NeighborWork& work) -> GraphValueId {
  return GraphValueId{work.owner, PortId{"runtime.neighbor." + std::to_string(work.command_index)}};
}

auto VulkanNeighborOps::AcquireHorizontalScratch(VulkanRenderDevice& device, std::uint32_t width,
                                                 std::uint32_t height) -> HorizontalScratch {
  return device.Workspace().Textures().Acquire({width, height, TextureFormat::Rgba32f});
}

void VulkanNeighborOps::DispatchHorizontal(VulkanRenderDevice& device, const FrameSceneBinding& src,
                                           HorizontalScratch& scratch, const NeighborWork& work,
                                           std::uint32_t width, std::uint32_t height) {
  RequireKernelParams(work.params, "VulkanNeighborOps::DispatchHorizontal");
  auto&       workspace = device.Workspace();
  auto&       backend   = workspace.Device();
  const auto& blur      = RequireScratch(scratch, width, height);
  const auto  source    = VulkanBindScene(device, src);
  RequireSize(source, width, height, "source");

  // The vertical pass reads the same parameter buffer.
  const auto&                params = UploadParams(device, work);

  kernels::BlurPushConstants push;
  push.params                                    = params.DeviceAddress();
  push.source                                    = source.buffer;
  push.width                                     = width;
  push.height                                    = height;
  const std::array<VulkanImageBinding, 2> images = {
      VulkanImageBinding{kernels::kSourceBinding, VulkanSceneImageBinding(backend, source)},
      VulkanImageBinding{kernels::kBlurBinding, &blur}};
  RecordKernelDispatch(backend, device.CommandContext(), kernels::BlurDescriptor(), images,
                       PushConstantBytes(push),
                       WorkgroupsCovering(width, height, kernels::kGroupSize, kernels::kGroupSize));
}

void VulkanNeighborOps::DispatchVerticalApply(
    VulkanRenderDevice& device, const FrameSceneBinding& src, HorizontalScratch& scratch,
    const FrameSceneBinding& dst, const FrameSceneBinding& original, const LutBinding&,
    const NeighborWork& work, float mix, const GraphValueId* mask_id, std::uint32_t width,
    std::uint32_t height) {
  RequireKernelParams(work.params, "VulkanNeighborOps::DispatchVerticalApply");
  auto&       workspace   = device.Workspace();
  auto&       backend     = workspace.Device();
  const auto& blur        = RequireScratch(scratch, width, height);
  const auto  source      = VulkanBindScene(device, src);
  const auto  destination = VulkanBindScene(device, dst);
  RequireSize(source, width, height, "source");
  RequireSize(destination, width, height, "destination");
  const auto* params = workspace.Values().Find(VulkanNeighborParamsValueId(work));
  if (params == nullptr) {
    Fail("the vertical pass runs without the horizontal pass of its work");
  }

  kernels::ApplyPushConstants push;
  push.params                                = params->DeviceAddress();
  push.source                                = source.buffer;
  push.destination                           = destination.buffer;
  push.width                                 = width;
  push.height                                = height;
  push.grade_mix                             = mix;

  const VulkanBackend::Texture2D* mix_image  = &backend.DummyStorageImage(TextureFormat::Rgba32f);
  const VulkanBackend::Texture2D* mask_image = &backend.DummyStorageImage(TextureFormat::R8);
  // The OpenCL rule (EnqueueOpenClNeighborVerticalScene): a full mix without a mask is no mix.
  if (mix != 1.0F || mask_id != nullptr) {
    const auto mix_source = VulkanBindScene(device, original);
    RequireSize(mix_source, width, height, "mix source");
    push.apply_mix  = 1;
    push.mix_source = mix_source.buffer;
    mix_image       = VulkanSceneImageBinding(backend, mix_source);
    if (mask_id != nullptr) {
      mask_image    = &VulkanRequireSceneMask(device, *mask_id, width, height, kErrorPrefix);
      push.has_mask = 1;
    }
  }

  const std::array<VulkanImageBinding, 5> images = {
      VulkanImageBinding{kernels::kSourceBinding, VulkanSceneImageBinding(backend, source)},
      VulkanImageBinding{kernels::kBlurBinding, &blur},
      VulkanImageBinding{kernels::kDestinationBinding,
                         VulkanSceneImageBinding(backend, destination)},
      VulkanImageBinding{kernels::kMixSourceBinding, mix_image},
      VulkanImageBinding{kernels::kMaskBinding, mask_image}};
  RecordKernelDispatch(backend, device.CommandContext(), kernels::ApplyDescriptor(), images,
                       PushConstantBytes(push),
                       WorkgroupsCovering(width, height, kernels::kGroupSize, kernels::kGroupSize));
}

void VulkanNeighborOps::ExecuteSharpen(VulkanRenderDevice& device, const FrameSceneBinding& src,
                                       const FrameSceneBinding& dst,
                                       const FrameSceneBinding& original, const NeighborWork& work,
                                       float mix, const GraphValueId* mask_id, std::uint32_t width,
                                       std::uint32_t height) {
  namespace sharpen = vulkan::sharpen_kernels;
  RequireSharpenParams(work.params);
  auto&      workspace   = device.Workspace();
  auto&      backend     = workspace.Device();
  const auto source      = VulkanBindScene(device, src);
  const auto destination = VulkanBindScene(device, dst);
  RequireSize(source, width, height, "source");
  RequireSize(destination, width, height, "destination");
  const auto& params = UploadParams(device, work);

  // The horizontal result lives until the next transient reset (each Grade, plan_executor.hpp).
  const auto  bytes  = static_cast<std::size_t>(width) * height * sharpen::kRowBytes;
  void*       rows   = workspace.TransientBuffers().Allocate(bytes);
  if (rows == nullptr) {
    Fail("the Sharpen row allocation failed");
  }
  const auto rows_address = static_cast<VkDeviceAddress>(reinterpret_cast<std::uintptr_t>(rows));

  sharpen::BlurPushConstants blur;
  blur.params                                         = params.DeviceAddress();
  blur.source                                         = source.buffer;
  blur.horizontal                                     = rows_address;
  blur.width                                          = width;
  blur.height                                         = height;
  const std::array<VulkanImageBinding, 1> blur_images = {
      VulkanImageBinding{sharpen::kSourceBinding, VulkanSceneImageBinding(backend, source)}};
  RecordKernelDispatch(
      backend, device.CommandContext(), sharpen::BlurDescriptor(), blur_images,
      PushConstantBytes(blur),
      VulkanWorkgroupCount{(width + sharpen::kRowGroup - 1) / sharpen::kRowGroup, height, 1});

  sharpen::ApplyPushConstants apply;
  apply.params                               = params.DeviceAddress();
  apply.source                               = source.buffer;
  apply.horizontal                           = rows_address;
  apply.destination                          = destination.buffer;
  apply.width                                = width;
  apply.height                               = height;
  apply.grade_mix                            = mix;
  const VulkanBackend::Texture2D* mix_image  = &backend.DummyStorageImage(TextureFormat::Rgba32f);
  const VulkanBackend::Texture2D* mask_image = &backend.DummyStorageImage(TextureFormat::R8);
  // A full mix without a mask is no mix, as for the other neighborhood kernels.
  if (mix != 1.0F || mask_id != nullptr) {
    const auto mix_source = VulkanBindScene(device, original);
    RequireSize(mix_source, width, height, "mix source");
    apply.apply_mix  = 1;
    apply.mix_source = mix_source.buffer;
    mix_image        = VulkanSceneImageBinding(backend, mix_source);
    if (mask_id != nullptr) {
      mask_image     = &VulkanRequireSceneMask(device, *mask_id, width, height, kErrorPrefix);
      apply.has_mask = 1;
    }
  }
  const std::array<VulkanImageBinding, 4> apply_images = {
      VulkanImageBinding{sharpen::kSourceBinding, VulkanSceneImageBinding(backend, source)},
      VulkanImageBinding{sharpen::kDestinationBinding,
                         VulkanSceneImageBinding(backend, destination)},
      VulkanImageBinding{sharpen::kMixSourceBinding, mix_image},
      VulkanImageBinding{sharpen::kMaskBinding, mask_image}};
  RecordKernelDispatch(backend, device.CommandContext(), sharpen::ApplyDescriptor(), apply_images,
                       PushConstantBytes(apply),
                       WorkgroupsCovering(width, height, sharpen::kTileEdge, sharpen::kTileEdge));
}

void VulkanNeighborOps::ExecuteClarity(VulkanRenderDevice& device, const FrameSceneBinding& src,
                                       const FrameSceneBinding& dst,
                                       const FrameSceneBinding& original, const NeighborWork& work,
                                       float mix, const GraphValueId* mask_id, std::uint32_t width,
                                       std::uint32_t height) {
  namespace clarity = vulkan::clarity_kernels;
  // Throws std::invalid_argument for another behavior or an invalid scale, before a command.
  const auto plan   = MakeClarityPyramidPlan(work.params);
  if (width == 0 || height == 0) {
    Fail("the Clarity image is empty");
  }
  auto&      workspace   = device.Workspace();
  auto&      backend     = workspace.Device();
  auto&      arena       = workspace.TransientBuffers();
  const auto mark        = arena.CaptureMark();
  const auto source      = VulkanBindScene(device, src);
  const auto destination = VulkanBindScene(device, dst);
  RequireSize(source, width, height, "source");
  RequireSize(destination, width, height, "destination");
  ClarityRecorder recorder(device);

  const int       band        = plan.band_level;
  const int       levels      = plan.level_count;
  const auto      level_plane = [&](int level) {
    return recorder.Allocate(ClarityLevelExtent(width, level), ClarityLevelExtent(height, level));
  };

  // The signal and its Gaussian pyramid up to the upper band level.
  std::array<ClarityPlane, kClarityMaxBandLevel + 3> guide{};
  guide[0] = level_plane(0);
  // One min/max pair for the image and one per 16 x 16 group of the band guide.
  constexpr auto     group   = clarity::kGroupSize;
  const auto         columns = (ClarityLevelExtent(width, band) + group - 1U) / group;
  const auto         rows    = (ClarityLevelExtent(height, band) + group - 1U) / group;
  const ClarityPlane range   = recorder.Allocate(2, 1 + columns * rows);
  {
    clarity::SignalPushConstants push;
    push.source                                    = source.buffer;
    push.output                                    = guide[0].address;
    push.range                                     = range.address;
    push.width                                     = width;
    push.height                                    = height;
    push.signal                                    = work.params.signal;
    const std::array<VulkanImageBinding, 1> images = {
        VulkanImageBinding{clarity::kSourceBinding, VulkanSceneImageBinding(backend, source)}};
    static const auto kKernel = clarity::SignalDescriptor();
    recorder.Dispatch(kKernel, images, push, guide[0].width, guide[0].height);
  }
  for (int level = 1; level <= band + 1; ++level) {
    guide[level] = level_plane(level);
    recorder.Down(guide[level - 1], guide[level]);
  }
  {
    clarity::RangePushConstants push;
    push.guide_upper          = guide[band + 1].address;
    push.guide                = guide[band].address;
    push.range                = range.address;
    push.width                = guide[band].width;
    push.height               = guide[band].height;
    static const auto kKernel = clarity::RangeDescriptor();
    recorder.Dispatch(kKernel, {}, push, push.width, push.height);
  }

  // The remap pyramids of one pass of four reference values, levels 2 to band + 2 (and level 1
  // when a band level reads it), rebuilt for each pass, and the corrections of the two band
  // levels. clarity_remap_down reads the signal once for the four values and writes level 2
  // directly; level 1 stays in shared memory unless the band reads it.
  std::array<ClarityPlane, kClarityMaxBandLevel + 3> remap{};
  for (int level = band <= 1 ? 1 : 2; level < levels; ++level) {
    // Only band 0 expands level 1. For band 1 the four reference weights are known
    // at the write position, so one float stores the interpolated fine term.
    const auto channels = level == 1 && band == 1 ? 1 : kClaritySamplesPerPass;
    remap[level]        = recorder.Allocate(ClarityLevelExtent(width, level),
                                            ClarityLevelExtent(height, level), channels);
  }
  const std::array<ClarityPlane, 2> correction       = {level_plane(band), level_plane(band + 1)};
  const float                       inv_two_sigma_sq = 0.5F / (plan.sigma_r * plan.sigma_r);
  const float       inv_two_width_sq = 0.5F / (plan.midtone_width * plan.midtone_width);
  static const auto kRemapDown       = clarity::RemapDownDescriptor();
  static const auto kAccumulate      = clarity::AccumulateDescriptor();
  const int                         pass_count       = plan.sample_count / kClaritySamplesPerPass;
  for (int pass = 0; pass < pass_count; ++pass) {
    const float gamma =
        plan.gamma_first + plan.gamma_step * static_cast<float>(pass * kClaritySamplesPerPass);
    // A pass that no texel of the band reads does nothing in any of its kernels.
    const std::uint32_t ends =
        (pass == 0 ? clarity::kFirstPass : 0U) | (pass + 1 == pass_count ? clarity::kLastPass : 0U);
    {
      clarity::RemapDownPushConstants push;
      push.source           = guide[0].address;
      push.output           = remap[2].address;
      push.output_level1    = remap[1].address;
      push.guide_level1     = guide[1].address;
      push.range            = range.address;
      push.flags            = ends;
      push.band_level       = static_cast<std::uint32_t>(band);
      push.src_width        = guide[0].width;
      push.src_height       = guide[0].height;
      push.level1_width     = static_cast<std::int32_t>(ClarityLevelExtent(width, 1));
      push.level1_height    = static_cast<std::int32_t>(ClarityLevelExtent(height, 1));
      push.dst_width        = remap[2].width;
      push.dst_height       = remap[2].height;
      push.gamma            = gamma;
      push.gamma_step       = plan.gamma_step;
      push.gain             = plan.gain;
      push.inv_two_sigma_sq = inv_two_sigma_sq;
      RecordKernelDispatch(
          backend, device.CommandContext(), kRemapDown, {}, PushConstantBytes(push),
          WorkgroupsCovering(static_cast<std::uint32_t>(push.dst_width),
                             static_cast<std::uint32_t>(push.dst_height),
                             clarity::kRemapDownOutputTile, clarity::kRemapDownOutputTile));
    }
    for (int level = 3; level < levels; ++level) {
      recorder.Down4(remap[level - 1], remap[level], range.address, gamma, plan.gamma_step, ends);
    }
    clarity::AccumulatePushConstants push;
    // At level 0 the kernel remaps the signal itself.
    push.fine               = band == 0 ? 0 : remap[band].address;
    push.middle             = remap[band + 1].address;
    push.coarse             = remap[band + 2].address;
    push.guide              = guide[band].address;
    push.guide_upper        = guide[band + 1].address;
    push.output             = correction[0].address;
    push.output_upper       = correction[1].address;
    push.range              = range.address;
    push.width              = correction[0].width;
    push.height             = correction[0].height;
    push.gamma              = gamma;
    push.gamma_step         = plan.gamma_step;
    push.gain               = plan.gain;
    push.inv_two_sigma_sq   = inv_two_sigma_sq;
    push.level_weight       = plan.level_weights[0];
    push.level_weight_upper = plan.level_weights[1];
    push.midtone_emphasis   = plan.midtone_emphasis;
    push.midtone_center     = plan.midtone_center;
    push.inv_two_width_sq   = inv_two_width_sq;
    push.black_fade_low     = plan.black_fade_low;
    push.black_fade_high    = plan.black_fade_high;
    push.flags              = ends | (pass == 0 ? clarity::kAssign : 0U) |
                 (plan.black_fade ? clarity::kBlackFade : 0U) |
                 (band == 1 ? clarity::kInterpolatedFine : 0U);
    recorder.Dispatch(kAccumulate, {}, push, push.width, push.height);
  }

  // The correction of the band joins at the band level and expands down to level 1; the apply
  // kernel expands level 1 at each pixel. A band at level 0 joins in the apply kernel.
  clarity::ApplyPushConstants apply;
  if (band == 0) {
    apply.fine          = correction[0].address;
    apply.coarse        = correction[1].address;
    apply.coarse_width  = correction[1].width;
    apply.coarse_height = correction[1].height;
  } else {
    // The source signal and its guide levels have no readers after the last accumulation.
    ClarityPlane joined = guide[band];
    recorder.Collapse(correction[0], correction[1], joined);
    for (int level = band - 1; level >= 1; --level) {
      ClarityPlane finer = guide[level];
      recorder.Expand(joined, finer);
      joined = finer;
    }
    apply.coarse        = joined.address;
    apply.coarse_width  = joined.width;
    apply.coarse_height = joined.height;
  }
  apply.source                               = source.buffer;
  apply.destination                          = destination.buffer;
  apply.width                                = width;
  apply.height                               = height;
  apply.signal                               = work.params.signal;
  apply.grade_mix                            = mix;
  const VulkanBackend::Texture2D* mix_image  = &backend.DummyStorageImage(TextureFormat::Rgba32f);
  const VulkanBackend::Texture2D* mask_image = &backend.DummyStorageImage(TextureFormat::R8);
  // A full mix without a mask is no mix, as for the other neighborhood kernels.
  if (mix != 1.0F || mask_id != nullptr) {
    const auto mix_source = VulkanBindScene(device, original);
    RequireSize(mix_source, width, height, "mix source");
    apply.apply_mix  = 1;
    apply.mix_source = mix_source.buffer;
    mix_image        = VulkanSceneImageBinding(backend, mix_source);
    if (mask_id != nullptr) {
      mask_image     = &VulkanRequireSceneMask(device, *mask_id, width, height, kErrorPrefix);
      apply.has_mask = 1;
    }
  }
  const std::array<VulkanImageBinding, 4> apply_images = {
      VulkanImageBinding{clarity::kSourceBinding, VulkanSceneImageBinding(backend, source)},
      VulkanImageBinding{clarity::kDestinationBinding,
                         VulkanSceneImageBinding(backend, destination)},
      VulkanImageBinding{clarity::kMixSourceBinding, mix_image},
      VulkanImageBinding{clarity::kMaskBinding, mask_image}};
  static const auto kApply = clarity::ApplyDescriptor();
  recorder.Dispatch(kApply, apply_images, apply, static_cast<std::int32_t>(width),
                    static_cast<std::int32_t>(height));

  // The planes are free after the apply kernel, so Grade Sharpen reuses their memory. A packed
  // arena only rewinds: every recorded dispatch waits for the writes before it. An exact arena
  // frees the slabs, so the recorded work is finished first.
  if (arena.allocation_policy() == TransientAllocationPolicy::SessionPacked) {
    arena.RewindToMark(mark);
  } else {
    backend.SynchronizeRecordedWork(device.CommandContext());
    arena.ReleaseSlabsAfterMark(mark);
  }
}

}  // namespace alcedo

#endif  // HAVE_VULKAN
