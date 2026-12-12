//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#ifdef HAVE_VULKAN

#include "edit/runtime/vulkan/vulkan_neighbor_dispatch.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <string>

#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/vulkan/vulkan_kernel_dispatch.hpp"
#include "edit/runtime/vulkan/vulkan_scene_view.hpp"
#include "vulkan/vulkan_primary_grade_neighbor_kernels.hpp"
#include "vulkan/vulkan_sharpen_kernels.hpp"

namespace alcedo {
namespace {

namespace kernels                  = vulkan::primary_grade_neighbor_kernels;

constexpr const char* kErrorPrefix = "Vulkan neighborhood";

[[noreturn]] void     Fail(const std::string& message) {
  throw std::runtime_error(std::string(kErrorPrefix) + ": " + message);
}

/// The checks of @p params that come before a command: the behavior, the vertical radius that the
/// workgroup tile holds, and the Gaussian taps inside that radius.
void RequireKernelParams(const GradeNeighborParams& params, const char* caller) {
  RequireVulkanNeighborhoodKernelBehavior(params, caller);
  const auto radius = NeighborhoodVerticalRadius(params);
  if (radius > kernels::kMaxRadius) {
    throw std::invalid_argument(std::string(caller) + ": the vertical radius " +
                                std::to_string(radius) + " is above " +
                                std::to_string(kernels::kMaxRadius));
  }
  const bool halation =
      static_cast<AdjustmentBehavior>(params.behavior) == AdjustmentBehavior::Halation;
  if (!halation &&
      (params.tap_count > kGradeNeighborMaxTapCount || params.tap_count > params.radius + 1U)) {
    throw std::invalid_argument(std::string(caller) + ": " + std::to_string(params.tap_count) +
                                " Gaussian taps for the radius " + std::to_string(params.radius));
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
  if (behavior != AdjustmentBehavior::Clarity && behavior != AdjustmentBehavior::Halation) {
    throw std::invalid_argument(std::string(caller) + ": behavior " +
                                std::to_string(params.behavior) + " is not Clarity or Halation");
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

}  // namespace alcedo

#endif  // HAVE_VULKAN
