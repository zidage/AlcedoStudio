//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "vulkan/nn/vulkan_nn_workspace.hpp"

#include <stdexcept>
#include <string>

namespace alcedo::vulkan::nn {
namespace {

auto AlignUp(std::size_t value, std::size_t alignment) -> std::size_t {
  return (value + alignment - 1) & ~(alignment - 1);
}

auto Nhwc4Bytes(int batch, int height, int width, int channel_blocks) -> std::size_t {
  if (batch <= 0 || height <= 0 || width <= 0 || channel_blocks <= 0) {
    throw std::invalid_argument("WorkspacePool::AllocateNhwc4: non-positive dimension");
  }
  return static_cast<std::size_t>(batch) * static_cast<std::size_t>(height) *
         static_cast<std::size_t>(width) * static_cast<std::size_t>(channel_blocks) * 16u;
}

}  // namespace

void WorkspacePool::Reserve(std::size_t bytes) {
  if (bytes <= buffer_.Bytes()) {
    return;
  }
  if (offset_ != 0) {
    throw std::logic_error("WorkspacePool::Reserve: cannot grow while " + std::to_string(offset_) +
                           " bytes are allocated");
  }
  // The old buffer goes back to the backend; its lifetime rule keeps it until each batch that
  // uses it is complete.
  buffer_.Reset();
  buffer_ = backend_->CreateBuffer(bytes);
  ++allocation_generation_;
}

auto WorkspacePool::Allocate(std::size_t bytes, std::size_t alignment) -> WorkspaceSlice {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
    throw std::invalid_argument("WorkspacePool::Allocate: alignment must be a power of two");
  }
  if (bytes == 0) {
    return {};
  }
  const std::size_t start = AlignUp(offset_, alignment);
  if (start + bytes > buffer_.Bytes()) {
    if (offset_ != 0) {
      throw std::logic_error("WorkspacePool::Allocate: " + std::to_string(bytes) +
                             " bytes do not fit after " + std::to_string(offset_) +
                             " allocated bytes of " + std::to_string(buffer_.Bytes()));
    }
    Reserve(bytes);
    return Allocate(bytes, alignment);
  }
  offset_ = start + bytes;
  return {buffer_.DeviceAddress() + start, start, bytes};
}

auto WorkspacePool::AllocateNhwc4(int batch, int height, int width, int logical_channels,
                                  std::size_t alignment)
    -> std::pair<WorkspaceSlice, Nhwc4TensorView> {
  return AllocateNhwc4Blocked(batch, height, width, logical_channels,
                              ChannelBlocks(logical_channels), alignment);
}

auto WorkspacePool::AllocateNhwc4Blocked(int batch, int height, int width, int logical_channels,
                                         int channel_blocks, std::size_t alignment)
    -> std::pair<WorkspaceSlice, Nhwc4TensorView> {
  const std::size_t bytes = Nhwc4Bytes(batch, height, width, channel_blocks);
  const auto        slice = Allocate(bytes, alignment);
  return {slice, Nhwc4TensorView::ContiguousBlocked(slice.address, slice.byte_size, batch, height,
                                                    width, logical_channels, channel_blocks)};
}

void WorkspacePool::Rewind(std::size_t mark_bytes) {
  if (mark_bytes > offset_) {
    throw std::logic_error("WorkspacePool::Rewind: the mark is past the current offset");
  }
  offset_ = mark_bytes;
}

void ActivationSlots::EnsureSlotBytes(VulkanBackend& backend, std::size_t slot_bytes) {
  if (slot_bytes <= slot_bytes_ && !slot_a_.Empty() && !slot_b_.Empty()) {
    return;
  }
  slot_a_.Reset();
  slot_b_.Reset();
  slot_bytes_ = 0;
  slot_a_     = backend.CreateBuffer(slot_bytes);
  slot_b_     = backend.CreateBuffer(slot_bytes);
  slot_bytes_ = slot_bytes;
  ++allocation_generation_;
}

}  // namespace alcedo::vulkan::nn
