//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// alcedo-vulkan-pipeline-probe: creates the compute pipeline of each kernel of VulkanKernelCatalog
// on one Vulkan device, through the shader module registry and the pipeline cache of the product.
//
// It exists for drivers that this computer cannot run a render on: the AMD Windows driver
// (amdvlk64.dll) with AMDVLK_NULL_GPU, and Mesa with RADV_FORCE_FAMILY. These devices compile a
// pipeline with the compiler of the driver, and have no queue family that VulkanContext accepts.
// scripts/gpu_driver_check/vulkan_driver_check.py starts this program and reads its output.
//
// Output, one line for each step (flushed, so the last line names the kernel of a crash):
//   probe.device name="..." vendor=0x1002 device=0x7550 api=1.4.359 kernels=<folder>
//   probe.kernel.begin <index> <kernel>
//   probe.kernel.ok <index> <kernel> ms=<time>
//   probe.kernel.error <index> <kernel> <message>
//   probe.done ok=<count> error=<count>
// --isa <folder> writes <kernel>.s (the disassembly of the driver) and <kernel>.elf (the code
// object, for llvm-objdump) of each pipeline through VK_AMD_shader_info; --kernel <name part>
// limits the run to the catalog kernels with that text in their name.
// Exit code: 0 when each pipeline was created, 1 for a kernel error, 2 for a setup error, and
// the exception code for a crash.

#include <volk.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "vulkan/vulkan_compute_pipeline_cache.hpp"
#include "vulkan/vulkan_kernel_catalog.hpp"
#include "vulkan/vulkan_kernel_inventory.hpp"
#include "vulkan/vulkan_shader_module_registry.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

namespace vk = alcedo::vulkan;

struct ProbeOptions {
  std::string           device_filter;
  std::filesystem::path kernel_folder;
  std::size_t           first_index  = 0;
  bool                  list_devices = false;
  // --isa: the folder of <kernel>.s (the disassembly of the driver) and <kernel>.elf (the code
  // object) of each pipeline, through VK_AMD_shader_info. Empty for none.
  std::filesystem::path isa_folder;
  // --kernel: only the catalog kernels with this text in their name. Empty for all.
  std::string           kernel_filter;
};

void Check(VkResult result, const char* call) {
  if (result != VK_SUCCESS) {
    throw std::runtime_error(std::string(call) + " failed with VkResult " +
                             std::to_string(static_cast<int>(result)));
  }
}

auto ParseOptions(int argc, char** argv) -> ProbeOptions {
  ProbeOptions options;
  for (int i = 1; i < argc; ++i) {
    const std::string_view argument = argv[i];
    const auto             value    = [&]() -> std::string {
      if (i + 1 >= argc) {
        throw std::runtime_error("Missing value of " + std::string(argument));
      }
      return argv[++i];
    };
    if (argument == "--device") {
      options.device_filter = value();
    } else if (argument == "--kernels") {
      options.kernel_folder = std::filesystem::path(value());
    } else if (argument == "--first") {
      options.first_index = static_cast<std::size_t>(std::stoull(value()));
    } else if (argument == "--list-devices") {
      options.list_devices = true;
    } else if (argument == "--isa") {
      options.isa_folder = std::filesystem::path(value());
    } else if (argument == "--kernel") {
      options.kernel_filter = value();
    } else {
      throw std::runtime_error(
          "Usage: alcedo-vulkan-pipeline-probe [--list-devices] [--device <name part>] "
          "[--kernels <folder>] [--first <catalog index>] [--kernel <name part>] "
          "[--isa <folder>]");
    }
  }
  return options;
}

auto ApiVersionText(uint32_t version) -> std::string {
  return std::to_string(VK_API_VERSION_MAJOR(version)) + "." +
         std::to_string(VK_API_VERSION_MINOR(version)) + "." +
         std::to_string(VK_API_VERSION_PATCH(version));
}

auto HasExtension(const std::vector<VkExtensionProperties>& extensions, const char* name) -> bool {
  return std::any_of(extensions.begin(), extensions.end(), [name](const auto& extension) {
    return std::string_view(extension.extensionName) == name;
  });
}

// Writes the VK_AMD_shader_info data of type @p type of the compute stage of @p pipeline to @p path.
void WriteShaderInfo(VkDevice device, const VolkDeviceTable& functions, VkPipeline pipeline,
                     VkShaderInfoTypeAMD type, const std::filesystem::path& path) {
  std::size_t size = 0;
  Check(functions.vkGetShaderInfoAMD(device, pipeline, VK_SHADER_STAGE_COMPUTE_BIT, type, &size,
                                     nullptr),
        "vkGetShaderInfoAMD");
  std::vector<char> data(size);
  Check(functions.vkGetShaderInfoAMD(device, pipeline, VK_SHADER_STAGE_COMPUTE_BIT, type, &size,
                                     data.data()),
        "vkGetShaderInfoAMD");
  std::FILE* file = std::fopen(path.string().c_str(), "wb");
  if (file == nullptr) {
    throw std::runtime_error("Cannot write " + path.string());
  }
  std::fwrite(data.data(), 1, size, file);
  std::fclose(file);
}

#ifdef _WIN32
// Prints the module and the offset of the fault, then ends the process with the exception code:
// no error dialog waits for a user, and the caller reads the kernel from the last begin line.
auto WINAPI OnUnhandledException(EXCEPTION_POINTERS* pointers) -> LONG {
  const auto  code    = pointers->ExceptionRecord->ExceptionCode;
  const auto* address = static_cast<const unsigned char*>(pointers->ExceptionRecord->ExceptionAddress);
  HMODULE     module  = nullptr;
  char        name[MAX_PATH] = "?";
  std::size_t offset         = 0;
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCSTR>(address), &module) != 0) {
    GetModuleFileNameA(module, name, MAX_PATH);
    offset = static_cast<std::size_t>(address - reinterpret_cast<const unsigned char*>(module));
  }
  std::printf("probe.crash code=0x%08lx module=%s offset=0x%zx\n", code, name, offset);
  std::fflush(stdout);
  TerminateProcess(GetCurrentProcess(), code);
  return EXCEPTION_EXECUTE_HANDLER;
}
#endif

auto Run(const ProbeOptions& options) -> int {
  Check(volkInitialize(), "volkInitialize (load the Vulkan loader)");

  VkApplicationInfo application{};
  application.sType            = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  application.pApplicationName = "alcedo-vulkan-pipeline-probe";
  application.apiVersion       = VK_API_VERSION_1_3;
  VkInstanceCreateInfo instance_info{};
  instance_info.sType            = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  instance_info.pApplicationInfo = &application;
  VkInstance instance            = VK_NULL_HANDLE;
  Check(vkCreateInstance(&instance_info, nullptr, &instance), "vkCreateInstance");
  volkLoadInstanceOnly(instance);

  uint32_t device_count = 0;
  Check(vkEnumeratePhysicalDevices(instance, &device_count, nullptr), "vkEnumeratePhysicalDevices");
  std::vector<VkPhysicalDevice> devices(device_count);
  if (device_count > 0) {
    const VkResult result = vkEnumeratePhysicalDevices(instance, &device_count, devices.data());
    if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
      Check(result, "vkEnumeratePhysicalDevices");
    }
    devices.resize(device_count);
  }

  VkPhysicalDevice           selected = VK_NULL_HANDLE;
  VkPhysicalDeviceProperties selected_properties{};
  for (const VkPhysicalDevice device : devices) {
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(device, &properties);
    if (options.list_devices) {
      std::cout << "probe.available name=\"" << properties.deviceName << "\" vendor=0x" << std::hex
                << properties.vendorID << " device=0x" << properties.deviceID << std::dec
                << " api=" << ApiVersionText(properties.apiVersion) << std::endl;
      continue;
    }
    if (selected == VK_NULL_HANDLE &&
        std::string_view(properties.deviceName).find(options.device_filter) !=
            std::string_view::npos) {
      selected            = device;
      selected_properties = properties;
    }
  }
  if (options.list_devices) {
    vkDestroyInstance(instance, nullptr);
    return 0;
  }
  if (selected == VK_NULL_HANDLE) {
    throw std::runtime_error("No Vulkan device has '" + options.device_filter + "' in its name (" +
                             std::to_string(devices.size()) + " devices)");
  }

  uint32_t extension_count = 0;
  Check(vkEnumerateDeviceExtensionProperties(selected, nullptr, &extension_count, nullptr),
        "vkEnumerateDeviceExtensionProperties");
  std::vector<VkExtensionProperties> device_extensions(extension_count);
  Check(vkEnumerateDeviceExtensionProperties(selected, nullptr, &extension_count,
                                             device_extensions.data()),
        "vkEnumerateDeviceExtensionProperties");
  if (!HasExtension(device_extensions, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)) {
    throw std::runtime_error("The device has no VK_KHR_push_descriptor");
  }

  uint32_t family_count = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(selected, &family_count, nullptr);
  std::vector<VkQueueFamilyProperties> families(family_count);
  vkGetPhysicalDeviceQueueFamilyProperties(selected, &family_count, families.data());
  // A null device of a driver can have no queue family (AMDVLK_NULL_GPU). The probe submits no
  // work, so it then creates the device without a queue.
  for (const auto& family : families) {
    std::cout << "probe.queue_family flags=0x" << std::hex << family.queueFlags << std::dec
              << " queues=" << family.queueCount
              << " timestamp_bits=" << family.timestampValidBits << std::endl;
  }
  const auto compute_family =
      std::find_if(families.begin(), families.end(), [](const VkQueueFamilyProperties& family) {
        return (family.queueFlags & VK_QUEUE_COMPUTE_BIT) != 0 && family.queueCount > 0;
      });
  const bool has_queue = compute_family != families.end();
  if (!has_queue) {
    std::cout << "probe.queue_family none: the device is created without a queue" << std::endl;
  }

  // The features that the pipeline device of VulkanContext turns on, and that a kernel can use.
  VkPhysicalDeviceVulkan13Features features13{};
  features13.sType            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
  features13.synchronization2 = VK_TRUE;
  VkPhysicalDeviceVulkan12Features features12{};
  features12.sType               = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
  features12.pNext               = &features13;
  features12.bufferDeviceAddress = VK_TRUE;
  features12.scalarBlockLayout   = VK_TRUE;
  VkPhysicalDeviceFeatures2 features{};
  features.sType                = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  features.pNext                = &features12;
  features.features.shaderInt64 = VK_TRUE;

  const float             priority = 1.0F;
  VkDeviceQueueCreateInfo queue_info{};
  queue_info.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
  queue_info.queueFamilyIndex =
      has_queue ? static_cast<uint32_t>(compute_family - families.begin()) : 0U;
  queue_info.queueCount       = 1;
  queue_info.pQueuePriorities = &priority;
  std::vector<const char*> extension_names = {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME};
  if (!options.isa_folder.empty()) {
    if (!HasExtension(device_extensions, VK_AMD_SHADER_INFO_EXTENSION_NAME)) {
      throw std::runtime_error("--isa needs VK_AMD_shader_info, which the device does not have");
    }
    extension_names.push_back(VK_AMD_SHADER_INFO_EXTENSION_NAME);
    std::filesystem::create_directories(options.isa_folder);
  }
  VkDeviceCreateInfo device_info{};
  device_info.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  device_info.pNext                   = &features;
  device_info.queueCreateInfoCount    = has_queue ? 1U : 0U;
  device_info.pQueueCreateInfos       = has_queue ? &queue_info : nullptr;
  device_info.enabledExtensionCount   = static_cast<uint32_t>(extension_names.size());
  device_info.ppEnabledExtensionNames = extension_names.data();
  VkDevice device                     = VK_NULL_HANDLE;
  Check(vkCreateDevice(selected, &device_info, nullptr, &device), "vkCreateDevice");
  VolkDeviceTable functions{};
  volkLoadDeviceTable(&functions, device);

  vk::VulkanKernelFolderCandidates candidates = vk::VulkanKernelFolderCandidatesOfThisProcess();
  if (!options.kernel_folder.empty()) {
    candidates.packaged_folders = {options.kernel_folder};
    candidates.build_folder     = options.kernel_folder;
  }

  int ok_count    = 0;
  int error_count = 0;
  {
    vk::VulkanShaderModuleRegistry       modules(device, functions, candidates);
    vk::VulkanComputePipelineCacheDevice cache_device;
    cache_device.device                  = device;
    cache_device.functions               = &functions;
    cache_device.identity.vendor_id      = selected_properties.vendorID;
    cache_device.identity.device_id      = selected_properties.deviceID;
    cache_device.max_push_constant_bytes = selected_properties.limits.maxPushConstantsSize;
    std::copy(std::begin(selected_properties.pipelineCacheUUID),
              std::end(selected_properties.pipelineCacheUUID),
              cache_device.identity.pipeline_cache_uuid.begin());
    // No cache file: each pipeline goes through the compiler of the driver.
    vk::VulkanComputePipelineCache pipelines(cache_device, modules, std::filesystem::path());

    std::cout << "probe.device name=\"" << selected_properties.deviceName << "\" vendor=0x"
              << std::hex << selected_properties.vendorID << " device=0x"
              << selected_properties.deviceID << std::dec
              << " api=" << ApiVersionText(selected_properties.apiVersion)
              << " kernels=" << modules.Folder().folder.string() << std::endl;

    const auto catalog = vk::VulkanKernelCatalog();
    for (std::size_t index = options.first_index; index < catalog.size(); ++index) {
      const auto& descriptor = catalog[index];
      if (descriptor.kernel.find(options.kernel_filter) == std::string::npos) {
        continue;
      }
      std::cout << "probe.kernel.begin " << index << " " << descriptor.kernel << std::endl;
      const auto start = std::chrono::steady_clock::now();
      try {
        const auto& pipeline = pipelines.Pipeline(descriptor);
        const auto  elapsed  = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start);
        if (!options.isa_folder.empty()) {
          WriteShaderInfo(device, functions, pipeline.pipeline, VK_SHADER_INFO_TYPE_DISASSEMBLY_AMD,
                          options.isa_folder / (descriptor.kernel + ".s"));
          WriteShaderInfo(device, functions, pipeline.pipeline, VK_SHADER_INFO_TYPE_BINARY_AMD,
                          options.isa_folder / (descriptor.kernel + ".elf"));
        }
        std::cout << "probe.kernel.ok " << index << " " << descriptor.kernel
                  << " ms=" << elapsed.count() << std::endl;
        ++ok_count;
      } catch (const std::exception& error) {
        std::cout << "probe.kernel.error " << index << " " << descriptor.kernel << " "
                  << error.what() << std::endl;
        ++error_count;
      }
    }
  }
  functions.vkDestroyDevice(device, nullptr);
  vkDestroyInstance(instance, nullptr);
  std::cout << "probe.done ok=" << ok_count << " error=" << error_count << std::endl;
  return error_count == 0 ? 0 : 1;
}

}  // namespace

auto main(int argc, char** argv) -> int {
#ifdef _WIN32
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  SetUnhandledExceptionFilter(&OnUnhandledException);
#endif
  try {
    return Run(ParseOptions(argc, argv));
  } catch (const std::exception& error) {
    std::cout << "probe.setup.error " << error.what() << std::endl;
    return 2;
  }
}
