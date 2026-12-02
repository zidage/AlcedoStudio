//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The Vulkan pairing of the editor viewport on Windows (#1036, phase VK18; the macOS form of
// phase VK24 is vulkan_metal_lease_adapter.cpp). The volk headers come first: QRhi includes the
// Vulkan headers with VK_NO_PROTOTYPES as volk needs.
#ifdef HAVE_VULKAN
#include "vulkan/vulkan_context.hpp"
#include "vulkan/vulkan_present_target.hpp"
#include "vulkan/vulkan_result.hpp"
#include "vulkan/vulkan_shared_frame_image.hpp"
#endif

#include <QtGui/rhi/qrhi.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <memory>
#include <string>
#include <vector>

#include "ui/editor_rhi/lease_target_adapters.hpp"
#include "ui/editor_rhi/native_resource_counters.hpp"
#include "utils/diagnostics/app_logging.hpp"
#include "utils/diagnostics/preview_performance.hpp"

namespace alcedo::editor_rhi {

#if defined(HAVE_VULKAN) && !defined(__APPLE__)
namespace {

/// The longest host wait of a producer for the QRhi frames that sample a target.
constexpr std::uint64_t kReuseWaitNanoseconds = 5'000'000'000ULL;

/**
 * @brief One target of the adapter. The base is the pipeline side that the producer writes
 * (`FrameWriteMapping::image_array`); the rest belongs to the render thread, except
 * @ref reuse_after_frame and the semaphore fields, which `VulkanProducerWaitReusable` reads.
 */
struct VulkanTarget : vulkan::VulkanPresentTarget {
  vulkan::VulkanSharedFrameImage      frame{};
  /// The ownership acquire of the display image, recorded once (simultaneous use).
  VkCommandBuffer                     acquire           = VK_NULL_HANDLE;
  VkDevice                            display_device    = VK_NULL_HANDLE;
  const VolkDeviceTable*              display_functions = nullptr;
  /// The frame semaphore of the adapter (timeline, display device).
  VkSemaphore                         display_frames    = VK_NULL_HANDLE;
  /// The producer writes the image only after the semaphore has this value: the last QRhi frame
  /// that was submitted when the renderer released the target. 0: no wait.
  std::atomic<std::uint64_t>          reuse_after_frame{0};
  /// The QRhi textures of the renderer that import the display image (render thread). A retired
  /// target stays while one remains: Vulkan has no reference count that keeps the image alive
  /// for a QRhi texture, as Direct3D 11 has for a shared texture.
  int                                 imports = 0;
  std::shared_ptr<LeaseLifetimeToken> lifetime_token;
};

auto DisplayHandle(const VulkanTarget& target) -> std::uintptr_t {
  return reinterpret_cast<std::uintptr_t>(target.frame.display_image);
}

auto FullImageRange() -> VkImageSubresourceRange { return {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; }

}  // namespace

struct VulkanLeaseAdapter::State {
  struct Retired {
    std::unique_ptr<VulkanTarget> target;
    /// Destroyed when the frame semaphore reaches this value (every frame that can use it).
    std::uint64_t                 after_frame = 0;
  };

  vulkan::VulkanContext*                     context     = nullptr;
  const VolkDeviceTable*                     functions   = nullptr;
  VkDevice                                   device      = VK_NULL_HANDLE;
  VkQueue                                    queue       = VK_NULL_HANDLE;
  std::uint32_t                              family      = 0;
  VkCommandPool                              pool        = VK_NULL_HANDLE;
  VkSemaphore                                frames      = VK_NULL_HANDLE;
  VkFence                                    fence       = VK_NULL_HANDLE;
  /// The value of the last frame signal on the display queue.
  std::uint64_t                              frame_value = 0;
  std::vector<std::unique_ptr<VulkanTarget>> targets;
  std::vector<Retired>                       retired;

  ~State() {
    if (device == VK_NULL_HANDLE) {
      return;
    }
    // Every submission of this adapter and every QRhi frame that sampled a target completes
    // first. The render thread owns the display queue, so the wait cannot race a submission.
    // After the wait the frame semaphore holds frame_value, and every release stamp is at most
    // frame_value, so no producer wait can block on a value that never comes.
    (void)functions->vkQueueWaitIdle(queue);
    for (auto& entry : retired) {
      DestroyTarget(*entry.target);
    }
    for (auto& target : targets) {
      DestroyTarget(*target);
    }
    if (fence != VK_NULL_HANDLE) {
      functions->vkDestroyFence(device, fence, nullptr);
    }
    if (frames != VK_NULL_HANDLE) {
      functions->vkDestroySemaphore(device, frames, nullptr);
    }
    if (pool != VK_NULL_HANDLE) {
      functions->vkDestroyCommandPool(device, pool, nullptr);
    }
  }

  void Initialize() {
    context = &vulkan::VulkanContext::Instance();
    if (!context->HasDisplayDevice()) {
      throw std::runtime_error("the Vulkan context has no display device");
    }
    functions = &context->DisplayDeviceFunctions();
    device    = context->DisplayQueue().device;
    queue     = context->DisplayQueue().queue;
    family    = context->DisplayQueue().family_index;

    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.queueFamilyIndex = family;
    vulkan::ThrowIfVulkanError(functions->vkCreateCommandPool(device, &pool_info, nullptr, &pool),
                               "vkCreateCommandPool (display device)");
    VkSemaphoreTypeCreateInfo type_info{};
    type_info.sType         = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    type_info.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    type_info.initialValue  = 0;
    VkSemaphoreCreateInfo semaphore_info{};
    semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    semaphore_info.pNext = &type_info;
    vulkan::ThrowIfVulkanError(
        functions->vkCreateSemaphore(device, &semaphore_info, nullptr, &frames),
        "vkCreateSemaphore (display frames)");
    VkFenceCreateInfo fence_info{};
    fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    vulkan::ThrowIfVulkanError(functions->vkCreateFence(device, &fence_info, nullptr, &fence),
                               "vkCreateFence (display device)");
  }

  void DestroyTarget(VulkanTarget& target) noexcept {
    if (target.acquire != VK_NULL_HANDLE) {
      functions->vkFreeCommandBuffers(device, pool, 1, &target.acquire);
      target.acquire = VK_NULL_HANDLE;
    }
    if (target.frame.pipeline_image != VK_NULL_HANDLE) {
      vulkan::DestroyVulkanSharedFrameImage(*context, target.frame);
      NativeResourceCounters::Instance().OnDestroySharedTexture();
    }
  }

  void DestroyCompletedRetired() noexcept {
    if (retired.empty()) {
      return;
    }
    std::uint64_t completed = 0;
    if (functions->vkGetSemaphoreCounterValue(device, frames, &completed) != VK_SUCCESS) {
      return;
    }
    std::erase_if(retired, [&](Retired& entry) {
      if (entry.target->imports > 0 || entry.after_frame > completed) {
        return false;
      }
      DestroyTarget(*entry.target);
      return true;
    });
  }

  auto Find(std::uintptr_t native_handle) -> VulkanTarget* {
    const auto it = std::find_if(targets.begin(), targets.end(), [&](const auto& target) {
      return DisplayHandle(*target) == native_handle;
    });
    return it == targets.end() ? nullptr : it->get();
  }

  auto FindRetired(std::uintptr_t native_handle) -> Retired* {
    const auto it = std::find_if(retired.begin(), retired.end(), [&](const Retired& entry) {
      return DisplayHandle(*entry.target) == native_handle;
    });
    return it == retired.end() ? nullptr : &*it;
  }

  /// One image barrier of the display image in @p command_buffer.
  void RecordDisplayBarrier(VkCommandBuffer command_buffer, VkImage image, VkImageLayout old_layout,
                            std::uint32_t src_family, std::uint32_t dst_family) const {
    VkImageMemoryBarrier2 barrier{};
    barrier.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier.srcStageMask        = VK_PIPELINE_STAGE_2_NONE;
    barrier.srcAccessMask       = VK_ACCESS_2_NONE;
    barrier.dstStageMask        = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.dstAccessMask       = VK_ACCESS_2_MEMORY_READ_BIT;
    barrier.oldLayout           = old_layout;
    barrier.newLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcQueueFamilyIndex = src_family;
    barrier.dstQueueFamilyIndex = dst_family;
    barrier.image               = image;
    barrier.subresourceRange    = FullImageRange();
    VkDependencyInfo dependency{};
    dependency.sType                   = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers    = &barrier;
    functions->vkCmdPipelineBarrier2(command_buffer, &dependency);
  }

  auto AllocateCommandBuffer() -> VkCommandBuffer {
    VkCommandBufferAllocateInfo allocate{};
    allocate.sType                 = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocate.commandPool           = pool;
    allocate.level                 = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount    = 1;
    VkCommandBuffer command_buffer = VK_NULL_HANDLE;
    vulkan::ThrowIfVulkanError(
        functions->vkAllocateCommandBuffers(device, &allocate, &command_buffer),
        "vkAllocateCommandBuffers (display device)");
    return command_buffer;
  }

  void Submit(VkCommandBuffer command_buffer, VkFence submit_fence) {
    VkCommandBufferSubmitInfo command_info{};
    command_info.sType         = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    command_info.commandBuffer = command_buffer;
    VkSubmitInfo2 submit{};
    submit.sType                  = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos    = &command_info;
    vulkan::ThrowIfVulkanError(functions->vkQueueSubmit2(queue, 1, &submit, submit_fence),
                               "vkQueueSubmit2 (display queue)");
  }

  /// Moves the new display image to SHADER_READ_ONLY_OPTIMAL and waits, so the producer may write
  /// at once and the first acquire names the layout of the image.
  void InitializeLayout(const VulkanTarget& target) {
    VkCommandBuffer command_buffer = AllocateCommandBuffer();
    try {
      VkCommandBufferBeginInfo begin{};
      begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      vulkan::ThrowIfVulkanError(functions->vkBeginCommandBuffer(command_buffer, &begin),
                                 "vkBeginCommandBuffer (display layout)");
      RecordDisplayBarrier(command_buffer, target.frame.display_image, VK_IMAGE_LAYOUT_UNDEFINED,
                           VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
      vulkan::ThrowIfVulkanError(functions->vkEndCommandBuffer(command_buffer),
                                 "vkEndCommandBuffer (display layout)");
      Submit(command_buffer, fence);
      vulkan::ThrowIfVulkanError(
          functions->vkWaitForFences(device, 1, &fence, VK_TRUE, kReuseWaitNanoseconds),
          "vkWaitForFences (display layout)");
      vulkan::ThrowIfVulkanError(functions->vkResetFences(device, 1, &fence),
                                 "vkResetFences (display layout)");
    } catch (...) {
      functions->vkFreeCommandBuffers(device, pool, 1, &command_buffer);
      throw;
    }
    functions->vkFreeCommandBuffers(device, pool, 1, &command_buffer);
  }

  /// Records the ownership acquire of @p target once; it is submitted for each import.
  void RecordAcquire(VulkanTarget& target) {
    target.acquire = AllocateCommandBuffer();
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    // Two imports of one target can be on the queue at once (a frame and its successor).
    begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
    vulkan::ThrowIfVulkanError(functions->vkBeginCommandBuffer(target.acquire, &begin),
                               "vkBeginCommandBuffer (display acquire)");
    RecordDisplayBarrier(target.acquire, target.frame.display_image,
                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_EXTERNAL,
                         family);
    vulkan::ThrowIfVulkanError(functions->vkEndCommandBuffer(target.acquire),
                               "vkEndCommandBuffer (display acquire)");
  }
};

VulkanLeaseAdapter::VulkanLeaseAdapter()  = default;

VulkanLeaseAdapter::~VulkanLeaseAdapter() = default;

auto VulkanLeaseAdapter::CreateTarget(QRhi* rhi, const QSize& size, TargetGeneration generation,
                                      LeaseFrameLayer layer) -> std::optional<WritableTargetLease> {
  if (rhi == nullptr || rhi->backend() != QRhi::Vulkan || !size.isValid() || size.width() <= 0 ||
      size.height() <= 0) {
    last_error_ = "Vulkan lease target requires a Vulkan QRhi and a positive size";
    return std::nullopt;
  }
  try {
    if (!state_) {
      auto state = std::make_unique<State>();
      state->Initialize();
      state_ = std::move(state);
    }
    const auto* native = static_cast<const QRhiVulkanNativeHandles*>(rhi->nativeHandles());
    if (native == nullptr || native->dev != state_->device) {
      last_error_ =
          "the Vulkan QRhi does not use the display device of the Vulkan context (decision B5)";
      return std::nullopt;
    }
    state_->DestroyCompletedRetired();

    auto target   = std::make_unique<VulkanTarget>();
    target->frame = vulkan::CreateVulkanSharedFrameImage(*state_->context,
                                                         static_cast<std::uint32_t>(size.width()),
                                                         static_cast<std::uint32_t>(size.height()));
    NativeResourceCounters::Instance().OnCreateSharedTexture();
    target->image             = target->frame.pipeline_image;
    target->width             = target->frame.width;
    target->height            = target->frame.height;
    target->display_device    = state_->device;
    target->display_functions = state_->functions;
    target->display_frames    = state_->frames;
    target->lifetime_token    = std::make_shared<LeaseLifetimeToken>();
    try {
      state_->InitializeLayout(*target);
      state_->RecordAcquire(*target);
    } catch (...) {
      state_->DestroyTarget(*target);
      throw;
    }
    state_->targets.push_back(std::move(target));
    const auto&         created = *state_->targets.back();

    WritableTargetLease lease;
    lease.backend       = EditorBackend::Vulkan;
    lease.handle_kind   = LeaseNativeHandleKind::VulkanImage;
    lease.writable_kind = LeaseWritableResourceKind::VulkanImage;
    lease.pixel_format  = LeasePixelFormat::Rgba32f;
    lease.dimensions    = {size.width(), size.height()};
    lease.generation    = generation;
    lease.layer         = layer;
    lease.native_handle = DisplayHandle(created);
    lease.writable_resource =
        reinterpret_cast<std::uintptr_t>(static_cast<const vulkan::VulkanPresentTarget*>(&created));
    lease.lifetime_token = created.lifetime_token;
    last_error_.clear();
    return lease;
  } catch (const std::exception& error) {
    last_error_ = std::string("Vulkan lease target creation failed: ") + error.what();
    return std::nullopt;
  }
}

void VulkanLeaseAdapter::DestroyTarget(const WritableTargetLease& lease) {
  if (!state_ || lease.native_handle == 0) {
    return;
  }
  const auto it = std::find_if(
      state_->targets.begin(), state_->targets.end(),
      [&](const auto& target) { return DisplayHandle(*target) == lease.native_handle; });
  if (it == state_->targets.end()) {
    return;
  }
  // The current QRhi frame (frame_value + 1) can still sample the image or hold its acquire.
  state_->retired.push_back(State::Retired{std::move(*it), state_->frame_value + 1});
  state_->targets.erase(it);
  state_->DestroyCompletedRetired();
}

auto VulkanLeaseAdapter::ImportedNativeLayout() const -> int {
  return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

auto VulkanLeaseAdapter::NoteRendererImport(std::uintptr_t native_handle) -> bool {
  auto* target = state_ ? state_->Find(native_handle) : nullptr;
  if (target == nullptr) {
    last_error_ = "Vulkan import of an unknown target";
    return false;
  }
  try {
    // Queue order puts the acquire before the QRhi frame that samples the image.
    state_->Submit(target->acquire, VK_NULL_HANDLE);
  } catch (const std::exception& error) {
    last_error_ = std::string("Vulkan acquire of a frame image failed: ") + error.what();
    return false;
  }
  ++target->imports;
  return true;
}

void VulkanLeaseAdapter::NoteRendererRelease(std::uintptr_t native_handle) {
  if (!state_) {
    return;
  }
  // Releases happen before the sampling of the current frame (EditorViewportRenderer), so the
  // frames that sampled the target are the submitted ones.
  if (auto* target = state_->Find(native_handle)) {
    target->imports = std::max(target->imports - 1, 0);
    target->reuse_after_frame.store(state_->frame_value, std::memory_order_release);
    return;
  }
  if (auto* entry = state_->FindRetired(native_handle)) {
    // A renderer invalidation retired the target while a layer still displayed it.
    entry->target->imports = std::max(entry->target->imports - 1, 0);
    entry->after_frame     = std::max(entry->after_frame, state_->frame_value);
    state_->DestroyCompletedRetired();
  }
}

void VulkanLeaseAdapter::NoteRendererFrameSubmitted() {
  if (!state_ || (state_->targets.empty() && state_->retired.empty())) {
    return;
  }
  VkSemaphoreSubmitInfo signal{};
  signal.sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
  signal.semaphore = state_->frames;
  signal.value     = state_->frame_value + 1;
  signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  VkSubmitInfo2 submit{};
  submit.sType                    = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
  submit.signalSemaphoreInfoCount = 1;
  submit.pSignalSemaphoreInfos    = &signal;
  const VkResult result =
      state_->functions->vkQueueSubmit2(state_->queue, 1, &submit, VK_NULL_HANDLE);
  if (result != VK_SUCCESS) {
    // The value does not advance: a producer that waits for it reports the failure after
    // kReuseWaitNanoseconds instead of writing an image that a frame still samples.
    qCWarning(alcedo::diag::editorPresentLog, "[EditorPresent] Vulkan frame signal failed: %s",
              vulkan::VulkanResultName(result).data());
    return;
  }
  ++state_->frame_value;
  state_->DestroyCompletedRetired();
}

auto VulkanProducerWaitReusable(std::uintptr_t writable_resource) -> bool {
  if (writable_resource == 0) {
    return false;
  }
  const auto* target = static_cast<const VulkanTarget*>(
      reinterpret_cast<const vulkan::VulkanPresentTarget*>(writable_resource));
  const std::uint64_t value = target->reuse_after_frame.load(std::memory_order_acquire);
  if (value == 0) {
    return true;
  }
  VkSemaphoreWaitInfo wait{};
  wait.sType            = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
  wait.semaphoreCount   = 1;
  wait.pSemaphores      = &target->display_frames;
  wait.pValues          = &value;
  using diag::PreviewPerformance;
  const auto request =
      diag::PreviewPerformanceEnabled() ? PreviewPerformance::CurrentRequestId() : 0;
  const auto     start  = request != 0 ? PreviewPerformance::NowNs() : 0;
  const VkResult result = target->display_functions->vkWaitSemaphores(target->display_device, &wait,
                                                                      kReuseWaitNanoseconds);
  if (request != 0) {
    qCDebug(diag::editorPresentLog,
            "vulkan.preview_reuse request=%llu display_frame=%llu wait_ms=%.4f",
            static_cast<unsigned long long>(request), static_cast<unsigned long long>(value),
            (PreviewPerformance::NowNs() - start) * 1.0e-6);
  }
  if (result != VK_SUCCESS) {
    qCWarning(alcedo::diag::editorPresentLog,
              "[EditorPresent] Vulkan frame image is still sampled by display frame %llu: %s",
              static_cast<unsigned long long>(value), vulkan::VulkanResultName(result).data());
    return false;
  }
  return true;
}

auto VulkanProducerWritableIdle(std::uintptr_t writable_resource) -> bool {
  if (writable_resource == 0) {
    return true;
  }
  const auto* target = static_cast<const VulkanTarget*>(
      reinterpret_cast<const vulkan::VulkanPresentTarget*>(writable_resource));
  const std::uint64_t value = target->reuse_after_frame.load(std::memory_order_acquire);
  if (value == 0) {
    return true;
  }
  std::uint64_t completed = 0;
  // A failed query reads as busy: the write then takes the wait, which reports the failure.
  return target->display_functions->vkGetSemaphoreCounterValue(
             target->display_device, target->display_frames, &completed) == VK_SUCCESS &&
         completed >= value;
}

#elif !(defined(HAVE_VULKAN) && defined(__APPLE__) && defined(HAVE_METAL))
// A build without Vulkan, or macOS without Metal. macOS with both has the adapter of
// vulkan_metal_lease_adapter.cpp (phase VK24).

struct VulkanLeaseAdapter::State {};

VulkanLeaseAdapter::VulkanLeaseAdapter()  = default;
VulkanLeaseAdapter::~VulkanLeaseAdapter() = default;

auto VulkanLeaseAdapter::CreateTarget(QRhi*, const QSize&, TargetGeneration, LeaseFrameLayer)
    -> std::optional<WritableTargetLease> {
  last_error_ = "Vulkan lease adapter is unavailable in this build";
  return std::nullopt;
}
void VulkanLeaseAdapter::DestroyTarget(const WritableTargetLease&) {}
auto VulkanLeaseAdapter::ImportedNativeLayout() const -> int { return 0; }
auto VulkanLeaseAdapter::NoteRendererImport(std::uintptr_t) -> bool { return false; }
void VulkanLeaseAdapter::NoteRendererRelease(std::uintptr_t) {}
void VulkanLeaseAdapter::NoteRendererFrameSubmitted() {}
auto VulkanProducerWaitReusable(std::uintptr_t) -> bool { return false; }
auto VulkanProducerWritableIdle(std::uintptr_t) -> bool { return true; }

#endif

}  // namespace alcedo::editor_rhi
