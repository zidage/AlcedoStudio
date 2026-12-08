//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "vulkan/vulkan_context.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#if defined(__APPLE__)
#include <dlfcn.h>
#include <mach-o/dyld.h>
#endif

#include <filesystem>

#include "utils/logging/log.hpp"
#include "vulkan/vulkan_api_counters.hpp"
#include "vulkan/vulkan_device_selection.hpp"
#include "vulkan/vulkan_pipeline_cache_store.hpp"
#include "vulkan/vulkan_requirements.hpp"
#include "vulkan/vulkan_result.hpp"
#include "vulkan/vulkan_test_fault.hpp"

#if defined(__APPLE__)
// The structures and function types of VK_EXT_metal_objects. volk.h (through vulkan_context.hpp)
// comes first: included before it, this header would add the Metal functions to the volk device
// table of this file only.
#include <vulkan/vulkan_metal.h>
#endif

namespace alcedo::vulkan {
namespace {

constexpr const char* kValidationLayerName = "VK_LAYER_KHRONOS_validation";

/// The folder of `SetProcessPipelineCacheFolder`.
struct ProcessPipelineCacheFolder {
  std::mutex            mutex;
  std::filesystem::path folder;
};

auto PipelineCacheFolderOfProcess() -> ProcessPipelineCacheFolder& {
  static ProcessPipelineCacheFolder value;
  return value;
}
// The Win32 names: volk is built without VK_USE_PLATFORM_WIN32_KHR, so the Win32 extension
// headers and their name macros are not included.
constexpr const char* kWin32SurfaceExtensionName        = "VK_KHR_win32_surface";
constexpr const char* kExternalMemoryWin32ExtensionName = "VK_KHR_external_memory_win32";
// Linux: the window surfaces of the Qt platform plugins (Wayland, XCB), and the file descriptor
// form of the frame image memory.
[[maybe_unused]] constexpr const char* kWaylandSurfaceExtensionName = "VK_KHR_wayland_surface";
[[maybe_unused]] constexpr const char* kXcbSurfaceExtensionName     = "VK_KHR_xcb_surface";
[[maybe_unused]] constexpr const char* kExternalMemoryFdExtensionName =
    "VK_KHR_external_memory_fd";
// The external memory extension of the frame images that the pipeline device shares with the
// display device (decision B5).
#if defined(_WIN32)
[[maybe_unused]] constexpr const char* kFrameImageMemoryExtensionName =
    kExternalMemoryWin32ExtensionName;
#else
[[maybe_unused]] constexpr const char* kFrameImageMemoryExtensionName =
    kExternalMemoryFdExtensionName;
#endif
/// Export of the Metal objects behind Vulkan objects (MoltenVK, phase VK24).
[[maybe_unused]] constexpr const char* kMetalObjectsExtensionName = "VK_EXT_metal_objects";
/// `vkGetPhysicalDeviceWin32PresentationSupportKHR` of `VK_KHR_win32_surface`.
using GetWin32PresentationSupport = VkBool32(VKAPI_PTR*)(VkPhysicalDevice, uint32_t);

#if defined(__APPLE__)
/// The MoltenVK library of an application bundle: Contents/Frameworks/libMoltenVK.dylib next to
/// Contents/MacOS. The macOS package has no Vulkan loader: MoltenVK is the driver, and it exports
/// `vkGetInstanceProcAddr` as a loader does (phase VK24). Empty outside a bundle.
auto BundledMoltenVk() -> std::filesystem::path {
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string executable(size, '\0');
  if (size == 0 || _NSGetExecutablePath(executable.data(), &size) != 0) {
    return {};
  }
  executable.resize(std::char_traits<char>::length(executable.c_str()));
  std::error_code ec;
  const auto      library =
      std::filesystem::path(executable).parent_path() / ".." / "Frameworks" / "libMoltenVK.dylib";
  return std::filesystem::is_regular_file(library, ec) ? library : std::filesystem::path{};
}

/// The Vulkan loader files that macOS can have outside the dlopen search path: the Homebrew
/// loader (Apple silicon, then Intel). dlopen of a bare file name does not search them, so
/// volkInitialize does not find them.
auto MacVulkanLoaderCandidates() -> std::vector<std::filesystem::path> {
  return {"/opt/homebrew/lib/libvulkan.1.dylib", "/usr/local/lib/libvulkan.1.dylib"};
}

/// Loads @p library and gives its `vkGetInstanceProcAddr` to volk. False when either fails. The
/// library stays loaded for the lifetime of the process, as the loader that volkInitialize loads
/// does until volkFinalize.
auto LoadVulkanLibraryIntoVolk(const std::filesystem::path& library) -> bool {
  void* handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (handle == nullptr) {
    return false;
  }
  auto* get_instance_proc_addr =
      reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(handle, "vkGetInstanceProcAddr"));
  if (get_instance_proc_addr == nullptr) {
    dlclose(handle);
    return false;
  }
  volkInitializeCustom(get_instance_proc_addr);
  return true;
}
#endif

/// Loads the Vulkan loader into volk. Throws with the names that were tried when no loader loads.
void InitializeVulkanLoader() {
#if defined(__APPLE__)
  // A package uses its own MoltenVK, so a Vulkan SDK of the computer does not change the driver.
  if (const auto bundled = BundledMoltenVk();
      !bundled.empty() && LoadVulkanLibraryIntoVolk(bundled)) {
    return;
  }
#endif
  const VkResult result = volkInitialize();
  if (result == VK_SUCCESS) {
    return;
  }
#if defined(__APPLE__)
  std::string tried = "the dlopen search path";
  for (const auto& candidate : MacVulkanLoaderCandidates()) {
    tried += ", " + candidate.string();
    if (LoadVulkanLibraryIntoVolk(candidate)) {
      return;
    }
  }
  throw std::runtime_error("Vulkan: no Vulkan loader was found (tried " + tried + ").");
#else
  ThrowIfVulkanError(result, "volkInitialize (load the Vulkan loader)");
#endif
}

auto IsInstanceExtensionAvailable(const char* extension_name) -> bool {
  uint32_t count = 0;
  vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> extensions(count);
  vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data());
  extensions.resize(count);
  return std::any_of(extensions.begin(), extensions.end(),
                     [extension_name](const VkExtensionProperties& extension) {
                       return std::string_view(extension.extensionName) == extension_name;
                     });
}

std::atomic<uint64_t> g_validation_error_count{0};

/// The slot of the process context and its lock.
struct ContextSlot {
  std::mutex                     mutex;
  std::unique_ptr<VulkanContext> context;
};

/// The slot is never destroyed: a context that the process does not destroy with
/// `VulkanContext::Destroy` stays until the process ends, and the driver releases it. A static
/// destructor would make Vulkan calls and unload the Vulkan loader while Windows holds the loader
/// lock of the DLL unload.
auto Slot() -> ContextSlot& {
  static auto* slot = new ContextSlot();
  return *slot;
}

auto ReadEnvironmentVariable(const char* name) -> std::string {
#if defined(_WIN32)
  char*       value  = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) {
    return {};
  }
  std::string result(value);
  std::free(value);
  return result;
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string{} : std::string(value);
#endif
}

auto IsInstanceLayerInstalled(const char* layer_name) -> bool {
  uint32_t count = 0;
  vkEnumerateInstanceLayerProperties(&count, nullptr);
  std::vector<VkLayerProperties> layers(count);
  vkEnumerateInstanceLayerProperties(&count, layers.data());
  layers.resize(count);
  return std::any_of(layers.begin(), layers.end(), [layer_name](const VkLayerProperties& layer) {
    return std::string_view(layer.layerName) == layer_name;
  });
}

VKAPI_ATTR auto VKAPI_CALL OnValidationMessage(VkDebugUtilsMessageSeverityFlagBitsEXT      severity,
                                               VkDebugUtilsMessageTypeFlagsEXT             types,
                                               const VkDebugUtilsMessengerCallbackDataEXT* data,
                                               void* /*user_data*/) -> VkBool32 {
  const char* message       = (data != nullptr && data->pMessage != nullptr) ? data->pMessage : "";
  // GENERAL messages come from the loader, for example a registered implicit layer whose JSON
  // file is missing. They describe the computer, not the use of the API, so they are not counted.
  const bool  is_validation = (types & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT) != 0;
  const char* source        = is_validation ? "Vulkan validation: " : "Vulkan loader: ";
  if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0 && is_validation) {
    g_validation_error_count.fetch_add(1, std::memory_order_relaxed);
    ALCEDO_LOG_ERROR(Gpu) << source << message;
  } else if ((severity & (VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)) != 0) {
    ALCEDO_LOG_WARN(Gpu) << source << message;
  }
  return VK_FALSE;
}

auto ValidationMessengerCreateInfo() -> VkDebugUtilsMessengerCreateInfoEXT {
  VkDebugUtilsMessengerCreateInfoEXT info{};
  info.sType           = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
  info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                         VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
  info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                     VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                     VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
  info.pfnUserCallback = &OnValidationMessage;
  return info;
}

}  // namespace

auto VulkanInitializationOptions::FromEnvironment() -> VulkanInitializationOptions {
  VulkanInitializationOptions options;
  options.device_name_filter = ReadEnvironmentVariable("ALCEDO_VULKAN_DEVICE");
  // Debug builds only. The MSVC flags of the root CMakeLists define _DEBUG for Debug and no NDEBUG
  // for Release, so NDEBUG alone turned the layer on in Windows release builds.
#if (defined(_MSC_VER) && defined(_DEBUG)) || (!defined(_MSC_VER) && !defined(NDEBUG))
  options.enable_validation_layer = true;
#else
  options.enable_validation_layer = false;
#endif
  auto&           process = PipelineCacheFolderOfProcess();
  std::lock_guard lock(process.mutex);
  options.pipeline_cache_folder = process.folder;
  return options;
}

void VulkanInitializationOptions::SetProcessPipelineCacheFolder(std::filesystem::path folder) {
  auto&           process = PipelineCacheFolderOfProcess();
  std::lock_guard lock(process.mutex);
  process.folder = std::move(folder);
}

auto VulkanContext::CreateUnlocked(const VulkanInitializationOptions& options)
    -> std::unique_ptr<VulkanContext> {
  // The destructor releases a partly created context when a step throws.
  std::unique_ptr<VulkanContext> context(new VulkanContext());
  context->CreateInstance(options);
  context->SelectPhysicalDevice(options);
  context->CreatePipelineDevice(options.create_display_device);
#if !defined(__APPLE__)
  // macOS has no display device: Qt Quick displays with Metal and imports the frame images of the
  // pipeline device as Metal textures (phase VK24).
  if (options.create_display_device) {
    context->CreateDisplayDevice(options);
  }
#endif
  context->CreatePipelineAllocator();
  context->CreateKernelObjects(options);

  ALCEDO_LOG_INFO(Gpu) << "Vulkan: device " << context->capabilities_.name << ", Vulkan "
                       << FormatVulkanApiVersion(context->capabilities_.api_version)
                       << ", queue family " << context->pipeline_queue_.family_index
                       << ", validation " << (context->ValidationLayerEnabled() ? "on" : "off")
                       << ", display device " << (context->HasDisplayDevice() ? "yes" : "no");
  return context;
}

auto VulkanContext::Create(const VulkanInitializationOptions& options) -> VulkanContext& {
  auto&           slot = Slot();
  std::lock_guard lock(slot.mutex);
  if (slot.context) {
    throw std::logic_error("VulkanContext::Create: the context of the process exists.");
  }
  slot.context = CreateUnlocked(options);
  return *slot.context;
}

auto VulkanContext::InstanceOrCreate(const VulkanInitializationOptions& options) -> VulkanContext& {
  auto&           slot = Slot();
  std::lock_guard lock(slot.mutex);
  if (!slot.context) {
    slot.context = CreateUnlocked(options);
  }
  return *slot.context;
}

auto VulkanContext::Instance() -> VulkanContext& {
  auto&           slot = Slot();
  std::lock_guard lock(slot.mutex);
  if (!slot.context) {
    throw std::logic_error("VulkanContext::Instance: VulkanContext::Create has not run.");
  }
  return *slot.context;
}

auto VulkanContext::IsCreated() -> bool {
  auto&           slot = Slot();
  std::lock_guard lock(slot.mutex);
  return slot.context != nullptr;
}

void VulkanContext::Destroy() {
  std::unique_ptr<VulkanContext> context;
  {
    auto&           slot = Slot();
    std::lock_guard lock(slot.mutex);
    context = std::move(slot.context);
  }
  // The destructor waits for the device and releases the objects outside the lock.
}

auto VulkanContext::ValidationErrorCount() -> uint64_t {
  return g_validation_error_count.load(std::memory_order_relaxed);
}

VulkanContext::~VulkanContext() { Release(); }

void VulkanContext::CreateInstance(const VulkanInitializationOptions& options) {
  InitializeVulkanLoader();
  loader_initialized_           = true;

  const uint32_t loader_version = volkGetInstanceVersion();
  if (loader_version < kRequiredVulkanApiVersion) {
    throw std::runtime_error("Vulkan: the Vulkan loader has version " +
                             FormatVulkanApiVersion(loader_version) + "; Vulkan " +
                             FormatVulkanApiVersion(kRequiredVulkanApiVersion) + " is required.");
  }

  const bool enable_validation =
      options.enable_validation_layer && IsInstanceLayerInstalled(kValidationLayerName);
  if (options.enable_validation_layer && !enable_validation) {
    ALCEDO_LOG_INFO(Gpu) << "Vulkan: " << kValidationLayerName
                         << " is not installed; the instance has no validation layer.";
  }

  VkApplicationInfo application{};
  application.sType            = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  application.pApplicationName = "Alcedo Studio";
  application.pEngineName      = "Alcedo";
  application.apiVersion       = kRequiredVulkanApiVersion;

  std::vector<const char*>           layers;
  std::vector<const char*>           extensions;
  // Chained into the instance create info, the messenger also reports the messages of
  // vkCreateInstance and vkDestroyInstance.
  VkDebugUtilsMessengerCreateInfoEXT messenger_info = ValidationMessengerCreateInfo();
  VkInstanceCreateInfo               create_info{};
  create_info.sType            = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  create_info.pApplicationInfo = &application;
  if (enable_validation) {
    layers.push_back(kValidationLayerName);
    extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    create_info.pNext = &messenger_info;
  }
  // A loader with portability drivers (MoltenVK on macOS) lists them only for an instance that
  // enables the portability enumeration.
  if (options.create_display_device) {
#if defined(_WIN32)
    // The window surface of Qt Quick (QVulkanInstance::surfaceForWindow) and the color spaces of
    // its swapchain. The two surface extensions are required; the others when the loader has them.
    for (const char* name : {VK_KHR_SURFACE_EXTENSION_NAME, kWin32SurfaceExtensionName}) {
      if (!IsInstanceExtensionAvailable(name)) {
        throw std::runtime_error(std::string("Vulkan: the instance extension ") + name +
                                 " of the editor window surface is absent.");
      }
      extensions.push_back(name);
    }
    for (const char* name : {VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME,
                             VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME}) {
      if (IsInstanceExtensionAvailable(name)) {
        extensions.push_back(name);
      }
    }
#elif defined(__APPLE__)
    // Qt Quick displays with Metal (phase VK24): the instance needs no window surface.
#elif defined(__linux__)
    // The window surface of Qt Quick: VK_KHR_surface, and the surface extension of each Qt
    // platform plugin that the loader has (Wayland, XCB). One of the two is required.
    if (!IsInstanceExtensionAvailable(VK_KHR_SURFACE_EXTENSION_NAME)) {
      throw std::runtime_error(std::string("Vulkan: the instance extension ") +
                               VK_KHR_SURFACE_EXTENSION_NAME +
                               " of the editor window surface is absent.");
    }
    extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
    bool has_window_surface = false;
    for (const char* name : {kWaylandSurfaceExtensionName, kXcbSurfaceExtensionName}) {
      if (IsInstanceExtensionAvailable(name)) {
        extensions.push_back(name);
        has_window_surface = true;
      }
    }
    if (!has_window_surface) {
      throw std::runtime_error(std::string("Vulkan: the instance has no ") +
                               kWaylandSurfaceExtensionName + " and no " +
                               kXcbSurfaceExtensionName + " for the editor window surface.");
    }
    for (const char* name : {VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME,
                             VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME}) {
      if (IsInstanceExtensionAvailable(name)) {
        extensions.push_back(name);
      }
    }
#else
    throw std::runtime_error(
        "Vulkan: the editor display is available on Windows, macOS, and Linux only.");
#endif
  }
  if (IsInstanceExtensionAvailable(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
    extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    create_info.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
  }
#if defined(__APPLE__)
  // MoltenVK compiles each kernel with the Metal fast math option by default. The kernels need the
  // float rules of the OpenCL programs (decision B9): with fast math the demosaic result of a Bayer
  // RAW differed from the strict result by up to 0.47, and without it the result was equal to
  // strict Metal bit for bit (phase VK6 record). 0 is MVK_CONFIG_FAST_MATH_NEVER.
  const uint32_t    fast_math_never = 0;
  VkLayerSettingEXT fast_math{};
  fast_math.pLayerName   = "MoltenVK";
  fast_math.pSettingName = "MVK_CONFIG_FAST_MATH_ENABLED";
  fast_math.type         = VK_LAYER_SETTING_TYPE_UINT32_EXT;
  fast_math.valueCount   = 1;
  fast_math.pValues      = &fast_math_never;
  VkLayerSettingsCreateInfoEXT layer_settings{};
  layer_settings.sType        = VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT;
  layer_settings.settingCount = 1;
  layer_settings.pSettings    = &fast_math;
  if (IsInstanceExtensionAvailable(VK_EXT_LAYER_SETTINGS_EXTENSION_NAME)) {
    extensions.push_back(VK_EXT_LAYER_SETTINGS_EXTENSION_NAME);
    layer_settings.pNext = create_info.pNext;
    create_info.pNext    = &layer_settings;
  }
  // The export of the MTLDevice of the pipeline device (VK_EXT_metal_objects, phase VK24) must be
  // named at the creation of the instance (VUID-VkExportMetalObjectsInfoEXT-pNext-06791).
  VkExportMetalObjectCreateInfoEXT export_device{};
  export_device.sType            = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT;
  export_device.exportObjectType = VK_EXPORT_METAL_OBJECT_TYPE_METAL_DEVICE_BIT_EXT;
  export_device.pNext            = create_info.pNext;
  create_info.pNext              = &export_device;
#endif
  create_info.enabledLayerCount       = static_cast<uint32_t>(layers.size());
  create_info.ppEnabledLayerNames     = layers.data();
  create_info.enabledExtensionCount   = static_cast<uint32_t>(extensions.size());
  create_info.ppEnabledExtensionNames = extensions.data();

  ThrowIfVulkanError(vkCreateInstance(&create_info, nullptr, &instance_), "vkCreateInstance");
  volkLoadInstanceOnly(instance_);
  instance_extensions_.assign(extensions.begin(), extensions.end());

  if (enable_validation) {
    ThrowIfVulkanError(
        vkCreateDebugUtilsMessengerEXT(instance_, &messenger_info, nullptr, &debug_messenger_),
        "vkCreateDebugUtilsMessengerEXT");
  }
}

void VulkanContext::SelectPhysicalDevice(const VulkanInitializationOptions& options) {
  uint32_t count = 0;
  ThrowIfVulkanError(vkEnumeratePhysicalDevices(instance_, &count, nullptr),
                     "vkEnumeratePhysicalDevices");
  std::vector<VkPhysicalDevice> physical_devices(count);
  ThrowIfVulkanError(vkEnumeratePhysicalDevices(instance_, &count, physical_devices.data()),
                     "vkEnumeratePhysicalDevices");
  physical_devices.resize(count);

  std::vector<VulkanDeviceCapabilities> devices;
  devices.reserve(physical_devices.size());
  for (const VkPhysicalDevice physical_device : physical_devices) {
    devices.push_back(ReadVulkanDeviceCapabilities(physical_device));
  }

  const std::size_t selected = SelectVulkanDevice(devices, options.device_name_filter);
  physical_device_           = physical_devices[selected];
  capabilities_              = std::move(devices[selected]);
}

void VulkanContext::CreatePipelineDevice(bool external_memory) {
  const auto family = FindPipelineQueueFamily(capabilities_);
  if (!family.has_value()) {
    // SelectVulkanDevice accepts only devices with this family.
    throw std::logic_error("VulkanContext: the selected device has no pipeline queue family.");
  }

  pipeline_device_extensions_.assign(std::begin(kRequiredDeviceExtensions),
                                     std::end(kRequiredDeviceExtensions));
  const bool enable_memory_priority = capabilities_.features.memory_priority;
  if (enable_memory_priority) {
    pipeline_device_extensions_.emplace_back(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
  }
  // Host times of pipeline timestamps for the preview diagnostics (#1269); optional.
  const bool calibrated_khr =
      capabilities_.HasExtension(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
  const bool calibrated_ext =
      !calibrated_khr && capabilities_.HasExtension(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
  if (calibrated_khr) {
    pipeline_device_extensions_.emplace_back(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
  } else if (calibrated_ext) {
    pipeline_device_extensions_.emplace_back(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
  }
  // The specification requires the portability subset to be enabled on a device that lists it
  // (MoltenVK).
  // (MoltenVK). The name macro is in the beta extension header, so the name is written here.
  constexpr const char* kPortabilitySubsetExtensionName = "VK_KHR_portability_subset";
  if (capabilities_.HasExtension(kPortabilitySubsetExtensionName)) {
    pipeline_device_extensions_.emplace_back(kPortabilitySubsetExtensionName);
  }
#if defined(__APPLE__)
  // The frame images of the editor are Metal textures of Qt Quick (phase VK24). The extension is
  // enabled whenever the device has it: the export or the thumbnails can create the context before
  // the editor does, and the extension costs nothing until an object is exported.
  const bool metal_objects = capabilities_.HasExtension(kMetalObjectsExtensionName);
  if (metal_objects) {
    pipeline_device_extensions_.emplace_back(kMetalObjectsExtensionName);
  } else if (external_memory) {
    throw std::runtime_error("Vulkan: device " + capabilities_.name + " has no " +
                             kMetalObjectsExtensionName +
                             "; the editor display needs it for the frame images.");
  }
#else
  if (external_memory) {
    // The frame images of the editor are exported to the display device (decision B5).
    if (!capabilities_.HasExtension(kFrameImageMemoryExtensionName)) {
      throw std::runtime_error("Vulkan: device " + capabilities_.name + " has no " +
                               kFrameImageMemoryExtensionName +
                               "; the editor display needs it for the frame images.");
    }
    pipeline_device_extensions_.emplace_back(kFrameImageMemoryExtensionName);
  }
#endif
  std::sort(pipeline_device_extensions_.begin(), pipeline_device_extensions_.end());
  std::vector<const char*> extension_names;
  extension_names.reserve(pipeline_device_extensions_.size());
  for (const auto& name : pipeline_device_extensions_) {
    extension_names.push_back(name.c_str());
  }

  const float             queue_priority = 1.0F;
  VkDeviceQueueCreateInfo queue_info{};
  queue_info.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
  queue_info.queueFamilyIndex = *family;
  queue_info.queueCount       = 1;
  queue_info.pQueuePriorities = &queue_priority;

  VkPhysicalDeviceMemoryPriorityFeaturesEXT memory_priority{};
  memory_priority.sType          = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT;
  memory_priority.memoryPriority = VK_TRUE;
  VkPhysicalDeviceVulkan13Features features13{};
  features13.sType            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
  features13.synchronization2 = VK_TRUE;
  if (enable_memory_priority) {
    features13.pNext = &memory_priority;
  }
  VkPhysicalDeviceVulkan12Features features12{};
  features12.sType               = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
  features12.pNext               = &features13;
  features12.bufferDeviceAddress = VK_TRUE;
  features12.scalarBlockLayout   = VK_TRUE;
  // The completion value of each queue submission (#1397); a Vulkan 1.2 device has it.
  features12.timelineSemaphore   = VK_TRUE;
  VkPhysicalDeviceFeatures2 features{};
  features.sType                = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  features.pNext                = &features12;
  features.features.shaderInt64 = VK_TRUE;

  VkDeviceCreateInfo create_info{};
  create_info.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  create_info.pNext                   = &features;
  create_info.queueCreateInfoCount    = 1;
  create_info.pQueueCreateInfos       = &queue_info;
  create_info.enabledExtensionCount   = static_cast<uint32_t>(extension_names.size());
  create_info.ppEnabledExtensionNames = extension_names.data();

  VkDevice device                     = VK_NULL_HANDLE;
  ThrowIfVulkanError(vkCreateDevice(physical_device_, &create_info, nullptr, &device),
                     "vkCreateDevice (" + capabilities_.name + ")");
  volkLoadDeviceTable(&pipeline_device_functions_, device);

  pipeline_queue_.device       = device;
  pipeline_queue_.family_index = *family;
  pipeline_queue_.queue_index  = 0;
  pipeline_device_functions_.vkGetDeviceQueue(device, *family, 0, &pipeline_queue_.queue);

  VkSemaphoreTypeCreateInfo timeline_type{};
  timeline_type.sType         = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
  timeline_type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  VkSemaphoreCreateInfo timeline_info{};
  timeline_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
  timeline_info.pNext = &timeline_type;
  ThrowIfVulkanError(
      pipeline_device_functions_.vkCreateSemaphore(device, &timeline_info, nullptr,
                                                   &queue_timeline_),
      "vkCreateSemaphore (pipeline queue timeline)");

  // MoltenVK names every device-address buffer of the device in each dispatch that uses device
  // addresses (FreeMemoryAfterQueuedWork, #1397).
  VkPhysicalDeviceDriverProperties driver{};
  driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
  VkPhysicalDeviceProperties2 properties{};
  properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
  properties.pNext = &driver;
  vkGetPhysicalDeviceProperties2(physical_device_, &properties);
  if (driver.driverID == VK_DRIVER_ID_MOLTENVK) {
    SetFreesMemoryAfterQueuedWork(true);
    ALCEDO_LOG_INFO(Gpu) << "Vulkan: MoltenVK; freed memory waits for the earlier submissions of "
                            "the pipeline queue";
  }

#if defined(__APPLE__)
  if (metal_objects) {
    // The MTLDevice of the physical device: Qt Quick renders on it, so that it samples the Metal
    // textures of the frame images (phase VK24).
    const auto export_objects = reinterpret_cast<PFN_vkExportMetalObjectsEXT>(
        vkGetDeviceProcAddr(device, "vkExportMetalObjectsEXT"));
    if (export_objects == nullptr) {
      throw std::runtime_error("Vulkan: vkExportMetalObjectsEXT is absent on " +
                               capabilities_.name + ".");
    }
    VkExportMetalDeviceInfoEXT device_info{};
    device_info.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_DEVICE_INFO_EXT;
    VkExportMetalObjectsInfoEXT objects{};
    objects.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT;
    objects.pNext = &device_info;
    export_objects(device, &objects);
    if (device_info.mtlDevice == nullptr) {
      throw std::runtime_error("Vulkan: " + capabilities_.name + " exported no MTLDevice.");
    }
    export_metal_objects_ = reinterpret_cast<PFN_vkVoidFunction>(export_objects);
    metal_device_         = device_info.mtlDevice;
  }
#endif

  if (calibrated_khr || calibrated_ext) {
    // The EXT functions are aliases of the KHR ones (same parameters).
    const auto get_domains =
        calibrated_khr ? vkGetPhysicalDeviceCalibrateableTimeDomainsKHR
                       : reinterpret_cast<PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsKHR>(
                             vkGetPhysicalDeviceCalibrateableTimeDomainsEXT);
    const auto get_timestamps = calibrated_khr
                                    ? pipeline_device_functions_.vkGetCalibratedTimestampsKHR
                                    : reinterpret_cast<PFN_vkGetCalibratedTimestampsKHR>(
                                          pipeline_device_functions_.vkGetCalibratedTimestampsEXT);
#if defined(_WIN32)
    constexpr VkTimeDomainKHR kHostDomain = VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR;
#else
    constexpr VkTimeDomainKHR kHostDomain = VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR;
#endif
    std::uint32_t domain_count = 0;
    if (get_domains != nullptr && get_timestamps != nullptr &&
        get_domains(physical_device_, &domain_count, nullptr) == VK_SUCCESS) {
      std::vector<VkTimeDomainKHR> domains(domain_count);
      if (get_domains(physical_device_, &domain_count, domains.data()) == VK_SUCCESS) {
        domains.resize(domain_count);
        const auto has = [&](VkTimeDomainKHR domain) {
          return std::find(domains.begin(), domains.end(), domain) != domains.end();
        };
        if (has(VK_TIME_DOMAIN_DEVICE_KHR) && has(kHostDomain)) {
          calibrated_timestamps_ = get_timestamps;
          host_time_domain_      = kHostDomain;
        }
      }
    }
  }
}

void VulkanContext::EnableQueueTrace() noexcept {
  queue_trace_enabled_.store(true, std::memory_order_relaxed);
}

auto VulkanContext::QueueTraceEnabled() const noexcept -> bool {
  return queue_trace_enabled_.load(std::memory_order_relaxed);
}

void VulkanContext::NoteQueueBatch(const QueueBatchTrace& batch) {
  constexpr std::size_t       kKept = 256;
  std::lock_guard<std::mutex> lock(queue_trace_mutex_);
  if (queue_trace_.size() < kKept) {
    queue_trace_.push_back(batch);
    return;
  }
  queue_trace_[queue_trace_next_] = batch;
  queue_trace_next_               = (queue_trace_next_ + 1) % kKept;
}

auto VulkanContext::QueueBatchesBetween(std::int64_t from_ns, std::int64_t to_ns) const
    -> std::vector<QueueBatchTrace> {
  std::vector<QueueBatchTrace> found;
  {
    std::lock_guard<std::mutex> lock(queue_trace_mutex_);
    for (const auto& batch : queue_trace_) {
      if (batch.end_ns > from_ns && batch.start_ns < to_ns) {
        found.push_back(batch);
      }
    }
  }
  std::sort(found.begin(), found.end(), [](const QueueBatchTrace& a, const QueueBatchTrace& b) {
    return a.start_ns < b.start_ns;
  });
  return found;
}

auto VulkanContext::SamplePipelineClock() const -> std::optional<PipelineClockSample> {
  if (calibrated_timestamps_ == nullptr) {
    return std::nullopt;
  }
  std::array<VkCalibratedTimestampInfoKHR, 2> infos{};
  infos[0].sType      = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
  infos[0].timeDomain = VK_TIME_DOMAIN_DEVICE_KHR;
  infos[1].sType      = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
  infos[1].timeDomain = host_time_domain_;
  std::array<std::uint64_t, 2> values{};
  std::uint64_t                deviation = 0;
  if (calibrated_timestamps_(pipeline_queue_.device, 2, infos.data(), values.data(), &deviation) !=
      VK_SUCCESS) {
    return std::nullopt;
  }
  PipelineClockSample sample;
  sample.device_ticks = values[0];
#if defined(_WIN32)
  // The scaling of std::chrono::steady_clock in MSVC (QueryPerformanceCounter ticks to ns).
  static const std::int64_t frequency = [] {
    LARGE_INTEGER value{};
    QueryPerformanceFrequency(&value);
    return static_cast<std::int64_t>(value.QuadPart);
  }();
  const auto counter = static_cast<std::int64_t>(values[1]);
  sample.host_ns =
      (counter / frequency) * 1'000'000'000LL + (counter % frequency) * 1'000'000'000LL / frequency;
#else
  sample.host_ns = static_cast<std::int64_t>(values[1]);
#endif
  return sample;
}

void VulkanContext::CreateDisplayDevice(const VulkanInitializationOptions& options) {
#if defined(_WIN32) || defined(__linux__)
  const uint32_t family = pipeline_queue_.family_index;
#if defined(_WIN32)
  const auto presentation_support = reinterpret_cast<GetWin32PresentationSupport>(
      vkGetInstanceProcAddr(instance_, "vkGetPhysicalDeviceWin32PresentationSupportKHR"));
  if (presentation_support == nullptr ||
      presentation_support(physical_device_, family) != VK_TRUE) {
    throw std::runtime_error("Vulkan: queue family " + std::to_string(family) + " of " +
                             capabilities_.name +
                             " cannot present to a window; the editor display needs it.");
  }
#endif
  // Linux: the presentation query needs the display connection of the Qt platform plugin, which
  // does not exist before QGuiApplication. Qt Quick reports a queue family that cannot present
  // when it creates the swapchain, and the start then uses the next backend (#1301).

  // The display device is the device of Qt Quick. Qt reads the features of the physical device
  // and assumes that they are enabled for an imported device (plan section 4.2), so every
  // supported core feature is enabled except the two robust access features: robust access
  // changes the speed of every shader, and Qt does not need it.
  VkPhysicalDeviceVulkan13Features features13{};
  features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
  VkPhysicalDeviceVulkan12Features features12{};
  features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
  features12.pNext = &features13;
  VkPhysicalDeviceVulkan11Features features11{};
  features11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
  features11.pNext = &features12;
  VkPhysicalDeviceFeatures2 features{};
  features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  features.pNext = &features11;
  vkGetPhysicalDeviceFeatures2(physical_device_, &features);
  features.features.robustBufferAccess = VK_FALSE;
  features13.robustImageAccess         = VK_FALSE;
  // The timeline semaphore of the frame end signal (phase VK18) is required.
  if (features12.timelineSemaphore != VK_TRUE) {
    throw std::runtime_error("Vulkan: device " + capabilities_.name +
                             " has no timelineSemaphore; the editor display needs it.");
  }

  display_device_extensions_ = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, kFrameImageMemoryExtensionName};
  for (const auto& name : display_device_extensions_) {
    if (!capabilities_.HasExtension(name)) {
      throw std::runtime_error("Vulkan: device " + capabilities_.name + " has no " + name +
                               "; the editor display needs it.");
    }
  }
  for (const auto& name : options.display_device_extensions) {
    if (capabilities_.HasExtension(name) &&
        std::find(display_device_extensions_.begin(), display_device_extensions_.end(), name) ==
            display_device_extensions_.end()) {
      display_device_extensions_.push_back(name);
    }
  }
  std::sort(display_device_extensions_.begin(), display_device_extensions_.end());
  std::vector<const char*> extension_names;
  extension_names.reserve(display_device_extensions_.size());
  for (const auto& name : display_device_extensions_) {
    extension_names.push_back(name.c_str());
  }

  const float             queue_priority = 1.0F;
  VkDeviceQueueCreateInfo queue_info{};
  queue_info.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
  queue_info.queueFamilyIndex = family;
  queue_info.queueCount       = 1;
  queue_info.pQueuePriorities = &queue_priority;

  VkDeviceCreateInfo create_info{};
  create_info.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  create_info.pNext                   = &features;
  create_info.queueCreateInfoCount    = 1;
  create_info.pQueueCreateInfos       = &queue_info;
  create_info.enabledExtensionCount   = static_cast<uint32_t>(extension_names.size());
  create_info.ppEnabledExtensionNames = extension_names.data();

  VkDevice device                     = VK_NULL_HANDLE;
  ThrowIfVulkanError(vkCreateDevice(physical_device_, &create_info, nullptr, &device),
                     "vkCreateDevice (display device, " + capabilities_.name + ")");
  volkLoadDeviceTable(&display_device_functions_, device);
  display_queue_.device       = device;
  display_queue_.family_index = family;
  display_queue_.queue_index  = 0;
  display_device_functions_.vkGetDeviceQueue(device, family, 0, &display_queue_.queue);
#else
  (void)options;
  throw std::runtime_error("Vulkan: the display device of the editor is Windows and Linux only.");
#endif
}

auto VulkanContext::FindMemoryType(uint32_t type_bits, VkMemoryPropertyFlags properties) const
    -> uint32_t {
  VkPhysicalDeviceMemoryProperties memory{};
  vkGetPhysicalDeviceMemoryProperties(physical_device_, &memory);
  for (uint32_t index = 0; index < memory.memoryTypeCount; ++index) {
    if ((type_bits & (1U << index)) != 0 &&
        (memory.memoryTypes[index].propertyFlags & properties) == properties) {
      return index;
    }
  }
  throw std::runtime_error("Vulkan: device " + capabilities_.name +
                           " has no memory type with the requested properties.");
}

auto VulkanContext::PipelineMemoryPriorityEnabled() const -> bool {
  return capabilities_.features.memory_priority;
}

auto VulkanContext::HasEditorDisplay() const -> bool {
#if defined(__APPLE__)
  return metal_device_ != nullptr;
#else
  return HasDisplayDevice();
#endif
}

auto VulkanContext::ExportMetalTexture(VkImage image) const -> void* {
#if defined(__APPLE__)
  if (export_metal_objects_ == nullptr) {
    throw std::runtime_error("Vulkan: the pipeline device of " + capabilities_.name + " has no " +
                             kMetalObjectsExtensionName + ".");
  }
  VkExportMetalTextureInfoEXT texture_info{};
  texture_info.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_TEXTURE_INFO_EXT;
  texture_info.image = image;
  // The plane of a single-plane color image.
  texture_info.plane = VK_IMAGE_ASPECT_PLANE_0_BIT;
  VkExportMetalObjectsInfoEXT objects{};
  objects.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT;
  objects.pNext = &texture_info;
  reinterpret_cast<PFN_vkExportMetalObjectsEXT>(export_metal_objects_)(pipeline_queue_.device,
                                                                       &objects);
  if (texture_info.mtlTexture == nullptr) {
    throw std::runtime_error("Vulkan: the frame image exported no MTLTexture.");
  }
  return texture_info.mtlTexture;
#else
  (void)image;
  throw std::runtime_error("Vulkan: Metal textures exist on macOS only.");
#endif
}

void VulkanContext::CreatePipelineAllocator() {
  VmaAllocatorCreateInfo create_info{};
  create_info.flags =
      VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT | VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
  if (capabilities_.features.memory_priority) {
    create_info.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_PRIORITY_BIT;
  }
  create_info.physicalDevice   = physical_device_;
  create_info.device           = pipeline_queue_.device;
  create_info.instance         = instance_;
  create_info.vulkanApiVersion = kRequiredVulkanApiVersion;

  VmaVulkanFunctions functions{};
  ThrowIfVulkanError(vmaImportVulkanFunctionsFromVolk(&create_info, &functions),
                     "vmaImportVulkanFunctionsFromVolk");
  create_info.pVulkanFunctions = &functions;
  // Device memory blocks that VMA takes from and returns to the driver (Vulkan API counters).
  VmaDeviceMemoryCallbacks memory_callbacks{};
  memory_callbacks.pfnAllocate = [](VmaAllocator, uint32_t, VkDeviceMemory, VkDeviceSize size,
                                    void*) { NoteVulkanMemoryAllocation(size); };
  memory_callbacks.pfnFree     = [](VmaAllocator, uint32_t, VkDeviceMemory, VkDeviceSize, void*) {
    NoteVulkanMemoryFree();
  };
  create_info.pDeviceMemoryCallbacks = &memory_callbacks;
  ThrowIfVulkanError(vmaCreateAllocator(&create_info, &pipeline_allocator_), "vmaCreateAllocator");
}

void VulkanContext::CreateKernelObjects(const VulkanInitializationOptions& options) {
  shader_modules_ = std::make_unique<VulkanShaderModuleRegistry>(
      pipeline_queue_.device, pipeline_device_functions_,
      options.kernel_folders.value_or(VulkanKernelFolderCandidatesOfThisProcess()));

  VulkanComputePipelineCacheDevice device;
  device.device                       = pipeline_queue_.device;
  device.functions                    = &pipeline_device_functions_;
  device.identity.vendor_id           = capabilities_.vendor_id;
  device.identity.device_id           = capabilities_.device_id;
  device.identity.pipeline_cache_uuid = capabilities_.pipeline_cache_uuid;
  device.max_push_constant_bytes      = capabilities_.limits.maxPushConstantsSize;

  auto cache_file                     = options.pipeline_cache_file;
  if (cache_file.empty() && !options.pipeline_cache_folder.empty()) {
    cache_file = options.pipeline_cache_folder / PipelineCacheFileName(device.identity);
    if (const auto removed =
            RemoveOtherDriverPipelineCacheFiles(options.pipeline_cache_folder, device.identity);
        removed > 0) {
      ALCEDO_LOG_INFO(Gpu) << "Vulkan: removed " << removed
                           << " pipeline cache file(s) of an earlier driver of this device.";
    }
  }
  compute_pipelines_ =
      std::make_unique<VulkanComputePipelineCache>(device, *shader_modules_, cache_file);
  if (!cache_file.empty()) {
    ALCEDO_LOG_INFO(Gpu) << "Vulkan: pipeline cache file " << cache_file.string() << " ("
                         << VulkanStoredPipelineCacheStatusName(
                                compute_pipelines_->StoredDataStatus())
                         << ")";
  }
}

void VulkanContext::StorePipelineCache() noexcept {
  if (!compute_pipelines_) {
    return;
  }
  try {
    if (compute_pipelines_->StoreToDisk()) {
      ALCEDO_LOG_INFO(Gpu) << "Vulkan: stored the pipeline cache file "
                           << compute_pipelines_->CacheFile().string();
    }
  } catch (const std::exception& error) {
    // The next process compiles the missing pipelines again; no result is lost.
    ALCEDO_LOG_WARN(Gpu) << "Vulkan: the pipeline cache data is not stored: " << error.what();
  }
}

void VulkanContext::SubmitToPipelineQueue(const VkSubmitInfo2& submit, VkFence fence) {
  if (ConsumeVulkanTestFault(ErrorCategory::DeviceLost)) {
    // The test switch of #1301: the device is lost before the submission, as a real loss makes
    // the next submission fail.
    throw VulkanError("vkQueueSubmit2", VK_ERROR_DEVICE_LOST);
  }
  // Each submission also signals the queue timeline with its value (FreeMemoryAfterQueuedWork).
  std::vector<VkSemaphoreSubmitInfo> signals(
      submit.pSignalSemaphoreInfos, submit.pSignalSemaphoreInfos + submit.signalSemaphoreInfoCount);
  signals.emplace_back();
  VkSemaphoreSubmitInfo& queue_signal = signals.back();
  queue_signal.sType                  = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
  queue_signal.semaphore              = queue_timeline_;
  queue_signal.stageMask              = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  VkSubmitInfo2 counted               = submit;
  counted.signalSemaphoreInfoCount    = static_cast<uint32_t>(signals.size());
  counted.pSignalSemaphoreInfos       = signals.data();
  {
    std::lock_guard lock(pipeline_queue_mutex_);
    queue_signal.value = submitted_value_ + 1;
    ThrowIfVulkanError(
        pipeline_device_functions_.vkQueueSubmit2(pipeline_queue_.queue, 1, &counted, fence),
        "vkQueueSubmit2");
    submitted_value_ = queue_signal.value;
  }
  FreeCompletedMemory();
}

auto VulkanContext::CompletedQueueValue() const noexcept -> std::uint64_t {
  std::uint64_t value = 0;
  if (pipeline_device_functions_.vkGetSemaphoreCounterValue(pipeline_queue_.device,
                                                            queue_timeline_, &value) != VK_SUCCESS) {
    return 0;
  }
  return value;
}

void VulkanContext::FreeMemoryAfterQueuedWork(VmaAllocation allocation) noexcept {
  if (allocation == VK_NULL_HANDLE) {
    return;
  }
  if (!FreesMemoryAfterQueuedWork()) {
    vmaFreeMemory(pipeline_allocator_, allocation);
    return;
  }
  // The caller destroyed the buffer or the image first, so only submissions up to this value can
  // name the memory. The lock orders the read after a submission that runs now.
  std::uint64_t value = 0;
  {
    std::lock_guard lock(pipeline_queue_mutex_);
    value = submitted_value_;
  }
  if (value <= CompletedQueueValue()) {
    vmaFreeMemory(pipeline_allocator_, allocation);
    return;
  }
  try {
    std::lock_guard lock(memory_after_queued_work_mutex_);
    memory_after_queued_work_.push_back(MemoryAfterQueuedWork{allocation, value});
    return;
  } catch (...) {
    // Without memory for the entry: wait here for the submissions.
  }
  VkSemaphoreWaitInfo wait{};
  wait.sType          = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
  wait.semaphoreCount = 1;
  wait.pSemaphores    = &queue_timeline_;
  wait.pValues        = &value;
  // A failed wait (device lost) leaves no submission that runs.
  (void)pipeline_device_functions_.vkWaitSemaphores(pipeline_queue_.device, &wait, UINT64_MAX);
  vmaFreeMemory(pipeline_allocator_, allocation);
}

void VulkanContext::FreeCompletedMemory() noexcept {
  std::lock_guard lock(memory_after_queued_work_mutex_);
  if (memory_after_queued_work_.empty()) {
    return;
  }
  const std::uint64_t completed = CompletedQueueValue();
  std::erase_if(memory_after_queued_work_, [&](const MemoryAfterQueuedWork& memory) {
    if (memory.value > completed) {
      return false;
    }
    vmaFreeMemory(pipeline_allocator_, memory.allocation);
    return true;
  });
}

auto VulkanContext::MemoryWaitingForQueuedWork() const -> std::size_t {
  std::lock_guard lock(memory_after_queued_work_mutex_);
  return memory_after_queued_work_.size();
}

void VulkanContext::Release() noexcept {
  // The display device goes first. Qt Quick has released its objects on it: the editor window
  // closes before the context is destroyed.
  if (display_queue_.device != VK_NULL_HANDLE) {
    (void)display_device_functions_.vkDeviceWaitIdle(display_queue_.device);
    display_device_functions_.vkDestroyDevice(display_queue_.device, nullptr);
    display_queue_ = {};
  }
  if (pipeline_queue_.device != VK_NULL_HANDLE) {
    // A failure here (device lost) leaves nothing to wait for; the objects are destroyed anyway.
    (void)pipeline_device_functions_.vkDeviceWaitIdle(pipeline_queue_.device);
  }
  StorePipelineCache();
  compute_pipelines_.reset();
  shader_modules_.reset();
  // The device is idle: no submission names the memory that waits for one.
  for (const auto& memory : memory_after_queued_work_) {
    vmaFreeMemory(pipeline_allocator_, memory.allocation);
  }
  memory_after_queued_work_.clear();
  if (queue_timeline_ != VK_NULL_HANDLE) {
    pipeline_device_functions_.vkDestroySemaphore(pipeline_queue_.device, queue_timeline_, nullptr);
    queue_timeline_ = VK_NULL_HANDLE;
  }
  if (pipeline_allocator_ != VK_NULL_HANDLE) {
    vmaDestroyAllocator(pipeline_allocator_);
    pipeline_allocator_ = VK_NULL_HANDLE;
  }
  if (pipeline_queue_.device != VK_NULL_HANDLE) {
    pipeline_device_functions_.vkDestroyDevice(pipeline_queue_.device, nullptr);
    pipeline_queue_ = {};
  }
  if (debug_messenger_ != VK_NULL_HANDLE) {
    vkDestroyDebugUtilsMessengerEXT(instance_, debug_messenger_, nullptr);
    debug_messenger_ = VK_NULL_HANDLE;
  }
  if (instance_ != VK_NULL_HANDLE) {
    vkDestroyInstance(instance_, nullptr);
    instance_ = VK_NULL_HANDLE;
  }
  if (loader_initialized_) {
    volkFinalize();
    loader_initialized_ = false;
  }
}

}  // namespace alcedo::vulkan
