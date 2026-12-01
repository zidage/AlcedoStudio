//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The macOS form of the Vulkan pairing of the editor viewport (#1036, phase VK24): the Vulkan
// pipeline (MoltenVK) writes frame images whose Metal textures Qt Quick on Metal samples. The
// Windows form is vulkan_lease_adapter.cpp. The volk headers come first: QRhi includes the Vulkan
// headers with VK_NO_PROTOTYPES as volk needs.
#if defined(HAVE_VULKAN) && defined(__APPLE__) && defined(HAVE_METAL)
#include "vulkan/vulkan_context.hpp"
#include "vulkan/vulkan_present_target.hpp"
#include "vulkan/vulkan_shared_frame_image.hpp"
#endif

#include <QtGui/rhi/qrhi.h>

#if defined(HAVE_VULKAN) && defined(__APPLE__) && defined(HAVE_METAL)

#include <alcedo/metal/Metal.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "ui/editor_rhi/lease_target_adapters.hpp"
#include "ui/editor_rhi/native_resource_counters.hpp"
#include "utils/diagnostics/app_logging.hpp"
#include "utils/diagnostics/preview_performance.hpp"

namespace alcedo::editor_rhi {
namespace {

/// The longest host wait of a producer for the QRhi frames that sample a target.
constexpr auto kReuseWait = std::chrono::seconds(5);

/**
 * @brief The completed QRhi frames of one adapter. A Metal completion handler of the command
 * queue of Qt Quick advances the value; producers wait for it on the host.
 */
class MetalFrameClock {
 public:
  void Complete(std::uint64_t value) {
    {
      const std::lock_guard lock(mutex_);
      completed_ = std::max(completed_, value);
    }
    changed_.notify_all();
  }

  [[nodiscard]] auto Completed() const -> std::uint64_t {
    const std::lock_guard lock(mutex_);
    return completed_;
  }

  /// Waits until the value is at least @p value, at most @p timeout. True when it is.
  [[nodiscard]] auto WaitFor(std::uint64_t value, std::chrono::nanoseconds timeout) -> bool {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, timeout, [&] { return completed_ >= value; });
  }

 private:
  mutable std::mutex      mutex_;
  std::condition_variable changed_;
  std::uint64_t           completed_ = 0;
};

/**
 * @brief One target of the adapter. The base is the pipeline side that the producer writes
 * (`FrameWriteMapping::image_array`); the rest belongs to the render thread, except
 * @ref reuse_after_frame and @ref clock, which `VulkanProducerWaitReusable` reads.
 */
struct VulkanTarget : vulkan::VulkanPresentTarget {
  vulkan::VulkanSharedFrameImage      frame{};
  /// The frame clock of the adapter.
  std::shared_ptr<MetalFrameClock>    clock;
  /// The producer writes the image only after the clock has this value: the last QRhi frame that
  /// was submitted when the renderer released the target. 0: no wait.
  std::atomic<std::uint64_t>          reuse_after_frame{0};
  /// The QRhi textures of the renderer that import the texture (render thread). A retired target
  /// stays while one remains: Qt Quick on Metal does not retain the textures of its command
  /// buffers, and the texture is the one of the Vulkan image.
  int                                 imports = 0;
  std::shared_ptr<LeaseLifetimeToken> lifetime_token;
};

auto DisplayHandle(const VulkanTarget& target) -> std::uintptr_t {
  return reinterpret_cast<std::uintptr_t>(target.frame.metal_texture);
}

}  // namespace

struct VulkanLeaseAdapter::State {
  struct Retired {
    std::unique_ptr<VulkanTarget> target;
    /// Destroyed when the frame clock reaches this value (every frame that can use it).
    std::uint64_t                 after_frame = 0;
  };

  vulkan::VulkanContext*                     context     = nullptr;
  /// The command queue of Qt Quick (retained).
  MTL::CommandQueue*                         queue       = nullptr;
  std::shared_ptr<MetalFrameClock>           clock       = std::make_shared<MetalFrameClock>();
  /// The value of the last frame signal on the queue of Qt Quick.
  std::uint64_t                              frame_value = 0;
  std::vector<std::unique_ptr<VulkanTarget>> targets;
  std::vector<Retired>                       retired;

  ~State() {
    if (queue == nullptr) {
      return;
    }
    // Every QRhi frame that sampled a target completes first. The render thread owns the queue,
    // so no frame of the renderer is committed after this one.
    WaitQueueIdle();
    for (auto& entry : retired) {
      DestroyTarget(*entry.target);
    }
    for (auto& target : targets) {
      DestroyTarget(*target);
    }
    queue->release();
  }

  /// Commits an empty command buffer on the queue of Qt Quick and waits for it: the command
  /// buffers of a Metal queue complete in their commit order, as MoltenVK's vkQueueWaitIdle uses.
  void WaitQueueIdle() const {
    NS::AutoreleasePool* pool           = NS::AutoreleasePool::alloc()->init();
    MTL::CommandBuffer*  command_buffer = queue->commandBuffer();
    command_buffer->commit();
    command_buffer->waitUntilCompleted();
    pool->release();
  }

  void DestroyTarget(VulkanTarget& target) noexcept {
    if (target.frame.pipeline_image != VK_NULL_HANDLE) {
      vulkan::DestroyVulkanSharedFrameImage(*context, target.frame);
      NativeResourceCounters::Instance().OnDestroySharedTexture();
    }
  }

  void DestroyCompletedRetired() noexcept {
    if (retired.empty()) {
      return;
    }
    const std::uint64_t completed = clock->Completed();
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
};

VulkanLeaseAdapter::VulkanLeaseAdapter()  = default;

VulkanLeaseAdapter::~VulkanLeaseAdapter() = default;

auto VulkanLeaseAdapter::CreateTarget(QRhi* rhi, const QSize& size, TargetGeneration generation,
                                      LeaseFrameLayer layer) -> std::optional<WritableTargetLease> {
  if (rhi == nullptr || rhi->backend() != QRhi::Metal || !size.isValid() || size.width() <= 0 ||
      size.height() <= 0) {
    last_error_ = "Vulkan lease target on macOS requires a Metal QRhi and a positive size";
    return std::nullopt;
  }
  try {
    const auto* native = static_cast<const QRhiMetalNativeHandles*>(rhi->nativeHandles());
    if (native == nullptr || native->cmdQueue == nullptr) {
      last_error_ = "the Metal QRhi has no command queue";
      return std::nullopt;
    }
    auto* context = &vulkan::VulkanContext::Instance();
    if (!context->HasEditorDisplay()) {
      last_error_ = "the Vulkan context exports no MTLDevice";
      return std::nullopt;
    }
    if (static_cast<const void*>(native->dev) != context->MetalDevice()) {
      last_error_ = "the Metal QRhi does not use the MTLDevice of the Vulkan context (phase VK24)";
      return std::nullopt;
    }
    auto* queue = reinterpret_cast<MTL::CommandQueue*>(native->cmdQueue);
    if (!state_) {
      auto state     = std::make_unique<State>();
      state->context = context;
      state->queue   = queue->retain();
      state_         = std::move(state);
    } else if (state_->queue != queue) {
      last_error_ = "the Metal QRhi changed its command queue";
      return std::nullopt;
    }
    state_->DestroyCompletedRetired();

    auto target   = std::make_unique<VulkanTarget>();
    target->frame = vulkan::CreateVulkanSharedFrameImage(*state_->context,
                                                         static_cast<std::uint32_t>(size.width()),
                                                         static_cast<std::uint32_t>(size.height()));
    NativeResourceCounters::Instance().OnCreateSharedTexture();
    target->image          = target->frame.pipeline_image;
    target->width          = target->frame.width;
    target->height         = target->frame.height;
    target->clock          = state_->clock;
    target->lifetime_token = std::make_shared<LeaseLifetimeToken>();
    state_->targets.push_back(std::move(target));
    const auto&         created = *state_->targets.back();

    WritableTargetLease lease;
    lease.backend       = EditorBackend::Vulkan;
    lease.handle_kind   = LeaseNativeHandleKind::MetalTexture;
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
  // The current QRhi frame (frame_value + 1) can still sample the texture.
  state_->retired.push_back(State::Retired{std::move(*it), state_->frame_value + 1});
  state_->targets.erase(it);
  state_->DestroyCompletedRetired();
}

// Metal textures have no layout: QRhi imports them with layout 0, as for the Metal backend.
auto VulkanLeaseAdapter::ImportedNativeLayout() const -> int { return 0; }

auto VulkanLeaseAdapter::NoteRendererImport(std::uintptr_t native_handle) -> bool {
  auto* target = state_ ? state_->Find(native_handle) : nullptr;
  if (target == nullptr) {
    last_error_ = "Vulkan import of an unknown target";
    return false;
  }
  // No acquire: the producer waited on the host for its copy before it published the frame, and
  // Metal has no queue ownership.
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
  // Qt Quick has committed the command buffer of the frame (QRhi::endFrame). An empty command
  // buffer after it completes after it (commit order), and its handler counts the frame.
  const std::uint64_t  value          = state_->frame_value + 1;
  NS::AutoreleasePool* pool           = NS::AutoreleasePool::alloc()->init();
  MTL::CommandBuffer*  command_buffer = state_->queue->commandBuffer();
  if (command_buffer == nullptr) {
    pool->release();
    // The value does not advance: a producer that waits for it reports the failure after
    // kReuseWait instead of writing an image that a frame still samples.
    qCWarning(alcedo::diag::editorPresentLog,
              "[EditorPresent] Vulkan frame signal failed: no Metal command buffer");
    return;
  }
  command_buffer->addCompletedHandler(
      [clock = state_->clock, value](MTL::CommandBuffer*) { clock->Complete(value); });
  command_buffer->commit();
  pool->release();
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
  using diag::PreviewPerformance;
  const auto request =
      diag::PreviewPerformanceEnabled() ? PreviewPerformance::CurrentRequestId() : 0;
  const auto start  = request != 0 ? PreviewPerformance::NowNs() : 0;
  const bool reused = target->clock->WaitFor(value, kReuseWait);
  if (request != 0) {
    qCDebug(diag::editorPresentLog,
            "vulkan.preview_reuse request=%llu display_frame=%llu wait_ms=%.4f",
            static_cast<unsigned long long>(request), static_cast<unsigned long long>(value),
            (PreviewPerformance::NowNs() - start) * 1.0e-6);
  }
  if (!reused) {
    qCWarning(alcedo::diag::editorPresentLog,
              "[EditorPresent] Vulkan frame image is still sampled by display frame %llu "
              "(completed %llu)",
              static_cast<unsigned long long>(value),
              static_cast<unsigned long long>(target->clock->Completed()));
  }
  return reused;
}

auto VulkanProducerWritableIdle(std::uintptr_t writable_resource) -> bool {
  if (writable_resource == 0) {
    return true;
  }
  const auto* target = static_cast<const VulkanTarget*>(
      reinterpret_cast<const vulkan::VulkanPresentTarget*>(writable_resource));
  const std::uint64_t value = target->reuse_after_frame.load(std::memory_order_acquire);
  return value == 0 || target->clock->Completed() >= value;
}

}  // namespace alcedo::editor_rhi

#endif
