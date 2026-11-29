//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

#include <cstddef>
#include <cstdint>
#include <utility>

#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "vulkan/nn/vulkan_nn_tensor.hpp"

namespace alcedo::vulkan::nn {

/// A range of a workspace buffer: its device address, its offset in the buffer, and its size.
struct WorkspaceSlice {
  VkDeviceAddress    address     = 0;
  std::size_t        byte_offset = 0;
  std::size_t        byte_size   = 0;

  [[nodiscard]] auto empty() const noexcept -> bool { return address == 0 || byte_size == 0; }
};

/**
 * @brief A grow-only bump allocator over one device buffer of a `VulkanBackend` (plan #1036,
 * phase VK15): the Vulkan form of `opencl::nn::WorkspacePool`.
 *
 * A slice is an address in the buffer, so a kernel uses it without a sub-buffer object. The buffer
 * grows only when no slice is live (offset 0); the old buffer goes back to the backend, whose
 * lifetime rule keeps it until each batch that uses it is complete. Not thread-safe.
 */
class WorkspacePool {
 public:
  static constexpr std::size_t kDefaultAlignment = 256;

  explicit WorkspacePool(VulkanBackend& backend) : backend_(&backend) {}
  WorkspacePool(VulkanBackend& backend, std::size_t initial_capacity_bytes) : backend_(&backend) {
    Reserve(initial_capacity_bytes);
  }

  WorkspacePool(const WorkspacePool&)                        = delete;
  auto operator=(const WorkspacePool&) -> WorkspacePool&     = delete;
  WorkspacePool(WorkspacePool&&) noexcept                    = default;
  auto operator=(WorkspacePool&&) noexcept -> WorkspacePool& = default;
  ~WorkspacePool()                                           = default;

  /// Capacity >= @p bytes. Grow-only. @throws std::logic_error When a slice is live and the
  /// capacity must grow; the errors of `VulkanBackend::CreateBuffer` propagate.
  void               Reserve(std::size_t bytes);

  /**
   * @brief A slice of @p bytes at an offset aligned to @p alignment (a power of two). Zero bytes
   * give an empty slice. Grows the buffer when it is empty and too small.
   * @throws std::logic_error When the slice does not fit and a slice is live.
   * @throws std::invalid_argument For an alignment that is not a power of two.
   */
  [[nodiscard]] auto Allocate(std::size_t bytes, std::size_t alignment = kDefaultAlignment)
      -> WorkspaceSlice;

  /// A slice for an NHWC4 tensor and its view (ChannelBlocks(@p logical_channels) blocks).
  [[nodiscard]] auto AllocateNhwc4(int batch, int height, int width, int logical_channels,
                                   std::size_t alignment = kDefaultAlignment)
      -> std::pair<WorkspaceSlice, Nhwc4TensorView>;
  /// A slice for an NHWC4 tensor with @p channel_blocks blocks and its view.
  [[nodiscard]] auto AllocateNhwc4Blocked(int batch, int height, int width, int logical_channels,
                                          int         channel_blocks,
                                          std::size_t alignment = kDefaultAlignment)
      -> std::pair<WorkspaceSlice, Nhwc4TensorView>;

  void Reset() noexcept { offset_ = 0; }
  /// @throws std::logic_error When @p mark_bytes is past the current offset.
  void Rewind(std::size_t mark_bytes);
  void RewindUnchecked(std::size_t mark_bytes) noexcept {
    offset_ = mark_bytes < offset_ ? mark_bytes : offset_;
  }

  [[nodiscard]] auto capacity_bytes() const noexcept -> std::size_t { return buffer_.Bytes(); }
  [[nodiscard]] auto used_bytes() const noexcept -> std::size_t { return offset_; }
  [[nodiscard]] auto remaining_bytes() const noexcept -> std::size_t {
    return buffer_.Bytes() > offset_ ? buffer_.Bytes() - offset_ : 0;
  }
  [[nodiscard]] auto base() const noexcept -> const VulkanBackend::Buffer& { return buffer_; }
  [[nodiscard]] auto empty() const noexcept -> bool { return offset_ == 0; }
  /// Increments only when a new buffer is created.
  [[nodiscard]] auto allocation_generation() const noexcept -> std::uint64_t {
    return allocation_generation_;
  }

 private:
  VulkanBackend*        backend_;
  VulkanBackend::Buffer buffer_;
  std::size_t           offset_                = 0;
  std::uint64_t         allocation_generation_ = 0;
};

/// Rewinds a workspace to its offset at the construction (the OpenCL `WorkspaceScope`).
class WorkspaceScope {
 public:
  explicit WorkspaceScope(WorkspacePool& pool) : pool_(&pool), mark_(pool.used_bytes()) {}
  WorkspaceScope(const WorkspaceScope&)                    = delete;
  auto operator=(const WorkspaceScope&) -> WorkspaceScope& = delete;
  ~WorkspaceScope() { Release(); }

  void Release() noexcept {
    if (pool_ != nullptr) {
      pool_->RewindUnchecked(mark_);
      pool_ = nullptr;
    }
  }
  [[nodiscard]] auto mark() const noexcept -> std::size_t { return mark_; }

 private:
  WorkspacePool* pool_ = nullptr;
  std::size_t    mark_ = 0;
};

/**
 * @brief Two device buffers of one size for the ping-pong activations of a forward pass: the
 * Vulkan form of `opencl::nn::ActivationSlots`. Grow-only; a stable size creates no buffer.
 */
class ActivationSlots {
 public:
  ActivationSlots()                                                            = default;
  ActivationSlots(const ActivationSlots&)                                      = delete;
  auto operator=(const ActivationSlots&) -> ActivationSlots&                   = delete;
  ActivationSlots(ActivationSlots&&) noexcept                                  = default;
  auto               operator=(ActivationSlots&&) noexcept -> ActivationSlots& = default;

  /// Each slot holds at least @p slot_bytes. No buffer is created when the capacity is enough.
  void               EnsureSlotBytes(VulkanBackend& backend, std::size_t slot_bytes);

  [[nodiscard]] auto slot_a() const noexcept -> const VulkanBackend::Buffer& { return slot_a_; }
  [[nodiscard]] auto slot_b() const noexcept -> const VulkanBackend::Buffer& { return slot_b_; }
  [[nodiscard]] auto slot_bytes() const noexcept -> std::size_t { return slot_bytes_; }
  [[nodiscard]] auto empty() const noexcept -> bool {
    return slot_a_.Empty() || slot_b_.Empty() || slot_bytes_ == 0;
  }
  /// Increments only when the buffers are created again.
  [[nodiscard]] auto allocation_generation() const noexcept -> std::uint64_t {
    return allocation_generation_;
  }

 private:
  VulkanBackend::Buffer slot_a_;
  VulkanBackend::Buffer slot_b_;
  std::size_t           slot_bytes_            = 0;
  std::uint64_t         allocation_generation_ = 0;
};

}  // namespace alcedo::vulkan::nn

#endif  // HAVE_VULKAN
