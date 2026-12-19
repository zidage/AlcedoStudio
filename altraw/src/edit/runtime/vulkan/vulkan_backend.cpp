//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "edit/runtime/vulkan/vulkan_backend.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <future>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#include "utils/diagnostics/preview_performance.hpp"
#include "utils/logging/log.hpp"
#include "vulkan/vulkan_api_counters.hpp"
#include "vulkan/vulkan_device_capabilities.hpp"
#include "vulkan/vulkan_result.hpp"
#include "vulkan/vulkan_test_fault.hpp"

namespace altraw {
namespace {

using vulkan::ThrowIfVulkanError;

constexpr VkFormatFeatureFlags2 kRequiredImageFeatures = VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT |
                                                         VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT |
                                                         VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT;

auto VulkanFormatOf(TextureFormat format) -> VkFormat {
  switch (format) {
    case TextureFormat::R8:
      return VK_FORMAT_R8_UNORM;
    case TextureFormat::Rgba8:
      return VK_FORMAT_R8G8B8A8_UNORM;
    case TextureFormat::R32f:
      return VK_FORMAT_R32_SFLOAT;
    case TextureFormat::Rgba32f:
      return VK_FORMAT_R32G32B32A32_SFLOAT;
    case TextureFormat::R16u:
      return VK_FORMAT_R16_UINT;
  }
  throw std::invalid_argument("VulkanBackend: unknown texture format");
}

auto ColorLayers() -> VkImageSubresourceLayers { return {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; }

/// A copy region between packed pixels at @p buffer_offset and the rectangle of an image.
auto PackedImageRegion(VkDeviceSize buffer_offset, std::int32_t x, std::int32_t y,
                       std::uint32_t width, std::uint32_t height) -> VkBufferImageCopy {
  VkBufferImageCopy region{};
  region.bufferOffset      = buffer_offset;
  region.bufferRowLength   = 0;  // packed rows
  region.bufferImageHeight = 0;
  region.imageSubresource  = ColorLayers();
  region.imageOffset       = {x, y, 0};
  region.imageExtent       = {width, height, 1};
  return region;
}

void FlushStaging(VmaAllocator allocator, const VulkanStagingRange& range) {
  ThrowIfVulkanError(vmaFlushAllocation(allocator, range.allocation, range.offset, range.bytes),
                     "vmaFlushAllocation");
}

/**
 * Copies @p bytes from staging memory to the host in up to kDownloadCopyParts parts on as many
 * threads (#1283): the copy into new host memory is bound by its page faults, which the parts
 * take in parallel. A copy below two parts of kDownloadCopyPartBytes is one memcpy.
 */
void CopyFromStaging(std::byte* destination, const std::byte* source, std::size_t bytes) {
  constexpr std::size_t kDownloadCopyParts     = 4;
  constexpr std::size_t kDownloadCopyPartBytes = std::size_t{8} << 20;
  const std::size_t     parts = std::min(kDownloadCopyParts, bytes / kDownloadCopyPartBytes);
  if (parts < 2) {
    std::memcpy(destination, source, bytes);
    return;
  }
  const std::size_t part = (bytes / parts + 4095) & ~std::size_t{4095};
  std::array<std::future<void>, kDownloadCopyParts> others;
  std::size_t                                       copied = part;
  for (std::size_t index = 1; index < parts && copied < bytes; ++index) {
    const std::size_t begin = copied;
    const std::size_t size  = std::min(part, bytes - begin);
    try {
      others[index] = std::async(std::launch::async, [destination, source, begin, size] {
        std::memcpy(destination + begin, source + begin, size);
      });
    } catch (const std::system_error&) {
      // No thread for the part: this thread copies it.
      std::memcpy(destination + begin, source + begin, size);
    }
    copied += size;
  }
  std::memcpy(destination, source, std::min(part, bytes));
  for (auto& other : others) {
    if (other.valid()) {
      other.get();
    }
  }
}

}  // namespace

// ---- Buffer ---------------------------------------------------------------------------------

VulkanBackend::Buffer::Buffer(VulkanBackend* owner, VkBuffer buffer, VmaAllocation allocation,
                              VkDeviceAddress address, std::size_t bytes, std::uint64_t resource_id)
    : owner_(owner),
      buffer_(buffer),
      allocation_(allocation),
      address_(address),
      bytes_(bytes),
      resource_id_(resource_id) {}

VulkanBackend::Buffer::~Buffer() { Reset(); }

VulkanBackend::Buffer::Buffer(Buffer&& other) noexcept
    : owner_(std::exchange(other.owner_, nullptr)),
      buffer_(std::exchange(other.buffer_, VK_NULL_HANDLE)),
      allocation_(std::exchange(other.allocation_, VK_NULL_HANDLE)),
      address_(std::exchange(other.address_, 0)),
      bytes_(std::exchange(other.bytes_, 0)),
      resource_id_(std::exchange(other.resource_id_, 0)) {}

auto VulkanBackend::Buffer::operator=(Buffer&& other) noexcept -> Buffer& {
  if (this != &other) {
    Reset();
    owner_       = std::exchange(other.owner_, nullptr);
    buffer_      = std::exchange(other.buffer_, VK_NULL_HANDLE);
    allocation_  = std::exchange(other.allocation_, VK_NULL_HANDLE);
    address_     = std::exchange(other.address_, 0);
    bytes_       = std::exchange(other.bytes_, 0);
    resource_id_ = std::exchange(other.resource_id_, 0);
  }
  return *this;
}

void VulkanBackend::Buffer::Reset() noexcept {
  if (owner_ != nullptr && buffer_ != VK_NULL_HANDLE) {
    owner_->Retire(RetiredResource{.buffer = buffer_, .allocation = allocation_}, 0);
  }
  owner_       = nullptr;
  buffer_      = VK_NULL_HANDLE;
  allocation_  = VK_NULL_HANDLE;
  address_     = 0;
  bytes_       = 0;
  resource_id_ = 0;
}

// ---- Texture2D ------------------------------------------------------------------------------

VulkanBackend::Texture2D::Texture2D(VulkanBackend* owner, VkImage image, VkImageView view,
                                    VmaAllocation allocation, std::size_t bytes,
                                    std::uint32_t width, std::uint32_t height, TextureFormat format,
                                    std::uint64_t resource_id, float memory_priority)
    : owner_(owner),
      image_(image),
      view_(view),
      allocation_(allocation),
      bytes_(bytes),
      width_(width),
      height_(height),
      format_(format),
      resource_id_(resource_id),
      memory_priority_(memory_priority) {}

VulkanBackend::Texture2D::~Texture2D() { Reset(); }

VulkanBackend::Texture2D::Texture2D(Texture2D&& other) noexcept
    : owner_(std::exchange(other.owner_, nullptr)),
      image_(std::exchange(other.image_, VK_NULL_HANDLE)),
      view_(std::exchange(other.view_, VK_NULL_HANDLE)),
      allocation_(std::exchange(other.allocation_, VK_NULL_HANDLE)),
      bytes_(std::exchange(other.bytes_, 0)),
      width_(std::exchange(other.width_, 0)),
      height_(std::exchange(other.height_, 0)),
      format_(std::exchange(other.format_, TextureFormat::R8)),
      resource_id_(std::exchange(other.resource_id_, 0)),
      memory_priority_(std::exchange(other.memory_priority_, 0.0F)) {}

auto VulkanBackend::Texture2D::operator=(Texture2D&& other) noexcept -> Texture2D& {
  if (this != &other) {
    Reset();
    owner_           = std::exchange(other.owner_, nullptr);
    image_           = std::exchange(other.image_, VK_NULL_HANDLE);
    view_            = std::exchange(other.view_, VK_NULL_HANDLE);
    allocation_      = std::exchange(other.allocation_, VK_NULL_HANDLE);
    bytes_           = std::exchange(other.bytes_, 0);
    width_           = std::exchange(other.width_, 0);
    height_          = std::exchange(other.height_, 0);
    format_          = std::exchange(other.format_, TextureFormat::R8);
    resource_id_     = std::exchange(other.resource_id_, 0);
    memory_priority_ = std::exchange(other.memory_priority_, 0.0F);
  }
  return *this;
}

void VulkanBackend::Texture2D::Reset() noexcept {
  if (owner_ != nullptr && image_ != VK_NULL_HANDLE) {
    owner_->Retire(RetiredResource{.image = image_, .view = view_, .allocation = allocation_},
                   resource_id_);
  }
  owner_       = nullptr;
  image_       = VK_NULL_HANDLE;
  view_        = VK_NULL_HANDLE;
  allocation_  = VK_NULL_HANDLE;
  bytes_       = 0;
  width_       = 0;
  height_      = 0;
  format_      = TextureFormat::R8;
  resource_id_ = 0;
}

// ---- Backend --------------------------------------------------------------------------------

VulkanBackend::VulkanBackend()
    : context_(&vulkan::VulkanContext::Instance()),
      functions_(&context_->PipelineDeviceFunctions()),
      device_(context_->PipelineQueue().device),
      allocator_(context_->PipelineAllocator()) {
  const VkPhysicalDeviceMemoryProperties* memory = nullptr;
  vmaGetMemoryProperties(allocator_, &memory);
  bool found = false;
  for (std::uint32_t index = 0; index < memory->memoryHeapCount; ++index) {
    const auto& heap = memory->memoryHeaps[index];
    if ((heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0 && heap.size > heap_bytes_) {
      heap_index_ = index;
      heap_bytes_ = static_cast<std::size_t>(heap.size);
      found       = true;
    }
  }
  if (!found) {
    // The requirement check accepts no device without device-local memory.
    throw std::logic_error("VulkanBackend: the pipeline device has no device-local heap");
  }
  const auto& capabilities = context_->Capabilities();
  max_buffer_bytes_ = static_cast<std::size_t>(capabilities.max_buffer_bytes) & ~std::size_t{255};
  max_image_dimension_ = capabilities.limits.maxImageDimension2D;
}

VulkanBackend::~VulkanBackend() {
  if (recording_context_ != nullptr) {
    // A recording that was never submitted uses no GPU time; its context forgets it.
    recording_context_->DropRecording();
  }
  // The cached and dummy resources go to the retired list first, so the loop destroys them.
  for (auto& attachment : attachments_) {
    attachment.reset();
  }
  lut_cache_.clear();
  dummy_lut_.Reset();
  dummy_rgba32f_image_.Reset();
  dummy_r8_image_.Reset();
  keep_freed_memory_ = false;
  for (auto& resource : retired_) {
    DestroyResource(resource);
  }
  retired_.clear();
  ReleaseKeptMemory();
}

auto VulkanBackend::MaxSlabBytes() const -> std::size_t {
  return max_slab_bytes_override_ != 0 ? max_slab_bytes_override_ : max_buffer_bytes_;
}

auto VulkanBackend::MaxTransientBytes() const -> std::size_t {
  return (std::max)(heap_bytes_ - heap_bytes_ / 4, kMinTransientLimitBytes);
}

auto VulkanBackend::ReadHeapBudget() const -> VmaBudget {
  // VMA reads VK_EXT_memory_budget again at each frame index change. The budget changes with the
  // memory use of other processes, so each allocation reads it again (plan section 4.2).
  static std::atomic<std::uint32_t> frame_index{0};
  vmaSetCurrentFrameIndex(allocator_, frame_index.fetch_add(1, std::memory_order_relaxed) + 1);
  std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
  vmaGetHeapBudgets(allocator_, budgets.data());
  return budgets[heap_index_];
}

auto VulkanBackend::QueryDeviceMemory() const -> GpuDeviceMemorySnapshot {
  const VmaBudget         budget = ReadHeapBudget();
  GpuDeviceMemorySnapshot snapshot;
  snapshot.total_bytes = static_cast<std::size_t>(budget.budget);
  snapshot.free_bytes =
      budget.budget > budget.usage ? static_cast<std::size_t>(budget.budget - budget.usage) : 0;
  snapshot.valid = snapshot.total_bytes > 0;
  return snapshot;
}

void VulkanBackend::ThrowAllocationFailure(const char* operation, std::size_t bytes,
                                           const std::string& message) const {
  gpu_memory_log::AllocationFailed(kName, operation, bytes, QueryDeviceMemory(), AllocationTotals(),
                                   message);
  throw std::runtime_error(message);
}

void VulkanBackend::CheckMemoryLimit(const char* operation, std::size_t bytes) const {
  // The messages name VK_ERROR_OUT_OF_DEVICE_MEMORY, so the error record of the text is
  // out_of_device_memory (#1301) and the renderer runs the render again after the cache release.
  if (vulkan::ConsumeVulkanTestFault(ErrorCategory::OutOfDeviceMemory)) {
    std::ostringstream message;
    message << operation << " failed: VK_ERROR_OUT_OF_DEVICE_MEMORY (test fault): " << bytes
            << " bytes";
    ThrowAllocationFailure(operation, bytes, message.str());
  }
  if (memory_limit_bytes_ != 0 && live_bytes_ + bytes > memory_limit_bytes_) {
    std::ostringstream message;
    message << operation << " failed: VK_ERROR_OUT_OF_DEVICE_MEMORY (memory limit): " << bytes
            << " bytes are above the application memory limit: " << live_bytes_
            << " bytes are live of the limit " << memory_limit_bytes_;
    ThrowAllocationFailure(operation, bytes, message.str());
  }
  const VmaBudget budget = ReadHeapBudget();
  const auto      limit =
      budget.budget > kBudgetReserveBytes ? budget.budget - kBudgetReserveBytes : VkDeviceSize{0};
  if (bytes > limit) {
    // No state of the heap can hold this allocation in device memory.
    std::ostringstream message;
    message << operation << " failed: VK_ERROR_OUT_OF_DEVICE_MEMORY (memory limit): " << bytes
            << " bytes are above the memory limit: the device-local heap has " << budget.usage
            << " bytes in use of the limit " << limit << " (budget " << budget.budget
            << " minus a reserve of " << kBudgetReserveBytes << ")";
    ThrowAllocationFailure(operation, bytes, message.str());
  }
  // Above the limit with the memory in use the allocation goes on: Windows moves a part of the
  // process to shared memory, which is slow and still renders the photo (#1271; CUDA and OpenCL
  // have no check either). One line marks each time the heap goes above the limit.
  const bool above = budget.usage + bytes > limit;
  if (above && !above_budget_) {
    gpu_memory_log::AboveBudget(kName, operation, bytes, QueryDeviceMemory(), AllocationTotals());
  }
  above_budget_ = above;
}

void VulkanBackend::NotePeakBytes() noexcept {
  peak_live_bytes_ = (std::max)(peak_live_bytes_, live_bytes_);
  peak_used_bytes_ =
      (std::max)(peak_used_bytes_, live_bytes_ - (std::min)(live_bytes_, kept_bytes_));
}

void VulkanBackend::NoteAllocation(std::size_t bytes) {
  ++malloc_count_;
  live_bytes_ += bytes;
  ++live_allocations_;
  NotePeakBytes();
  if (!first_allocation_logged_) {
    first_allocation_logged_ = true;
    if (log::IsEnabled(log::Level::Info, log::Category::GpuPool)) {
      gpu_memory_log::FirstAllocation(kName, context_->Capabilities().name, bytes,
                                      QueryDeviceMemory());
    }
  }
}

auto VulkanBackend::ConsumeInjectedFailure(std::optional<std::uint32_t>& calls_to_pass) -> bool {
  if (!calls_to_pass.has_value()) {
    return false;
  }
  if (*calls_to_pass == 0) {
    calls_to_pass.reset();
    return true;
  }
  --*calls_to_pass;
  return false;
}

auto VulkanBackend::CreateBuffer(std::size_t bytes) -> Buffer {
  return CreateBufferWithPriority(bytes, kWorkingSetPriority);
}

auto VulkanBackend::CreateBufferWithPriority(std::size_t bytes, float priority) -> Buffer {
  if (bytes == 0) {
    return {};
  }
  constexpr const char* kOperation = "VulkanBackend::CreateBuffer";
  if (!keep_freed_memory_) {
    CheckMemoryLimit(kOperation, bytes);
  }
  if (bytes > MaxSlabBytes()) {
    std::ostringstream message;
    message << kOperation << ": size " << bytes << " exceeds the device max buffer size "
            << MaxSlabBytes();
    ThrowAllocationFailure(kOperation, bytes, message.str());
  }

  VkBufferCreateInfo buffer_info{};
  buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  buffer_info.size  = bytes;
  buffer_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                      VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                      VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  VkBuffer      buffer     = VK_NULL_HANDLE;
  VmaAllocation allocation = VK_NULL_HANDLE;
  if (keep_freed_memory_) {
    ThrowIfVulkanError(functions_->vkCreateBuffer(device_, &buffer_info, nullptr, &buffer),
                       "vkCreateBuffer");
    try {
      VkMemoryRequirements requirements{};
      functions_->vkGetBufferMemoryRequirements(device_, buffer, &requirements);
      allocation = AcquireKeepableMemory(requirements, priority, kOperation);
      ThrowIfVulkanError(vmaBindBufferMemory(allocator_, allocation, buffer),
                         "vmaBindBufferMemory");
    } catch (...) {
      functions_->vkDestroyBuffer(device_, buffer, nullptr);
      FreeKeepableMemory(allocation);
      throw;
    }
  } else {
    VmaAllocationCreateInfo allocation_info{};
    allocation_info.usage    = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    allocation_info.priority = priority;
    VmaAllocationInfo result{};
    if (const VkResult status = vmaCreateBuffer(allocator_, &buffer_info, &allocation_info, &buffer,
                                                &allocation, &result);
        status != VK_SUCCESS) {
      std::ostringstream message;
      message << kOperation << ": vmaCreateBuffer failed: " << vulkan::VulkanResultName(status)
              << " size=" << bytes;
      ThrowAllocationFailure(kOperation, bytes, message.str());
    }
    NoteAllocation(static_cast<std::size_t>(result.size));
  }
  VkBufferDeviceAddressInfo address_info{};
  address_info.sType  = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
  address_info.buffer = buffer;
  const auto address  = functions_->vkGetBufferDeviceAddress(device_, &address_info);
  ++buffer_create_count_;
  vulkan::NoteVulkanBufferCreation();
  vulkan::NoteVulkanBufferBytes(bytes);
  return Buffer{this, buffer, allocation, address, bytes, next_resource_id_++};
}

auto VulkanBackend::CreateTexture2D(std::uint32_t width, std::uint32_t height, TextureFormat format)
    -> Texture2D {
  return CreateTexture2DWithPriority(width, height, format, kWorkingSetPriority);
}

auto VulkanBackend::CreateCacheTexture2D(std::uint32_t width, std::uint32_t height,
                                         TextureFormat format) -> Texture2D {
  return CreateTexture2DWithPriority(width, height, format, kCachePriority);
}

auto VulkanBackend::CreateTexture2DWithPriority(std::uint32_t width, std::uint32_t height,
                                                TextureFormat format, float priority) -> Texture2D {
  const auto bytes = static_cast<std::size_t>(width) * height * TextureFormatBytesPerPixel(format);
  if (bytes == 0) {
    return {};
  }
  const auto allocation_start =
      diag::PreviewPerformanceEnabled() && diag::PreviewPerformance::CurrentRequestId() != 0
          ? diag::PreviewPerformance::NowNs()
          : 0;
  if (ConsumeInjectedFailure(allocations_before_failure_)) {
    throw std::runtime_error("VulkanBackend::CreateTexture2D: injected failure");
  }
  constexpr const char* kOperation = "VulkanBackend::CreateTexture2D";
  if (!keep_freed_memory_) {
    CheckMemoryLimit(kOperation, bytes);
  }
  if (width > max_image_dimension_ || height > max_image_dimension_) {
    std::ostringstream message;
    message << kOperation << ": " << width << "x" << height
            << " exceeds the device maxImageDimension2D " << max_image_dimension_;
    ThrowAllocationFailure(kOperation, bytes, message.str());
  }
  const VkFormat vk_format = VulkanFormatOf(format);
  if ((context_->Capabilities().FormatFeatures(vk_format) & kRequiredImageFeatures) !=
      kRequiredImageFeatures) {
    throw std::runtime_error(std::string(kOperation) + ": the device has no storage and transfer " +
                             "support for " +
                             std::string(vulkan::PipelineImageFormatName(vk_format)) + " (" +
                             TextureFormatName(format) + ")");
  }

  VkImageCreateInfo image_info{};
  image_info.sType       = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  image_info.imageType   = VK_IMAGE_TYPE_2D;
  image_info.format      = vk_format;
  image_info.extent      = {width, height, 1};
  image_info.mipLevels   = 1;
  image_info.arrayLayers = 1;
  image_info.samples     = VK_SAMPLE_COUNT_1_BIT;
  image_info.tiling      = VK_IMAGE_TILING_OPTIMAL;
  image_info.usage       = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  image_info.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
  image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImage       image      = VK_NULL_HANDLE;
  VmaAllocation allocation = VK_NULL_HANDLE;
  const bool    keepable   = keep_freed_memory_;
  if (keepable) {
    ThrowIfVulkanError(functions_->vkCreateImage(device_, &image_info, nullptr, &image),
                       "vkCreateImage");
    try {
      VkMemoryRequirements requirements{};
      functions_->vkGetImageMemoryRequirements(device_, image, &requirements);
      allocation = AcquireKeepableMemory(requirements, priority, kOperation);
      ThrowIfVulkanError(vmaBindImageMemory(allocator_, allocation, image), "vmaBindImageMemory");
    } catch (...) {
      functions_->vkDestroyImage(device_, image, nullptr);
      FreeKeepableMemory(allocation);
      throw;
    }
  } else {
    VmaAllocationCreateInfo allocation_info{};
    allocation_info.usage    = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    allocation_info.priority = priority;
    VmaAllocationInfo result{};
    if (const VkResult status =
            vmaCreateImage(allocator_, &image_info, &allocation_info, &image, &allocation, &result);
        status != VK_SUCCESS) {
      std::ostringstream message;
      message << kOperation << ": vmaCreateImage failed: " << vulkan::VulkanResultName(status)
              << " size=" << width << "x" << height << " format=" << TextureFormatName(format);
      ThrowAllocationFailure(kOperation, bytes, message.str());
    }
    NoteAllocation(static_cast<std::size_t>(result.size));
  }

  VkImageViewCreateInfo view_info{};
  view_info.sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  view_info.image            = image;
  view_info.viewType         = VK_IMAGE_VIEW_TYPE_2D;
  view_info.format           = vk_format;
  view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkImageView view           = VK_NULL_HANDLE;
  if (const VkResult status = functions_->vkCreateImageView(device_, &view_info, nullptr, &view);
      status != VK_SUCCESS) {
    if (keepable) {
      functions_->vkDestroyImage(device_, image, nullptr);
      FreeKeepableMemory(allocation);
    } else {
      vmaDestroyImage(allocator_, image, allocation);
    }
    ThrowIfVulkanError(status, "vkCreateImageView");
  }
  ++texture_create_count_;
  vulkan::NoteVulkanImageCreation();
  if (allocation_start != 0) {
    diag::PreviewPerformance::NoteTextureAllocation(
        width, height, TextureFormatName(format),
        diag::PreviewPerformance::NowNs() - allocation_start);
  }
  return Texture2D{this,  image,  view,   allocation,          bytes,
                   width, height, format, next_resource_id_++, priority};
}

auto VulkanBackend::CreateSceneWorkImage(std::uint32_t width, std::uint32_t height)
    -> SceneWorkImage {
  const auto bytes =
      static_cast<std::size_t>(width) * height * TextureFormatBytesPerPixel(TextureFormat::Rgba32f);
  if (bytes == 0) {
    return {};
  }
  return SceneWorkImage{CreateBuffer(bytes), width, height};
}

// ---- Resource lifetime ----------------------------------------------------------------------

void VulkanBackend::Retire(RetiredResource resource, std::uint64_t image_resource_id) noexcept {
  if (image_resource_id != 0) {
    initialized_images_.erase(image_resource_id);
  }
  // The open recording can use the resource; it becomes the next batch.
  resource.last_batch = issued_batch_ + (recording_context_ != nullptr ? 1 : 0);
  if (resource.last_batch <= completed_batch_) {
    DestroyResource(resource);
    return;
  }
  // Destroying a resource that a batch still uses is not an option: without memory for the list
  // entry the process stops.
  retired_.push_back(resource);
}

void VulkanBackend::DestroyResource(RetiredResource& resource) noexcept {
  if (const auto keepable = keepable_.find(resource.allocation); keepable != keepable_.end()) {
    // The resource has memory of its own requirements (SetKeepFreedMemory): the memory can stay
    // for another resource.
    if (resource.view != VK_NULL_HANDLE) {
      functions_->vkDestroyImageView(device_, resource.view, nullptr);
    }
    if (resource.image != VK_NULL_HANDLE) {
      functions_->vkDestroyImage(device_, resource.image, nullptr);
    } else {
      functions_->vkDestroyBuffer(device_, resource.buffer, nullptr);
    }
    vulkan::NoteVulkanResourceDestruction();
    const float priority = keepable->second;
    keepable_.erase(keepable);
    bool kept = false;
    if (keep_freed_memory_) {
      try {
        VmaAllocationInfo info{};
        vmaGetAllocationInfo(allocator_, resource.allocation, &info);
        kept_.push_back(KeptMemory{resource.allocation, static_cast<std::size_t>(info.size),
                                   info.offset, info.memoryType, priority, kept_generation_});
        kept_bytes_ += static_cast<std::size_t>(info.size);
        kept = true;
      } catch (...) {
        // Without memory for the list entry the memory is freed.
      }
    }
    if (!kept) {
      FreeAllocation(resource.allocation);
    }
    resource = {};
    return;
  }
  if (resource.view != VK_NULL_HANDLE) {
    functions_->vkDestroyImageView(device_, resource.view, nullptr);
  }
  // The handle goes at once and the memory after the queued work of every render thread (#1397).
  if (resource.image != VK_NULL_HANDLE) {
    functions_->vkDestroyImage(device_, resource.image, nullptr);
  } else {
    functions_->vkDestroyBuffer(device_, resource.buffer, nullptr);
  }
  vulkan::NoteVulkanResourceDestruction();
  FreeAllocation(resource.allocation);
  resource = {};
}

void VulkanBackend::DestroyCompletedRetired() noexcept {
  auto keep = retired_.begin();
  for (auto& resource : retired_) {
    if (resource.last_batch <= completed_batch_) {
      DestroyResource(resource);
    } else {
      *keep++ = resource;
    }
  }
  retired_.erase(keep, retired_.end());
  context_->FreeCompletedMemory();
}

auto VulkanBackend::AcquireKeepableMemory(const VkMemoryRequirements& requirements, float priority,
                                          const char* operation) -> VmaAllocation {
  // The smallest kept memory that holds the requirements and is at most 1 / kKeptMemoryFitDivisor
  // larger than them.
  auto best = kept_.end();
  for (auto it = kept_.begin(); it != kept_.end(); ++it) {
    const bool fits = it->priority == priority &&
                      (requirements.memoryTypeBits & (1U << it->memory_type)) != 0 &&
                      it->size >= requirements.size &&
                      it->size <= requirements.size + requirements.size / kKeptMemoryFitDivisor &&
                      it->offset % requirements.alignment == 0;
    if (fits && (best == kept_.end() || it->size < best->size)) {
      best = it;
    }
  }
  if (best != kept_.end()) {
    const VmaAllocation allocation = best->allocation;
    keepable_.emplace(allocation, priority);
    kept_bytes_ -= std::min(kept_bytes_, best->size);
    kept_.erase(best);
    ++kept_reuse_count_;
    NotePeakBytes();
    return allocation;
  }
  // A large allocation has room for a resource of about its size: the image of a photo of the
  // other orientation has other padding, and it fits the memory of this one later.
  VkMemoryRequirements allocated = requirements;
  if (allocated.size >= kKeptMemoryHeadroomMinBytes) {
    constexpr VkDeviceSize kMiB = VkDeviceSize{1} << 20;
    allocated.size =
        (allocated.size + allocated.size / kKeptMemoryHeadroomDivisor + kMiB - 1) / kMiB * kMiB;
  }
  const auto bytes = static_cast<std::size_t>(allocated.size);
  MakeRoomForAllocation(bytes);
  CheckMemoryLimit(operation, bytes);
  VmaAllocationCreateInfo allocation_info{};
  allocation_info.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
  allocation_info.priority      = priority;
  VmaAllocation     allocation  = VK_NULL_HANDLE;
  VmaAllocationInfo result{};
  if (const VkResult status =
          vmaAllocateMemory(allocator_, &allocated, &allocation_info, &allocation, &result);
      status != VK_SUCCESS) {
    std::ostringstream message;
    message << operation << ": vmaAllocateMemory failed: " << vulkan::VulkanResultName(status)
            << " size=" << bytes;
    ThrowAllocationFailure(operation, bytes, message.str());
  }
  try {
    keepable_.emplace(allocation, priority);
  } catch (...) {
    vmaFreeMemory(allocator_, allocation);
    throw;
  }
  NoteAllocation(static_cast<std::size_t>(result.size));
  return allocation;
}

void VulkanBackend::FreeKeepableMemory(VmaAllocation allocation) noexcept {
  if (allocation == VK_NULL_HANDLE) {
    return;
  }
  keepable_.erase(allocation);
  FreeAllocation(allocation);
}

void VulkanBackend::FreeAllocation(VmaAllocation allocation) noexcept {
  VmaAllocationInfo info{};
  vmaGetAllocationInfo(allocator_, allocation, &info);
  context_->FreeMemoryAfterQueuedWork(allocation);
  live_bytes_ -= std::min(live_bytes_, static_cast<std::size_t>(info.size));
  --live_allocations_;
  ++free_count_;
}

void VulkanBackend::SetKeepFreedMemory(bool keep) {
  keep_freed_memory_ = keep;
  if (!keep) {
    ReleaseKeptMemory();
    return;
  }
  // A new use starts: memory kept in the use before the last one that no creation took since
  // has a size that the photos of the queue no longer need.
  ++kept_generation_;
  auto stays = kept_.begin();
  for (auto& memory : kept_) {
    if (memory.generation + 1 < kept_generation_) {
      kept_bytes_ -= std::min(kept_bytes_, memory.size);
      FreeAllocation(memory.allocation);
    } else {
      *stays++ = memory;
    }
  }
  kept_.erase(stays, kept_.end());
}

void VulkanBackend::ReleaseKeptMemory() noexcept {
  for (const auto& memory : kept_) {
    FreeAllocation(memory.allocation);
  }
  kept_.clear();
  kept_bytes_ = 0;
  if (kept_outside_release_) {
    const auto release = std::move(kept_outside_release_);
    kept_outside_release_ = nullptr;
    release();
  }
}

void VulkanBackend::KeepMemoryOutsideTheDevice(std::function<void()> release) {
  kept_outside_release_ = std::move(release);
}

void VulkanBackend::MakeRoomForAllocation(std::size_t bytes) noexcept {
  if (kept_.empty() && !kept_outside_release_) {
    return;
  }
  // The bytes that the allocation would be above a limit: the larger value of the two limits.
  std::size_t excess = 0;
  if (memory_limit_bytes_ != 0 && live_bytes_ + bytes > memory_limit_bytes_) {
    excess = live_bytes_ + bytes - memory_limit_bytes_;
  }
  const VmaBudget budget = ReadHeapBudget();
  const auto      limit =
      budget.budget > kBudgetReserveBytes ? budget.budget - kBudgetReserveBytes : VkDeviceSize{0};
  if (budget.usage + bytes > limit) {
    excess = (std::max)(excess, static_cast<std::size_t>(budget.usage + bytes - limit));
  }
  if (excess == 0) {
    return;
  }
  if (excess >= kept_bytes_) {
    ReleaseKeptMemory();
    return;
  }
  // The kept memory holds more than the excess (#1615): only the excess goes, and the other
  // sizes stay for the next creation of their size. The smallest kept memory that holds the
  // remaining excess goes; with none, the largest.
  while (excess > 0 && !kept_.empty()) {
    auto victim = kept_.begin();
    for (auto it = kept_.begin() + 1; it != kept_.end(); ++it) {
      const bool victim_holds = victim->size >= excess;
      const bool it_holds     = it->size >= excess;
      if (it_holds ? (!victim_holds || it->size < victim->size)
                   : (!victim_holds && it->size > victim->size)) {
        victim = it;
      }
    }
    const auto freed = static_cast<std::size_t>(victim->size);
    kept_bytes_ -= std::min(kept_bytes_, freed);
    FreeAllocation(victim->allocation);
    kept_.erase(victim);
    excess -= std::min(excess, freed);
  }
}

void VulkanBackend::NoteRecordingOpened(CommandContext& command_context) {
  if (recording_context_ != nullptr && recording_context_ != &command_context) {
    throw std::logic_error(
        "VulkanBackend: another command context has an open recording for this backend");
  }
  recording_context_ = &command_context;
}

void VulkanBackend::NoteRecordingClosed(CommandContext& command_context) noexcept {
  if (recording_context_ == &command_context) {
    recording_context_ = nullptr;
  }
}

// ---- Recording ------------------------------------------------------------------------------

auto VulkanBackend::BeginCommand(CommandContext& command_context) -> VkCommandBuffer {
  return command_context.BeginCommand(*this);
}

auto VulkanBackend::IsImageInitialized(const Texture2D&      texture,
                                       const CommandContext& command_context) const -> bool {
  return initialized_images_.contains(texture.ResourceId()) ||
         command_context.RecordsLayoutOf(texture.ResourceId());
}

void VulkanBackend::PrepareImage(const Texture2D& texture, CommandContext& command_context) {
  if (texture.Empty()) {
    throw std::runtime_error("VulkanBackend::PrepareImage: empty texture");
  }
  if (!IsImageInitialized(texture, command_context)) {
    command_context.InitializeImageLayout(texture.Native(), texture.ResourceId());
  }
}

void VulkanBackend::RequirePackedTextureBytes(const Texture2D& texture, std::size_t bytes,
                                              const char* operation) const {
  if (texture.Empty()) {
    throw std::runtime_error(std::string(operation) + ": empty texture");
  }
  if (bytes != texture.Bytes()) {
    throw std::runtime_error(std::string(operation) + ": " + std::to_string(bytes) +
                             " bytes for a texture of " + std::to_string(texture.Bytes()));
  }
}

void VulkanBackend::UploadBufferRange(Buffer& buffer, std::uint32_t offset,
                                      std::span<const std::byte> bytes,
                                      CommandContext&            command_context) {
  if (ConsumeInjectedFailure(uploads_before_failure_)) {
    throw std::runtime_error("VulkanBackend::UploadBufferRange: injected failure");
  }
  if (bytes.empty()) {
    return;
  }
  if (buffer.Empty() || static_cast<std::size_t>(offset) + bytes.size() > buffer.Bytes()) {
    throw std::runtime_error("VulkanBackend::UploadBufferRange: range exceeds buffer");
  }
  // The export split (plan section 4.2): a large upload goes over the bus in bands, each with
  // staging memory of its own (a band in another submission must not read recycled staging).
  // Uploads up to one band (parameters, tables) are one command and count as the gap between
  // bands; they do not measure the bus.
  const std::size_t   band_bytes =
      command_context.ExportSplitEnabled() && bytes.size() > kVulkanUploadBandBytes
            ? std::size_t{kVulkanUploadBandBytes}
            : bytes.size();
  const bool          banded = band_bytes != bytes.size();
  const auto          units =
      static_cast<std::uint32_t>((bytes.size() + band_bytes - 1) / band_bytes);
  const VulkanBandKey key{VulkanBandKind::Upload, 0, 0};
  for (std::uint32_t first = 0; first < units;) {
    const VulkanBandPlan  plan  = banded ? command_context.PlanBand(*this, key, units - first)
                                         : VulkanBandPlan{units, false};
    const std::size_t     begin = first * band_bytes;
    const std::size_t     count = std::min(plan.units * band_bytes, bytes.size() - begin);
    const VkCommandBuffer command_buffer = BeginCommand(command_context);
    const auto            staging        = command_context.upload_staging_.Allocate(count);
    std::memcpy(staging.mapped, bytes.data() + begin, count);
    FlushStaging(allocator_, staging);
    const VkBufferCopy region{staging.offset, offset + begin, count};
    if (banded) {
      command_context.BeginBand(command_buffer);
    }
    functions_->vkCmdCopyBuffer(command_buffer, staging.buffer, buffer.Native(), 1, &region);
    first += plan.units;
    if (banded) {
      command_context.EndBand(*this, command_buffer, key, plan, first < units, "upload");
    }
  }
  command_context.NoteWrite();
  vulkan::NoteVulkanUpload(bytes.size());
  ++h2d_copy_count_;
  h2d_bytes_ += bytes.size();
  last_h2d_ranges_.push_back(ByteRange{offset, static_cast<std::uint32_t>(bytes.size())});
}

void VulkanBackend::FillBufferRange(Buffer& buffer, std::uint32_t offset, std::size_t bytes,
                                    std::uint32_t value, CommandContext& command_context) {
  if (bytes == 0) {
    return;
  }
  if (buffer.Empty() || static_cast<std::size_t>(offset) + bytes > buffer.Bytes()) {
    throw std::runtime_error("VulkanBackend::FillBufferRange: range exceeds buffer");
  }
  if (offset % 4 != 0 || bytes % 4 != 0) {
    throw std::runtime_error(
        "VulkanBackend::FillBufferRange: the offset and the size must be multiples of 4");
  }
  const VkCommandBuffer command_buffer = BeginCommand(command_context);
  functions_->vkCmdFillBuffer(command_buffer, buffer.Native(), offset, bytes, value);
  command_context.NoteWrite();
}

void VulkanBackend::DownloadBufferRange(const Buffer& buffer, std::uint32_t offset,
                                        std::span<std::byte> out, CommandContext& command_context) {
  ++d2h_copy_count_;
  if (out.empty()) {
    return;
  }
  if (buffer.Empty() || static_cast<std::size_t>(offset) + out.size() > buffer.Bytes()) {
    throw std::runtime_error("VulkanBackend::DownloadBufferRange: range exceeds buffer");
  }
  const VkCommandBuffer command_buffer = BeginCommand(command_context);
  const auto            staging        = command_context.download_staging_.Allocate(out.size());
  const VkBufferCopy    region{offset, staging.offset, out.size()};
  functions_->vkCmdCopyBuffer(command_buffer, buffer.Native(), staging.buffer, 1, &region);
  command_context.RecordHostReadBarrier();
  command_context.NoteWrite();
  SubmitRecording(command_context);
  const std::uint64_t serial = command_context.WaitSubmittedBatches();
  completed_batch_           = std::max(completed_batch_, serial);
  ++wait_count_;
  ThrowIfVulkanError(
      vmaInvalidateAllocation(allocator_, staging.allocation, staging.offset, staging.bytes),
      "vmaInvalidateAllocation");
  std::memcpy(out.data(), staging.mapped, out.size());
  vulkan::NoteVulkanDownload(out.size());
  command_context.RecycleStaging(serial);
  DestroyCompletedRetired();
}

void VulkanBackend::UploadTexture2D(Texture2D& texture, std::span<const std::byte> bytes,
                                    CommandContext& command_context) {
  if (ConsumeInjectedFailure(uploads_before_failure_)) {
    throw std::runtime_error("VulkanBackend::UploadTexture2D: injected failure");
  }
  RequirePackedTextureBytes(texture, bytes.size(), "VulkanBackend::UploadTexture2D");
  const VkCommandBuffer command_buffer = BeginCommand(command_context);
  PrepareImage(texture, command_context);
  const auto staging = command_context.upload_staging_.Allocate(bytes.size());
  std::memcpy(staging.mapped, bytes.data(), bytes.size());
  FlushStaging(allocator_, staging);
  const auto region = PackedImageRegion(staging.offset, 0, 0, texture.Width(), texture.Height());
  functions_->vkCmdCopyBufferToImage(command_buffer, staging.buffer, texture.Native(),
                                     VK_IMAGE_LAYOUT_GENERAL, 1, &region);
  command_context.NoteWrite();
  vulkan::NoteVulkanUpload(bytes.size());
  ++h2d_copy_count_;
  h2d_bytes_ += bytes.size();
}

void VulkanBackend::UploadR8TextureRect(Texture2D& texture, RectI rectangle,
                                        std::span<const std::byte> bytes,
                                        CommandContext&            command_context) {
  if (ConsumeInjectedFailure(uploads_before_failure_)) {
    throw std::runtime_error("VulkanBackend::UploadR8TextureRect: injected failure");
  }
  if (texture.Empty() || texture.Format() != TextureFormat::R8 || rectangle.x < 0 ||
      rectangle.y < 0 || rectangle.width <= 0 || rectangle.height <= 0 ||
      rectangle.X1() > static_cast<std::int32_t>(texture.Width()) ||
      rectangle.Y1() > static_cast<std::int32_t>(texture.Height()) ||
      bytes.size() != static_cast<std::size_t>(rectangle.width) * rectangle.height) {
    throw std::runtime_error("VulkanBackend::UploadR8TextureRect: invalid rectangle");
  }
  const VkCommandBuffer command_buffer = BeginCommand(command_context);
  PrepareImage(texture, command_context);
  const auto staging = command_context.upload_staging_.Allocate(bytes.size());
  std::memcpy(staging.mapped, bytes.data(), bytes.size());
  FlushStaging(allocator_, staging);
  const auto region = PackedImageRegion(staging.offset, rectangle.x, rectangle.y,
                                        static_cast<std::uint32_t>(rectangle.width),
                                        static_cast<std::uint32_t>(rectangle.height));
  functions_->vkCmdCopyBufferToImage(command_buffer, staging.buffer, texture.Native(),
                                     VK_IMAGE_LAYOUT_GENERAL, 1, &region);
  command_context.NoteWrite();
  vulkan::NoteVulkanUpload(bytes.size());
  ++h2d_copy_count_;
  h2d_bytes_ += bytes.size();
  last_texture_rectangles_.push_back(rectangle);
}

void VulkanBackend::DownloadTexture2D(const Texture2D& texture, std::span<std::byte> out,
                                      CommandContext& command_context) {
  ++d2h_copy_count_;
  RequirePackedTextureBytes(texture, out.size(), "VulkanBackend::DownloadTexture2D");
  if (command_context.ExportSplitEnabled()) {
    DownloadTexture2DInBands(texture, out, command_context);
    return;
  }
  const VkCommandBuffer command_buffer = BeginCommand(command_context);
  PrepareImage(texture, command_context);
  const auto staging = command_context.download_staging_.Allocate(out.size());
  const auto region  = PackedImageRegion(staging.offset, 0, 0, texture.Width(), texture.Height());
  functions_->vkCmdCopyImageToBuffer(command_buffer, texture.Native(), VK_IMAGE_LAYOUT_GENERAL,
                                     staging.buffer, 1, &region);
  command_context.RecordHostReadBarrier();
  command_context.NoteWrite();
  SubmitRecording(command_context);
  const std::uint64_t serial = command_context.WaitSubmittedBatches();
  completed_batch_           = std::max(completed_batch_, serial);
  ++wait_count_;
  ThrowIfVulkanError(
      vmaInvalidateAllocation(allocator_, staging.allocation, staging.offset, staging.bytes),
      "vmaInvalidateAllocation");
  std::memcpy(out.data(), staging.mapped, out.size());
  vulkan::NoteVulkanDownload(out.size());
  command_context.RecycleStaging(serial);
  DestroyCompletedRetired();
}

void VulkanBackend::PresentTexture2D(const Texture2D& src, VkImage target,
                                     std::uint32_t target_width, std::uint32_t target_height,
                                     CommandContext& command_context) {
  if (src.Empty() || src.Format() != TextureFormat::Rgba32f) {
    throw std::runtime_error("VulkanBackend::PresentTexture2D: the source is not an RGBA32F image");
  }
  if (target == VK_NULL_HANDLE || target_width != src.Width() || target_height != src.Height()) {
    throw std::runtime_error("VulkanBackend::PresentTexture2D: the frame image is " +
                             std::to_string(target_width) + " x " + std::to_string(target_height) +
                             ", the frame is " + std::to_string(src.Width()) + " x " +
                             std::to_string(src.Height()));
  }
  const VkCommandBuffer command_buffer = BeginCommand(command_context);
  PrepareImage(src, command_context);

  VkImageMemoryBarrier2 barrier{};
  barrier.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
  barrier.srcStageMask        = VK_PIPELINE_STAGE_2_NONE;
  barrier.srcAccessMask       = VK_ACCESS_2_NONE;
  barrier.dstStageMask        = VK_PIPELINE_STAGE_2_COPY_BIT;
  barrier.dstAccessMask       = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  // The producer writes the whole image: the earlier content (released to the display device)
  // is not kept, so no ownership acquire is needed.
  barrier.oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
  barrier.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image               = target;
  barrier.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkDependencyInfo dependency{};
  dependency.sType                   = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  dependency.imageMemoryBarrierCount = 1;
  dependency.pImageMemoryBarriers    = &barrier;
  functions_->vkCmdPipelineBarrier2(command_buffer, &dependency);

  VkImageCopy region{};
  region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.extent         = {src.Width(), src.Height(), 1};
  functions_->vkCmdCopyImage(command_buffer, src.Native(), VK_IMAGE_LAYOUT_GENERAL, target,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

  // Release to the display device (plan section 4.2): the image goes to
  // SHADER_READ_ONLY_OPTIMAL, the layout that the acquire of the display device and Qt use.
  barrier.srcStageMask        = VK_PIPELINE_STAGE_2_COPY_BIT;
  barrier.srcAccessMask       = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  barrier.dstStageMask        = VK_PIPELINE_STAGE_2_NONE;
  barrier.dstAccessMask       = VK_ACCESS_2_NONE;
  barrier.oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.newLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  barrier.srcQueueFamilyIndex = context_->PipelineQueue().family_index;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
  functions_->vkCmdPipelineBarrier2(command_buffer, &dependency);
  command_context.NoteWrite();
  command_context.preview_display_copy_ = true;
  SynchronizeRecordedWork(command_context);
}

void VulkanBackend::DownloadTexture2DInBands(const Texture2D& texture, std::span<std::byte> out,
                                             CommandContext& command_context) {
  // The export split (plan section 4.2): each band of rows is a copy, a submission, and a wait
  // of its own, so the copy of a full-resolution image over the bus stays in the budget.
  // The host copies a band out of its staging memory while the device copies the next band
  // (#1283): one submission is still in flight, and the staging memory of a band is recycled
  // only after the host copy of the band.
  const std::size_t   row_bytes = out.size() / texture.Height();
  const std::uint32_t units =
      (texture.Height() + kVulkanDownloadBandRows - 1) / kVulkanDownloadBandRows;
  const VulkanBandKey key{VulkanBandKind::Download, row_bytes, texture.Width()};
  struct CompletedBand {
    std::size_t        offset = 0;
    std::size_t        bytes  = 0;
    VulkanStagingRange staging;
    std::uint64_t      serial = 0;
  };
  std::optional<CompletedBand> completed;

  const auto                   copy_completed = [&] {
    const VulkanStagingRange& staging = completed->staging;
    ThrowIfVulkanError(
        vmaInvalidateAllocation(allocator_, staging.allocation, staging.offset, staging.bytes),
        "vmaInvalidateAllocation");
    CopyFromStaging(out.data() + completed->offset, staging.mapped, completed->bytes);
    vulkan::NoteVulkanDownload(completed->bytes);
    command_context.RecycleStaging(completed->serial);
    completed.reset();
  };
  for (std::uint32_t first = 0; first < units;) {
    const VulkanBandPlan plan = command_context.PlanBand(*this, key, units - first);
    const std::uint32_t  row  = first * kVulkanDownloadBandRows;
    const std::uint32_t  rows =
        std::min(plan.units * kVulkanDownloadBandRows, texture.Height() - row);
    const std::size_t     bytes          = rows * row_bytes;
    const VkCommandBuffer command_buffer = BeginCommand(command_context);
    PrepareImage(texture, command_context);
    const auto staging = command_context.download_staging_.Allocate(bytes);
    const auto region  = PackedImageRegion(staging.offset, 0, static_cast<std::int32_t>(row),
                                           texture.Width(), rows);
    command_context.BeginBand(command_buffer);
    functions_->vkCmdCopyImageToBuffer(command_buffer, texture.Native(), VK_IMAGE_LAYOUT_GENERAL,
                                       staging.buffer, 1, &region);
    command_context.RecordHostReadBarrier();
    command_context.NoteWrite();
    command_context.EndBand(*this, command_buffer, key, plan, false, "download");
    SubmitRecording(command_context);
    if (completed.has_value()) {
      copy_completed();
    }
    const std::uint64_t serial = command_context.WaitSubmittedBatches();
    completed_batch_           = std::max(completed_batch_, serial);
    ++wait_count_;
    completed = CompletedBand{row * row_bytes, bytes, staging, serial};
    first += plan.units;
  }
  if (completed.has_value()) {
    copy_completed();
  }
  DestroyCompletedRetired();
}

void VulkanBackend::CopyTexture2D(const Texture2D& src, Texture2D& dst,
                                  CommandContext& command_context) {
  if (src.Empty() || dst.Empty()) {
    throw std::runtime_error("VulkanBackend::CopyTexture2D: empty texture");
  }
  if (src.Width() != dst.Width() || src.Height() != dst.Height() || src.Format() != dst.Format()) {
    throw std::runtime_error("VulkanBackend::CopyTexture2D: size or format mismatch");
  }
  const VkCommandBuffer command_buffer = BeginCommand(command_context);
  PrepareImage(src, command_context);
  PrepareImage(dst, command_context);
  VkImageCopy region{};
  region.srcSubresource = ColorLayers();
  region.dstSubresource = ColorLayers();
  region.extent         = {src.Width(), src.Height(), 1};
  functions_->vkCmdCopyImage(command_buffer, src.Native(), VK_IMAGE_LAYOUT_GENERAL, dst.Native(),
                             VK_IMAGE_LAYOUT_GENERAL, 1, &region);
  command_context.NoteWrite();
}

void VulkanBackend::CopyTexture2DRegion(const Texture2D& src, RectI rectangle, Texture2D& dst,
                                        CommandContext& command_context) {
  if (src.Empty() || dst.Empty()) {
    throw std::runtime_error("VulkanBackend::CopyTexture2DRegion: empty texture");
  }
  if (src.Format() != dst.Format()) {
    throw std::runtime_error("VulkanBackend::CopyTexture2DRegion: format mismatch");
  }
  if (rectangle.x < 0 || rectangle.y < 0 || rectangle.width <= 0 || rectangle.height <= 0 ||
      static_cast<std::int64_t>(rectangle.x) + rectangle.width > src.Width() ||
      static_cast<std::int64_t>(rectangle.y) + rectangle.height > src.Height()) {
    throw std::runtime_error("VulkanBackend::CopyTexture2DRegion: rectangle (" +
                             std::to_string(rectangle.x) + ", " + std::to_string(rectangle.y) +
                             ", " + std::to_string(rectangle.width) + " x " +
                             std::to_string(rectangle.height) + ") is not inside the source of " +
                             std::to_string(src.Width()) + " x " + std::to_string(src.Height()));
  }
  if (dst.Width() != static_cast<std::uint32_t>(rectangle.width) ||
      dst.Height() != static_cast<std::uint32_t>(rectangle.height)) {
    throw std::runtime_error(
        "VulkanBackend::CopyTexture2DRegion: the destination is not the "
        "size of the rectangle");
  }
  const VkCommandBuffer command_buffer = BeginCommand(command_context);
  PrepareImage(src, command_context);
  PrepareImage(dst, command_context);
  VkImageCopy region{};
  region.srcSubresource = ColorLayers();
  region.srcOffset      = {rectangle.x, rectangle.y, 0};
  region.dstSubresource = ColorLayers();
  region.extent         = {dst.Width(), dst.Height(), 1};
  functions_->vkCmdCopyImage(command_buffer, src.Native(), VK_IMAGE_LAYOUT_GENERAL, dst.Native(),
                             VK_IMAGE_LAYOUT_GENERAL, 1, &region);
  command_context.NoteWrite();
}

void VulkanBackend::CopyBufferToImage(const Buffer& src, std::uint32_t src_offset, Texture2D& dst,
                                      CommandContext& command_context) {
  if (src.Empty() || dst.Empty()) {
    throw std::runtime_error("VulkanBackend::CopyBufferToImage: empty resource");
  }
  if (static_cast<std::size_t>(src_offset) + dst.Bytes() > src.Bytes()) {
    throw std::runtime_error("VulkanBackend::CopyBufferToImage: range exceeds buffer");
  }
  const auto texel_bytes = TextureFormatBytesPerPixel(dst.Format());
  if (src_offset % 4 != 0 || src_offset % texel_bytes != 0) {
    throw std::runtime_error(
        "VulkanBackend::CopyBufferToImage: the offset is not a multiple of 4 and of the texel "
        "size");
  }
  const VkCommandBuffer command_buffer = BeginCommand(command_context);
  PrepareImage(dst, command_context);
  const auto region = PackedImageRegion(src_offset, 0, 0, dst.Width(), dst.Height());
  functions_->vkCmdCopyBufferToImage(command_buffer, src.Native(), dst.Native(),
                                     VK_IMAGE_LAYOUT_GENERAL, 1, &region);
  command_context.NoteWrite();
}

void VulkanBackend::CopyImageToBuffer(const Texture2D& src, Buffer& dst, std::uint32_t dst_offset,
                                      CommandContext& command_context) {
  if (src.Empty() || dst.Empty()) {
    throw std::runtime_error("VulkanBackend::CopyImageToBuffer: empty resource");
  }
  if (static_cast<std::size_t>(dst_offset) + src.Bytes() > dst.Bytes()) {
    throw std::runtime_error("VulkanBackend::CopyImageToBuffer: range exceeds buffer");
  }
  const auto texel_bytes = TextureFormatBytesPerPixel(src.Format());
  if (dst_offset % 4 != 0 || dst_offset % texel_bytes != 0) {
    throw std::runtime_error(
        "VulkanBackend::CopyImageToBuffer: the offset is not a multiple of 4 and of the texel "
        "size");
  }
  const VkCommandBuffer command_buffer = BeginCommand(command_context);
  PrepareImage(src, command_context);
  const auto region = PackedImageRegion(dst_offset, 0, 0, src.Width(), src.Height());
  functions_->vkCmdCopyImageToBuffer(command_buffer, src.Native(), VK_IMAGE_LAYOUT_GENERAL,
                                     dst.Native(), 1, &region);
  command_context.NoteWrite();
}

// ---- LUT cache and pass resources -------------------------------------------------------------

auto VulkanBackend::AcquireLut(ContentKey key, std::span<const std::byte> packed_rgba,
                               std::uint32_t edge, CommandContext& command_context)
    -> VulkanLutBinding {
  if (key.Empty() || edge <= 1 || packed_rgba.empty()) {
    return DummyLut();
  }
  return AcquireCachedBuffer(key, packed_rgba, edge, command_context);
}

auto VulkanBackend::AcquireKeyedBuffer(ContentKey key, std::span<const std::byte> bytes,
                                       CommandContext& command_context) -> VulkanLutBinding {
  if (key.Empty() || bytes.empty()) {
    throw std::runtime_error("VulkanBackend::AcquireKeyedBuffer: empty key or table");
  }
  return AcquireCachedBuffer(key, bytes, 0, command_context);
}

auto VulkanBackend::AcquireCachedBuffer(ContentKey key, std::span<const std::byte> packed_rgba,
                                        std::uint32_t edge, CommandContext& command_context)
    -> VulkanLutBinding {
  for (auto& entry : lut_cache_) {
    if (entry.key == key && entry.edge_size == edge) {
      entry.lru_tick        = ++lut_lru_clock_;
      last_lut_resource_id_ = entry.buffer.ResourceId();
      return VulkanLutBinding{entry.buffer.DeviceAddress(), entry.buffer.ResourceId(), edge};
    }
  }
  EvictLutsFor(packed_rgba.size());
  auto buffer = CreateBufferWithPriority(packed_rgba.size(), kCachePriority);
  UploadBufferRange(buffer, 0, packed_rgba, command_context);
  lut_upload_bytes_ += packed_rgba.size();
  LutCacheEntry entry;
  entry.key       = key;
  entry.edge_size = edge;
  entry.lru_tick  = ++lut_lru_clock_;
  entry.buffer    = std::move(buffer);
  lut_cache_bytes_ += entry.buffer.Bytes();
  lut_cache_.push_back(std::move(entry));
  const auto& stored    = lut_cache_.back().buffer;
  last_lut_resource_id_ = stored.ResourceId();
  return VulkanLutBinding{stored.DeviceAddress(), stored.ResourceId(), edge};
}

void VulkanBackend::EvictLutsFor(std::size_t incoming) {
  if (lut_byte_budget_ == 0) {
    return;
  }
  // A recording that uses an entry keeps it: Reset gives the buffer back by the lifetime rule.
  while (!lut_cache_.empty() && lut_cache_bytes_ + incoming > lut_byte_budget_) {
    const auto oldest = std::min_element(
        lut_cache_.begin(), lut_cache_.end(),
        [](const LutCacheEntry& a, const LutCacheEntry& b) { return a.lru_tick < b.lru_tick; });
    lut_cache_bytes_ -= oldest->buffer.Bytes();
    lut_cache_.erase(oldest);
  }
}

auto VulkanBackend::DummyLut() -> VulkanLutBinding {
  if (dummy_lut_.Empty()) {
    dummy_lut_ = CreateBuffer(16);
  }
  return VulkanLutBinding{dummy_lut_.DeviceAddress(), dummy_lut_.ResourceId(), 0};
}

void VulkanBackend::SetLutByteBudget(std::size_t bytes) {
  lut_byte_budget_ = bytes;
  EvictLutsFor(0);
}

auto VulkanBackend::DummyStorageImage(TextureFormat format) -> const Texture2D& {
  Texture2D* image = nullptr;
  if (format == TextureFormat::Rgba32f) {
    image = &dummy_rgba32f_image_;
  } else if (format == TextureFormat::R8) {
    image = &dummy_r8_image_;
  } else {
    throw std::invalid_argument(
        std::string("VulkanBackend::DummyStorageImage: no dummy image of ") +
        TextureFormatName(format));
  }
  if (image->Empty()) {
    *image = CreateTexture2D(1, 1, format);
  }
  return *image;
}

// ---- Submission -----------------------------------------------------------------------------

void VulkanBackend::SubmitRecording(CommandContext& command_context) {
  if (!command_context.IsRecording()) {
    return;
  }
  // The export split has one submission in flight (plan section 4.2): the batches of the queue
  // complete before the next one goes to it.
  if (command_context.ExportSplitEnabled() && command_context.SubmittedBatchCount() > 0) {
    WaitBatches(command_context);
  }
  initialized_images_.reserve(initialized_images_.size() +
                              command_context.recorded_layouts_.size());
  const auto initialized = command_context.SubmitRecording(issued_batch_ + 1);
  ++issued_batch_;
  initialized_images_.insert(initialized.begin(), initialized.end());
  ++submit_count_;
}

void VulkanBackend::WaitBatches(CommandContext& command_context) {
  const std::uint64_t serial = command_context.WaitSubmittedBatches();
  if (serial != 0) {
    completed_batch_ = std::max(completed_batch_, serial);
    ++wait_count_;
    command_context.RecycleStaging(serial);
  }
  DestroyCompletedRetired();
}

void VulkanBackend::Submit(CommandContext& command_context) {
  SubmitRecording(command_context);
  in_flight_submission_ = command_context.SubmissionId();
}

void VulkanBackend::Wait(CommandContext& command_context) {
  SubmitRecording(command_context);
  WaitBatches(command_context);
  if (in_flight_submission_ != 0) {
    completed_submission_ = in_flight_submission_;
    in_flight_submission_ = 0;
  }
}

void VulkanBackend::SynchronizeRecordedWork(CommandContext& command_context) {
  SubmitRecording(command_context);
  WaitBatches(command_context);
}

void VulkanBackend::ResetCounters() {
  malloc_count_         = 0;
  free_count_           = 0;
  buffer_create_count_  = 0;
  texture_create_count_ = 0;
  submit_count_         = 0;
  wait_count_           = 0;
  h2d_copy_count_       = 0;
  h2d_bytes_            = 0;
  d2h_copy_count_       = 0;
  lut_upload_bytes_     = 0;
  kept_reuse_count_     = 0;
  last_h2d_ranges_.clear();
  last_texture_rectangles_.clear();
}

}  // namespace altraw
