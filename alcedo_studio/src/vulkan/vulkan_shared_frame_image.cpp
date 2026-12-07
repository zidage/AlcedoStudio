//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "vulkan/vulkan_shared_frame_image.hpp"

#include <stdexcept>
#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// volk.h defines VK_NO_PROTOTYPES: the header gives the structures and the function types only.
#include <vulkan/vulkan_win32.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

#include "vulkan/vulkan_result.hpp"

#if defined(__APPLE__)
// After volk.h (vulkan_shared_frame_image.hpp): the VK_EXT_metal_objects structures.
#include <vulkan/vulkan_metal.h>
#endif

namespace alcedo::vulkan {
namespace {

// The handle of the frame image memory that the pipeline device exports and the display device
// imports: a Win32 handle on Windows, a file descriptor on Linux.
#if defined(_WIN32)
[[maybe_unused]] constexpr VkExternalMemoryHandleTypeFlagBits kHandleType =
    VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
using FrameMemoryHandle = HANDLE;
constexpr FrameMemoryHandle kNoFrameMemoryHandle = nullptr;
void CloseFrameMemoryHandle(FrameMemoryHandle handle) { CloseHandle(handle); }
#elif defined(__linux__)
[[maybe_unused]] constexpr VkExternalMemoryHandleTypeFlagBits kHandleType =
    VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
using FrameMemoryHandle = int;
constexpr FrameMemoryHandle kNoFrameMemoryHandle = -1;
void CloseFrameMemoryHandle(FrameMemoryHandle handle) { ::close(handle); }
#endif

auto FrameImageCreateInfo(std::uint32_t width, std::uint32_t height, const void* external)
    -> VkImageCreateInfo {
  VkImageCreateInfo info{};
  info.sType       = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  info.pNext       = external;
  info.imageType   = VK_IMAGE_TYPE_2D;
  info.format      = VK_FORMAT_R32G32B32A32_SFLOAT;
  info.extent      = {width, height, 1};
  info.mipLevels   = 1;
  info.arrayLayers = 1;
  info.samples     = VK_SAMPLE_COUNT_1_BIT;
  info.tiling      = VK_IMAGE_TILING_OPTIMAL;
  info.usage       = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_SAMPLED_BIT;
  info.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  return info;
}

/// Creates @ref VulkanSharedFrameImage::pipeline_image with @p create_next in its create info, and
/// binds it to a dedicated device-local allocation (memory priority 0.8 when the device has it).
/// On failure the caller destroys @p image.
void CreateBoundPipelineImage(VulkanContext& context, VulkanSharedFrameImage& image,
                              const void* create_next) {
  const auto&    pipeline        = context.PipelineDeviceFunctions();
  const VkDevice pipeline_device = context.PipelineQueue().device;
  const auto     create          = FrameImageCreateInfo(image.width, image.height, create_next);
  ThrowIfVulkanError(
      pipeline.vkCreateImage(pipeline_device, &create, nullptr, &image.pipeline_image),
      "vkCreateImage (frame image, pipeline device)");
  VkMemoryRequirements requirements{};
  pipeline.vkGetImageMemoryRequirements(pipeline_device, image.pipeline_image, &requirements);
  image.bytes = requirements.size;

  VkMemoryDedicatedAllocateInfo dedicated{};
  dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
  dedicated.image = image.pipeline_image;
  VkMemoryPriorityAllocateInfoEXT priority{};
  priority.sType    = VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT;
  priority.pNext    = &dedicated;
  priority.priority = 0.8F;
  VkMemoryAllocateInfo allocate{};
  allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocate.pNext = context.PipelineMemoryPriorityEnabled() ? static_cast<const void*>(&priority)
                                                           : static_cast<const void*>(&dedicated);
  allocate.allocationSize = requirements.size;
  allocate.memoryTypeIndex =
      context.FindMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  ThrowIfVulkanError(
      pipeline.vkAllocateMemory(pipeline_device, &allocate, nullptr, &image.pipeline_memory),
      "vkAllocateMemory (frame image, " + std::to_string(requirements.size) + " bytes)");
  ThrowIfVulkanError(
      pipeline.vkBindImageMemory(pipeline_device, image.pipeline_image, image.pipeline_memory, 0),
      "vkBindImageMemory (frame image, pipeline device)");
}

}  // namespace

auto CreateVulkanPipelineFrameImage(VulkanContext& context, std::uint32_t width,
                                    std::uint32_t height) -> VulkanSharedFrameImage {
  if (width == 0 || height == 0) {
    throw std::runtime_error("Vulkan frame image: the size is empty.");
  }
  VulkanSharedFrameImage image;
  image.width  = width;
  image.height = height;
  try {
    CreateBoundPipelineImage(context, image, nullptr);
  } catch (...) {
    DestroyVulkanSharedFrameImage(context, image);
    throw;
  }
  return image;
}

auto CreateVulkanSharedFrameImage(VulkanContext& context, std::uint32_t width, std::uint32_t height)
    -> VulkanSharedFrameImage {
  if (!context.HasEditorDisplay()) {
    throw std::runtime_error("Vulkan frame image: the context has no editor display.");
  }
  if (width == 0 || height == 0) {
    throw std::runtime_error("Vulkan frame image: the size is empty.");
  }
#if defined(__APPLE__)
  VulkanSharedFrameImage image;
  image.width  = width;
  image.height = height;
  try {
    // MoltenVK keeps the MTLTexture of an image exportable only when the create info asks for it.
    VkExportMetalObjectCreateInfoEXT export_texture{};
    export_texture.sType            = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT;
    export_texture.exportObjectType = VK_EXPORT_METAL_OBJECT_TYPE_METAL_TEXTURE_BIT_EXT;
    CreateBoundPipelineImage(context, image, &export_texture);
    // MoltenVK creates the texture at the bind: the export comes after it.
    image.metal_texture = context.ExportMetalTexture(image.pipeline_image);
  } catch (...) {
    DestroyVulkanSharedFrameImage(context, image);
    throw;
  }
  return image;
#elif defined(_WIN32) || defined(__linux__)
  const auto&            pipeline        = context.PipelineDeviceFunctions();
  const auto&            display         = context.DisplayDeviceFunctions();
  const VkDevice         pipeline_device = context.PipelineQueue().device;
  const VkDevice         display_device  = context.DisplayQueue().device;
  VulkanSharedFrameImage image;
  image.width              = width;
  image.height             = height;
  FrameMemoryHandle handle = kNoFrameMemoryHandle;
  try {
    VkExternalMemoryImageCreateInfo external{};
    external.sType       = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    external.handleTypes = kHandleType;
    const auto create    = FrameImageCreateInfo(width, height, &external);

    ThrowIfVulkanError(
        pipeline.vkCreateImage(pipeline_device, &create, nullptr, &image.pipeline_image),
        "vkCreateImage (frame image, pipeline device)");
    VkMemoryRequirements requirements{};
    pipeline.vkGetImageMemoryRequirements(pipeline_device, image.pipeline_image, &requirements);
    image.bytes = requirements.size;

    VkMemoryDedicatedAllocateInfo dedicated{};
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedicated.image = image.pipeline_image;
    VkMemoryPriorityAllocateInfoEXT priority{};
    priority.sType    = VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT;
    priority.pNext    = &dedicated;
    priority.priority = 0.8F;
    VkExportMemoryAllocateInfo export_info{};
    export_info.sType       = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
    export_info.pNext       = context.PipelineMemoryPriorityEnabled()
                                  ? static_cast<const void*>(&priority)
                                  : static_cast<const void*>(&dedicated);
    export_info.handleTypes = kHandleType;
    VkMemoryAllocateInfo allocate{};
    allocate.sType          = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate.pNext          = &export_info;
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex =
        context.FindMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    ThrowIfVulkanError(
        pipeline.vkAllocateMemory(pipeline_device, &allocate, nullptr, &image.pipeline_memory),
        "vkAllocateMemory (frame image, " + std::to_string(requirements.size) + " bytes)");
    ThrowIfVulkanError(
        pipeline.vkBindImageMemory(pipeline_device, image.pipeline_image, image.pipeline_memory, 0),
        "vkBindImageMemory (frame image, pipeline device)");

#if defined(_WIN32)
    const auto get_handle = reinterpret_cast<PFN_vkGetMemoryWin32HandleKHR>(
        vkGetDeviceProcAddr(pipeline_device, "vkGetMemoryWin32HandleKHR"));
    if (get_handle == nullptr) {
      throw std::runtime_error("Vulkan frame image: vkGetMemoryWin32HandleKHR is absent.");
    }
    VkMemoryGetWin32HandleInfoKHR handle_info{};
    handle_info.sType      = VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR;
    handle_info.memory     = image.pipeline_memory;
    handle_info.handleType = kHandleType;
    ThrowIfVulkanError(get_handle(pipeline_device, &handle_info, &handle),
                       "vkGetMemoryWin32HandleKHR (frame image)");
#else
    const auto get_handle = reinterpret_cast<PFN_vkGetMemoryFdKHR>(
        vkGetDeviceProcAddr(pipeline_device, "vkGetMemoryFdKHR"));
    if (get_handle == nullptr) {
      throw std::runtime_error("Vulkan frame image: vkGetMemoryFdKHR is absent.");
    }
    VkMemoryGetFdInfoKHR handle_info{};
    handle_info.sType      = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
    handle_info.memory     = image.pipeline_memory;
    handle_info.handleType = kHandleType;
    ThrowIfVulkanError(get_handle(pipeline_device, &handle_info, &handle),
                       "vkGetMemoryFdKHR (frame image)");
#endif

    ThrowIfVulkanError(
        display.vkCreateImage(display_device, &create, nullptr, &image.display_image),
        "vkCreateImage (frame image, display device)");
    VkMemoryRequirements display_requirements{};
    display.vkGetImageMemoryRequirements(display_device, image.display_image,
                                         &display_requirements);
    VkMemoryDedicatedAllocateInfo display_dedicated{};
    display_dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    display_dedicated.image = image.display_image;
#if defined(_WIN32)
    VkImportMemoryWin32HandleInfoKHR import_info{};
    import_info.sType      = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR;
    import_info.pNext      = &display_dedicated;
    import_info.handleType = kHandleType;
    import_info.handle     = handle;
#else
    VkImportMemoryFdInfoKHR import_info{};
    import_info.sType      = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
    import_info.pNext      = &display_dedicated;
    import_info.handleType = kHandleType;
    import_info.fd         = handle;
#endif
    VkMemoryAllocateInfo display_allocate{};
    display_allocate.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    display_allocate.pNext           = &import_info;
    display_allocate.allocationSize  = display_requirements.size;
    display_allocate.memoryTypeIndex = context.FindMemoryType(display_requirements.memoryTypeBits,
                                                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    ThrowIfVulkanError(
        display.vkAllocateMemory(display_device, &display_allocate, nullptr, &image.display_memory),
        "vkAllocateMemory (frame image import, display device)");
#if defined(_WIN32)
    // An OPAQUE_WIN32 import does not take the handle: the application closes it.
    CloseFrameMemoryHandle(handle);
#endif
    // An OPAQUE_FD import that succeeds takes the file descriptor: the application must not
    // close it.
    handle = kNoFrameMemoryHandle;
    ThrowIfVulkanError(
        display.vkBindImageMemory(display_device, image.display_image, image.display_memory, 0),
        "vkBindImageMemory (frame image, display device)");
  } catch (...) {
    if (handle != kNoFrameMemoryHandle) {
      CloseFrameMemoryHandle(handle);
    }
    DestroyVulkanSharedFrameImage(context, image);
    throw;
  }
  return image;
#else
  throw std::runtime_error(
      "Vulkan frame image: the editor display is Windows, macOS, and Linux only.");
#endif
}

void DestroyVulkanSharedFrameImage(VulkanContext& context, VulkanSharedFrameImage& image) noexcept {
  const auto& pipeline = context.PipelineDeviceFunctions();
  const auto& display  = context.DisplayDeviceFunctions();
  if (image.display_image != VK_NULL_HANDLE) {
    display.vkDestroyImage(context.DisplayQueue().device, image.display_image, nullptr);
  }
  if (image.display_memory != VK_NULL_HANDLE) {
    display.vkFreeMemory(context.DisplayQueue().device, image.display_memory, nullptr);
  }
  if (image.pipeline_image != VK_NULL_HANDLE) {
    pipeline.vkDestroyImage(context.PipelineQueue().device, image.pipeline_image, nullptr);
  }
  if (image.pipeline_memory != VK_NULL_HANDLE) {
    pipeline.vkFreeMemory(context.PipelineQueue().device, image.pipeline_memory, nullptr);
  }
  image = {};
}

}  // namespace alcedo::vulkan
