//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// volk.h first: it defines VK_NO_PROTOTYPES for the Vulkan headers that VMA includes.
// clang-format off
#include <volk.h>
#include <vma/vk_mem_alloc.h>
// clang-format on

#include "vulkan/vulkan_compute_pipeline_cache.hpp"
#include "vulkan/vulkan_device_capabilities.hpp"
#include "vulkan/vulkan_kernel_inventory.hpp"
#include "vulkan/vulkan_shader_module_registry.hpp"

namespace alcedo::vulkan {

/// The options of `VulkanContext::Create`.
struct VulkanInitializationOptions {
  /// Part of a device name, case-insensitive. Empty: the default rule of `SelectVulkanDevice`.
  std::string               device_name_filter;
  /// Enables `VK_LAYER_KHRONOS_validation` when the layer is installed. A validation error is
  /// written to the `alcedo.gpu` log and counted (`VulkanContext::ValidationErrorCount`).
  bool                      enable_validation_layer = false;
  /// The folders of the kernel modules. Empty: `VulkanKernelFolderCandidatesOfThisProcess()`.
  std::optional<VulkanKernelFolderCandidates> kernel_folders;
  /// The file of the `VkPipelineCache` data. Empty: the file is `pipeline_cache_folder` /
  /// `PipelineCacheFileName` of the selected device, or none without a folder.
  std::filesystem::path                       pipeline_cache_file;
  /// The folder of the pipeline cache files (plan section 4.1: the application cache folder). The
  /// context reads and writes the file of the selected device and driver in it, and removes the
  /// files of earlier drivers of that device (#1289). Empty with `pipeline_cache_file` empty: the
  /// pipeline cache is not read from or written to a file.
  std::filesystem::path                       pipeline_cache_folder;
  /// The editor display. Windows: creates the display device of plan decision B5 for the Qt Quick
  /// window of the editor (phase VK18): the instance gets the window surface extensions, and both
  /// devices get the Win32 external memory extension for the frame images
  /// (`CreateVulkanSharedFrameImage`). macOS (phase VK24): no display device; the pipeline device
  /// must have `VK_EXT_metal_objects`, because Qt Quick displays with Metal and imports the frame
  /// images as Metal textures.
  bool                                        create_display_device = false;
  /// Extensions that the display device enables when the device has them, in addition to
  /// `VK_KHR_swapchain` and `VK_KHR_external_memory_win32`. The editor passes
  /// `QRhiVulkanInitParams::preferredExtensionsForImportedDevice()`.
  std::vector<std::string>                    display_device_extensions;

  /// The options of the application: `device_name_filter` from the environment variable
  /// `ALCEDO_VULKAN_DEVICE`, the validation layer in a debug build (`NDEBUG` not defined), and
  /// `pipeline_cache_folder` from `SetProcessPipelineCacheFolder`.
  [[nodiscard]] static auto FromEnvironment() -> VulkanInitializationOptions;

  /// The pipeline cache folder that `FromEnvironment` gives from now on in this process. The
  /// application sets it at start, before a context exists: the editor start and the render
  /// executors create the context, and the first one decides its options. Empty: no file.
  static void SetProcessPipelineCacheFolder(std::filesystem::path folder);
};

/// The queue of the pipeline device. The render devices submit to @ref queue only through
/// `VulkanContext::SubmitToPipelineQueue`, which holds the queue lock (plan section 4.2).
struct VulkanPipelineQueue {
  VkDevice device       = VK_NULL_HANDLE;
  VkQueue  queue        = VK_NULL_HANDLE;
  uint32_t family_index = 0;
  uint32_t queue_index  = 0;
};

/// The queue of the display device (plan decision B5). Qt Quick submits to @ref queue from its
/// render thread. The program submits to it only from that thread too (phase VK18: the first
/// layout and the ownership acquire of a frame image, and the frame end signal).
struct VulkanDisplayQueue {
  VkDevice device       = VK_NULL_HANDLE;
  VkQueue  queue        = VK_NULL_HANDLE;
  uint32_t family_index = 0;
  uint32_t queue_index  = 0;
};

/**
 * @brief The process owner of the Vulkan instance, the physical device, the pipeline device with
 * its queue, the VMA allocator, the shader module registry, and the compute pipeline cache of the
 * pipeline device (plan section 4.1).
 *
 * There is one context in each process. `Create` makes it, `Instance` reads it, and `Destroy`
 * releases it (application shutdown, the device restore procedure of plan section 9.5, and tests
 * that select another device). With `VulkanInitializationOptions::create_display_device` it also
 * owns the display device of plan decision B5, which Qt Quick receives through
 * `QQuickGraphicsDevice::fromDeviceObjects` (phase VK18).
 *
 * Device-level Vulkan functions go through `PipelineDeviceFunctions()`, not through global
 * function pointers: on Windows the context can be a DLL (as `OpenClContext` is) and the volk
 * globals are not exported from it.
 *
 * Thread safety: `Create`, `Instance`, `IsCreated`, and `Destroy` lock one mutex. The caller must
 * not call `Destroy` while another thread uses the context.
 */
class VulkanContext {
 public:
  /**
   * @brief Creates the context of the process.
   *
   * Loads the Vulkan loader, creates the instance (Vulkan 1.3), reads the capabilities of each
   * physical device, selects one with `SelectVulkanDevice`, creates the pipeline device with one
   * queue of the pipeline queue family (`FindPipelineQueueFamily`), and creates the allocator.
   *
   * @throws std::logic_error When a context exists.
   * @throws std::runtime_error With the device name and the absent requirement when no device is
   *         usable, or a `VulkanError` when a Vulkan call fails. On failure no context exists and
   *         every object that the call created is destroyed; a later `Create` can run again.
   */
  static auto Create(const VulkanInitializationOptions& options) -> VulkanContext&;

  /// The context of the process; creates it with @p options as `Create` does when it does not
  /// exist. One lock covers the check and the creation. @p options has no effect on an existing
  /// context. @throws The exceptions of `Create`.
  static auto InstanceOrCreate(const VulkanInitializationOptions& options) -> VulkanContext&;

  /// The context of the process. @throws std::logic_error When `Create` has not run.
  static auto Instance() -> VulkanContext&;

  /// True when the context of the process exists.
  static auto IsCreated() -> bool;

  /// Waits until the pipeline device is idle and destroys the context. No effect without one.
  /// A context that exists at process exit is not destroyed by a static destructor (that would
  /// run under the loader lock of the DLL unload); the driver releases it with the process.
  static void Destroy();

  /// Validation errors that the validation layer reported in this process, over all contexts,
  /// including the creation and the destruction of the instance. Loader messages (message type
  /// GENERAL) go to the log as warnings and are not counted.
  static auto ValidationErrorCount() -> uint64_t;

  ~VulkanContext();
  VulkanContext(const VulkanContext&)                             = delete;
  auto operator=(const VulkanContext&) -> VulkanContext&          = delete;
  VulkanContext(VulkanContext&&)                                  = delete;
  auto               operator=(VulkanContext&&) -> VulkanContext& = delete;

  [[nodiscard]] auto VulkanInstance() const -> VkInstance { return instance_; }
  [[nodiscard]] auto PhysicalDevice() const -> VkPhysicalDevice { return physical_device_; }
  /// The capabilities of the selected physical device.
  [[nodiscard]] auto Capabilities() const -> const VulkanDeviceCapabilities& {
    return capabilities_;
  }
  [[nodiscard]] auto PipelineQueue() const -> const VulkanPipelineQueue& { return pipeline_queue_; }
  /**
   * @brief Submits @p submit to the pipeline queue with @p fence, under the queue lock.
   *
   * Several render devices (editor, thumbnails, export) run on threads of their own and share the
   * pipeline queue. A `VkQueue` needs external synchronization, so each submission to it goes
   * through this function. The lock covers `vkQueueSubmit2` only; the caller waits for @p fence
   * without the lock.
   *
   * @throws VulkanError When `vkQueueSubmit2` fails.
   */
  void               SubmitToPipelineQueue(const VkSubmitInfo2& submit, VkFence fence);
  /**
   * @brief Frees @p allocation of `PipelineAllocator()`; null is ignored (#1397).
   *
   * With `FreesMemoryAfterQueuedWork()` the memory stays until each submission that went to the
   * pipeline queue before this call is complete; else the call frees it at once. Destroy the
   * buffer or the image of the memory before the call: a submission that comes after the call
   * then cannot use the memory.
   *
   * Why: MoltenVK makes each buffer with `VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT` resident in
   * each dispatch that uses device addresses, for all buffers of the device (`useResources` of the
   * `MTLBuffer` of the buffer memory), in Metal command buffers that do not retain their
   * resources. A render thread that frees memory after its own batches are complete can thus free
   * memory that a command buffer of another render thread still names; Metal then stops that
   * command buffer (`InvalidResource`) and the device is lost.
   */
  void               FreeMemoryAfterQueuedWork(VmaAllocation allocation) noexcept;
  /// Frees the memory of `FreeMemoryAfterQueuedWork` whose earlier submissions are complete.
  /// `SubmitToPipelineQueue` and the waits of `VulkanBackend` call it.
  void               FreeCompletedMemory() noexcept;
  /// True when `FreeMemoryAfterQueuedWork` waits for the earlier submissions: on MoltenVK.
  [[nodiscard]] auto FreesMemoryAfterQueuedWork() const noexcept -> bool {
    return free_after_queued_work_.load(std::memory_order_relaxed);
  }
  /// Sets `FreesMemoryAfterQueuedWork`. The context sets it at creation; tests set it on other
  /// drivers to check the wait.
  void               SetFreesMemoryAfterQueuedWork(bool on) noexcept {
    free_after_queued_work_.store(on, std::memory_order_relaxed);
  }
  /// The memories that `FreeMemoryAfterQueuedWork` keeps now.
  [[nodiscard]] auto MemoryWaitingForQueuedWork() const -> std::size_t;
  /// The device-level functions of the pipeline device.
  [[nodiscard]] auto PipelineDeviceFunctions() const -> const VolkDeviceTable& {
    return pipeline_device_functions_;
  }
  /// The VMA allocator of the pipeline device (`VK_EXT_memory_budget`, buffer device addresses,
  /// and `VK_EXT_memory_priority` when the device has it).
  [[nodiscard]] auto PipelineAllocator() const -> VmaAllocator { return pipeline_allocator_; }
  /// The extensions that the pipeline device has enabled, sorted.
  [[nodiscard]] auto PipelineDeviceExtensions() const -> const std::vector<std::string>& {
    return pipeline_device_extensions_;
  }
  /// The extensions that the instance has enabled (Qt Quick reads them through
  /// `QVulkanInstance::setExtensions`).
  [[nodiscard]] auto InstanceExtensions() const -> const std::vector<std::string>& {
    return instance_extensions_;
  }
  /// True when the context has the display device (`create_display_device`).
  [[nodiscard]] auto HasDisplayDevice() const -> bool {
    return display_queue_.device != VK_NULL_HANDLE;
  }
  /// The queue of the display device; empty without one.
  [[nodiscard]] auto DisplayQueue() const -> const VulkanDisplayQueue& { return display_queue_; }
  /// The device-level functions of the display device.
  [[nodiscard]] auto DisplayDeviceFunctions() const -> const VolkDeviceTable& {
    return display_device_functions_;
  }
  /// The extensions that the display device has enabled, sorted.
  [[nodiscard]] auto DisplayDeviceExtensions() const -> const std::vector<std::string>& {
    return display_device_extensions_;
  }
  /// The index of the first memory type of the physical device in @p type_bits with
  /// @p properties. @throws std::runtime_error When no type has them.
  [[nodiscard]] auto FindMemoryType(uint32_t type_bits, VkMemoryPropertyFlags properties) const
      -> uint32_t;
  /// True when the pipeline device has `VK_EXT_memory_priority` enabled.
  [[nodiscard]] auto PipelineMemoryPriorityEnabled() const -> bool;
  /// True when the editor can display the frames of this context: the display device on Windows
  /// (phase VK18), the exported `MTLDevice` on macOS (phase VK24).
  [[nodiscard]] auto HasEditorDisplay() const -> bool;
  /// macOS: the `MTLDevice` (`id<MTLDevice>`) of the pipeline device, exported with
  /// `VK_EXT_metal_objects`; Qt Quick renders on it (phase VK24). Null elsewhere and on a device
  /// without the extension. The context keeps it valid.
  [[nodiscard]] auto MetalDevice() const -> void* { return metal_device_; }
  /**
   * @brief macOS: the `MTLTexture` (`id<MTLTexture>`) of @p image, an image of the pipeline device
   * created with `VkExportMetalObjectCreateInfoEXT` and bound to its memory (phase VK24).
   * The texture is valid while the image is; it is not retained for the caller.
   * @throws std::runtime_error Without `VK_EXT_metal_objects`, on another platform, or when the
   *         image exports no texture.
   */
  [[nodiscard]] auto ExportMetalTexture(VkImage image) const -> void*;
  /// A timestamp of the pipeline device and the time of `std::chrono::steady_clock` at one moment.
  struct PipelineClockSample {
    std::uint64_t device_ticks = 0;
    std::int64_t  host_ns      = 0;
  };
  /**
   * @brief Samples the device clock of the pipeline device and the host clock together
   * (`VK_KHR_calibrated_timestamps` or `VK_EXT_calibrated_timestamps`), so timestamps of the
   * pipeline queue map to host time. The preview diagnostics use it (#1269).
   * @return None without the extension, without a host time domain, or when the call fails.
   */
  [[nodiscard]] auto SamplePipelineClock() const -> std::optional<PipelineClockSample>;

  /// One finished batch of the pipeline queue, in steady_clock ns (preview diagnostics, #1269).
  struct QueueBatchTrace {
    /// The name its command context gave (`VulkanCommandContext::SetQueueTraceSource`).
    const char*  source    = "";
    std::int64_t submit_ns = 0;
    std::int64_t start_ns  = 0;
    std::int64_t end_ns    = 0;
  };
  /// From the first call on, every command context timestamps each of its batches.
  void               EnableQueueTrace() noexcept;
  [[nodiscard]] auto QueueTraceEnabled() const noexcept -> bool;
  /// Keeps @p batch among the last 256 finished batches.
  void               NoteQueueBatch(const QueueBatchTrace& batch);
  /// The kept batches whose GPU time overlaps [@p from_ns, @p to_ns), in start order.
  [[nodiscard]] auto QueueBatchesBetween(std::int64_t from_ns, std::int64_t to_ns) const
      -> std::vector<QueueBatchTrace>;
  /// True when the instance has `VK_LAYER_KHRONOS_validation`.
  [[nodiscard]] auto ValidationLayerEnabled() const -> bool {
    return debug_messenger_ != VK_NULL_HANDLE;
  }
  /// The shader modules of the pipeline device (kernel folder of the options).
  [[nodiscard]] auto ShaderModules() -> VulkanShaderModuleRegistry& { return *shader_modules_; }
  /// The compute pipelines of the pipeline device. `StorePipelineCache` and `Destroy` write its
  /// data to the pipeline cache file.
  [[nodiscard]] auto ComputePipelines() -> VulkanComputePipelineCache& {
    return *compute_pipelines_;
  }
  /**
   * @brief Writes the pipeline cache data to the pipeline cache file when a pipeline was created
   * after the file was read or last written. The application calls it at exit, after its renders
   * have ended: the context of the application is not destroyed at exit (see `Destroy`), so
   * `Destroy` does not write the file then. A failure is a log warning; the next start compiles
   * the missing pipelines again. Thread safety: as `VulkanComputePipelineCache::StoreToDisk`.
   */
  void StorePipelineCache() noexcept;

 private:
  VulkanContext() = default;

  /// Creates the objects of a new context. The caller holds the lock of the process context.
  static auto CreateUnlocked(const VulkanInitializationOptions& options)
      -> std::unique_ptr<VulkanContext>;

  void                     CreateInstance(const VulkanInitializationOptions& options);
  void                     SelectPhysicalDevice(const VulkanInitializationOptions& options);
  void                     CreatePipelineDevice(bool external_memory);
  void                     CreateDisplayDevice(const VulkanInitializationOptions& options);
  void                     CreatePipelineAllocator();
  void                     CreateKernelObjects(const VulkanInitializationOptions& options);
  /// Destroys the objects in the reverse order of creation. Safe on a partly created context.
  void                     Release() noexcept;

  VkInstance               instance_        = VK_NULL_HANDLE;
  VkDebugUtilsMessengerEXT debug_messenger_ = VK_NULL_HANDLE;
  VkPhysicalDevice         physical_device_ = VK_NULL_HANDLE;
  VulkanDeviceCapabilities capabilities_;
  VulkanPipelineQueue      pipeline_queue_;
  std::mutex               pipeline_queue_mutex_;
  /// The value of the last submission to the pipeline queue (under @ref pipeline_queue_mutex_).
  /// Each submission signals @ref queue_timeline_ with its value when it is complete.
  std::uint64_t            submitted_value_ = 0;
  VkSemaphore              queue_timeline_  = VK_NULL_HANDLE;
  /// The completed value of @ref queue_timeline_; 0 when the query fails (device lost).
  [[nodiscard]] auto       CompletedQueueValue() const noexcept -> std::uint64_t;
  /// A memory of `FreeMemoryAfterQueuedWork` and the last submission that can name it.
  struct MemoryAfterQueuedWork {
    VmaAllocation allocation = VK_NULL_HANDLE;
    std::uint64_t value      = 0;
  };
  std::atomic<bool>                  free_after_queued_work_{false};
  mutable std::mutex                 memory_after_queued_work_mutex_;
  std::vector<MemoryAfterQueuedWork> memory_after_queued_work_;
  VolkDeviceTable          pipeline_device_functions_{};
  std::vector<std::string> pipeline_device_extensions_;
  /// `vkGetCalibratedTimestampsKHR` (or the EXT form) of the pipeline device; null without it.
  PFN_vkGetCalibratedTimestampsKHR calibrated_timestamps_ = nullptr;
  /// The host time domain of @ref calibrated_timestamps_ (the clock of `steady_clock`).
  VkTimeDomainKHR                  host_time_domain_      = VK_TIME_DOMAIN_DEVICE_KHR;
  std::atomic<bool>                queue_trace_enabled_{false};
  mutable std::mutex               queue_trace_mutex_;
  std::vector<QueueBatchTrace>     queue_trace_;
  std::size_t                      queue_trace_next_ = 0;
  std::vector<std::string> instance_extensions_;
  VulkanDisplayQueue       display_queue_;
  VolkDeviceTable          display_device_functions_{};
  std::vector<std::string> display_device_extensions_;
  /// macOS: the exported MTLDevice and `vkExportMetalObjectsEXT` of the pipeline device.
  void*                    metal_device_         = nullptr;
  PFN_vkVoidFunction       export_metal_objects_ = nullptr;
  VmaAllocator             pipeline_allocator_ = VK_NULL_HANDLE;
  std::unique_ptr<VulkanShaderModuleRegistry> shader_modules_;
  std::unique_ptr<VulkanComputePipelineCache> compute_pipelines_;
  bool                     loader_initialized_ = false;
};

}  // namespace alcedo::vulkan
