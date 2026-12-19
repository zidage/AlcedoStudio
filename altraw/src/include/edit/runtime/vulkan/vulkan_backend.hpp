//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_VULKAN

// clang-format off
#include <volk.h>
#include <vma/vk_mem_alloc.h>
// clang-format on

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "edit/geometry/types.hpp"
#include "edit/runtime/ai_mask_coverage_work.hpp"
#include "edit/runtime/byte_range.hpp"
#include "edit/runtime/content_key.hpp"
#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/vulkan/vulkan_command_context.hpp"
#include "gpu/gpu_device_memory.hpp"
#include "vulkan/vulkan_context.hpp"

namespace altraw {

inline constexpr std::uint32_t kVulkanDagBackendCapabilityVersion = 1;

/**
 * @brief A 3D LUT of the LUT cache of `VulkanBackend` (phase VK8): the Vulkan form of
 * `OpenClLutBinding`.
 *
 * @ref address is the device address of the RGBA32F voxels (X fastest). It stays valid for each
 * recording that uses it: an entry that leaves the cache is given back by the lifetime rule of
 * `VulkanBackend`. @ref edge_size 0 is the dummy LUT (a 16-byte buffer that no kernel reads).
 */
struct VulkanLutBinding {
  VkDeviceAddress address     = 0;
  std::uint64_t   resource_id = 0;
  std::uint32_t   edge_size   = 0;
};

/**
 * @brief The Vulkan resource factory of the render workspace (plan section 4.1, phase VK2).
 *
 * Satisfies the concept `RenderBackend`. `BasicRenderDevice<VulkanBackend>` and
 * `BasicRenderWorkspace<VulkanBackend>` use it as they use the OpenCL backend.
 *
 * Resources:
 * - `Buffer`: a `VkBuffer` with a device address (`DevicePointer()` is the address). A kernel
 *   reads a buffer through its address in the push constants (plan section 4.2).
 * - `Texture2D`: a `VkImage` with optimal tiling and one `VkImageView`, in
 *   `VK_IMAGE_LAYOUT_GENERAL` after its first use. Storage, sampled, and transfer usage.
 * - `SceneWorkImage`: an RGBA32F row-major buffer, as in the OpenCL backend.
 *
 * Memory (plan section 4.2): each allocation is in the device-local heap through VMA. Before each
 * allocation the backend reads the `VK_EXT_memory_budget` values of the heap. The memory limit is
 * the budget minus @ref kBudgetReserveBytes. An allocation fails with its size and the limit when
 * its size alone is above the memory limit, or when the live bytes of this backend plus the size
 * are above the application limit (@ref SetMemoryLimitBytes); its text names
 * `VK_ERROR_OUT_OF_DEVICE_MEMORY`, so its error record is `out_of_device_memory` and the renderer
 * runs the render again after the cache release (#1301). An allocation that takes the heap
 * usage of the process above the memory limit goes on and writes `gpu.alloc.above_budget` once:
 * Windows then keeps a part of the process in shared memory (#1271). The allocations have the
 * memory priority @ref kWorkingSetPriority.
 *
 * Lifetime of a released resource: `Reset` of a buffer or a texture gives its Vulkan objects back
 * to the backend. The backend destroys them when every batch that can use them is complete: the
 * batches that are submitted, and the open recording when one exists. So a resource that an
 * unfinished submission uses stays alive until its fence signals.
 *
 * Submission: transfers record into the command buffer of the command context. `Submit` submits
 * the recording as one batch. `Wait` submits a recording that is still open, waits for every
 * batch of the context, and completes the render submission. A download records its copy, submits
 * the recording, and waits for it, so the host has the bytes when it returns.
 *
 * Preconditions: `VulkanContext` exists from the construction to the destruction. Each command
 * context that recorded commands for this backend is destroyed, or waited, before the backend.
 * Not thread-safe; one render thread uses it.
 */
class VulkanBackend {
 public:
  static constexpr std::uint32_t kCapabilityVersion    = kVulkanDagBackendCapabilityVersion;
  static constexpr const char*   kName                 = "Vulkan";
  /// An allocation above the memory limit fails (plan section 4.2), and the limit counts every
  /// owner of the process on the heap. The runtime therefore gives back device memory that it
  /// does not need before a Develop allocates its full-resolution images (#1271): the Develop
  /// results that the Develop replaces, and the session of AI Denoise after its run. An export
  /// keeps the session as kept memory instead (#1287).
  static constexpr bool          kEnforcesDeviceMemoryLimit = true;
  /// Plan section 4.2 (VX5): the budget of the heap minus this reserve is the memory limit.
  static constexpr std::size_t   kBudgetReserveBytes   = std::size_t{512} << 20;
  /// The limit of the transient arena is 3/4 of the device-local heap and at least this value
  /// (#1615): on a small heap the memory limit and the driver decide, not a part of the heap size.
  static constexpr std::size_t   kMinTransientLimitBytes = std::size_t{12} << 30;
  /// `VK_EXT_memory_priority` value of the allocations of this backend (plan section 4.2, VX5).
  static constexpr float         kWorkingSetPriority   = 0.8F;
  /// `VK_EXT_memory_priority` value of the LUT cache entries (plan section 4.2, VX5: Windows
  /// evicts the low priority first).
  static constexpr float         kCachePriority        = 0.2F;
  /// The default byte budget of the LUT cache (the OpenCL value).
  static constexpr std::size_t   kDefaultLutByteBudget = std::size_t{64} << 20;

  class Buffer {
   public:
    Buffer() = default;
    ~Buffer();
    Buffer(const Buffer&)                    = delete;
    auto operator=(const Buffer&) -> Buffer& = delete;
    Buffer(Buffer&& other) noexcept;
    auto               operator=(Buffer&& other) noexcept -> Buffer&;

    /// The device address as a pointer. Not a host address.
    [[nodiscard]] auto DevicePointer() const -> void* {
      return reinterpret_cast<void*>(static_cast<std::uintptr_t>(address_));
    }
    [[nodiscard]] auto DeviceAddress() const -> VkDeviceAddress { return address_; }
    [[nodiscard]] auto Native() const -> VkBuffer { return buffer_; }
    [[nodiscard]] auto Bytes() const -> std::size_t { return bytes_; }
    [[nodiscard]] auto ResourceId() const -> std::uint64_t { return resource_id_; }
    [[nodiscard]] auto Empty() const -> bool { return buffer_ == VK_NULL_HANDLE; }
    /// Gives the buffer back to the backend; see the lifetime rule of `VulkanBackend`.
    void               Reset() noexcept;

   private:
    friend class VulkanBackend;
    Buffer(VulkanBackend* owner, VkBuffer buffer, VmaAllocation allocation, VkDeviceAddress address,
           std::size_t bytes, std::uint64_t resource_id);

    VulkanBackend*  owner_       = nullptr;
    VkBuffer        buffer_      = VK_NULL_HANDLE;
    VmaAllocation   allocation_  = VK_NULL_HANDLE;
    VkDeviceAddress address_     = 0;
    std::size_t     bytes_       = 0;
    std::uint64_t   resource_id_ = 0;
  };

  class Texture2D {
   public:
    Texture2D() = default;
    ~Texture2D();
    Texture2D(const Texture2D&)                    = delete;
    auto operator=(const Texture2D&) -> Texture2D& = delete;
    Texture2D(Texture2D&& other) noexcept;
    auto               operator=(Texture2D&& other) noexcept -> Texture2D&;

    [[nodiscard]] auto Native() const -> VkImage { return image_; }
    [[nodiscard]] auto View() const -> VkImageView { return view_; }
    [[nodiscard]] auto Bytes() const -> std::size_t { return bytes_; }
    [[nodiscard]] auto Width() const -> std::uint32_t { return width_; }
    [[nodiscard]] auto Height() const -> std::uint32_t { return height_; }
    [[nodiscard]] auto Format() const -> TextureFormat { return format_; }
    [[nodiscard]] auto ResourceId() const -> std::uint64_t { return resource_id_; }
    [[nodiscard]] auto Empty() const -> bool { return image_ == VK_NULL_HANDLE; }
    /// The `VK_EXT_memory_priority` value of the allocation (plan section 4.2): @ref
    /// kWorkingSetPriority, or @ref kCachePriority for a cache entry; 0 when empty.
    [[nodiscard]] auto MemoryPriority() const -> float { return memory_priority_; }
    /// Gives the image back to the backend; see the lifetime rule of `VulkanBackend`.
    void               Reset() noexcept;

   private:
    friend class VulkanBackend;
    Texture2D(VulkanBackend* owner, VkImage image, VkImageView view, VmaAllocation allocation,
              std::size_t bytes, std::uint32_t width, std::uint32_t height, TextureFormat format,
              std::uint64_t resource_id, float memory_priority);

    VulkanBackend* owner_           = nullptr;
    VkImage        image_           = VK_NULL_HANDLE;
    VkImageView    view_            = VK_NULL_HANDLE;
    VmaAllocation  allocation_      = VK_NULL_HANDLE;
    std::size_t    bytes_           = 0;
    std::uint32_t  width_           = 0;
    std::uint32_t  height_          = 0;
    TextureFormat  format_          = TextureFormat::R8;
    std::uint64_t  resource_id_     = 0;
    float          memory_priority_ = 0.0F;
  };

  /// RGBA32F row-major buffer used only as a scene-work member (as in the OpenCL backend).
  class SceneWorkImage {
   public:
    SceneWorkImage() = default;
    SceneWorkImage(Buffer buffer, std::uint32_t width, std::uint32_t height)
        : buffer_(std::move(buffer)), width_(width), height_(height) {}
    SceneWorkImage(const SceneWorkImage&)                             = delete;
    auto operator=(const SceneWorkImage&) -> SceneWorkImage&          = delete;
    SceneWorkImage(SceneWorkImage&&)                                  = default;
    auto               operator=(SceneWorkImage&&) -> SceneWorkImage& = default;

    [[nodiscard]] auto Native() const -> VkBuffer { return buffer_.Native(); }
    [[nodiscard]] auto DevicePointer() const -> void* { return buffer_.DevicePointer(); }
    [[nodiscard]] auto Bytes() const -> std::size_t { return buffer_.Bytes(); }
    [[nodiscard]] auto Width() const -> std::uint32_t { return width_; }
    [[nodiscard]] auto Height() const -> std::uint32_t { return height_; }
    [[nodiscard]] auto Format() const -> TextureFormat { return TextureFormat::Rgba32f; }
    [[nodiscard]] auto ResourceId() const -> std::uint64_t { return buffer_.ResourceId(); }
    [[nodiscard]] auto Empty() const -> bool { return buffer_.Empty(); }
    [[nodiscard]] auto Storage() -> Buffer& { return buffer_; }
    [[nodiscard]] auto Storage() const -> const Buffer& { return buffer_; }

    void               Reset() noexcept {
      buffer_.Reset();
      width_  = 0;
      height_ = 0;
    }

   private:
    Buffer        buffer_{};
    std::uint32_t width_  = 0;
    std::uint32_t height_ = 0;
  };

  using Slab           = Buffer;
  using CommandContext = VulkanCommandContext;

  /// @throws std::logic_error Without a `VulkanContext`.
  VulkanBackend();
  /// Destroys the resources that are given back. See the preconditions of the class.
  ~VulkanBackend();
  VulkanBackend(const VulkanBackend&)                                  = delete;
  auto               operator=(const VulkanBackend&) -> VulkanBackend& = delete;

  // ---- Resources --------------------------------------------------------------------------

  /**
   * @brief A device-local buffer of @p bytes with a device address. Zero gives an empty buffer.
   * @throws std::runtime_error With the size and the limit when the size is above
   *         @ref MaxSlabBytes or above the memory limit, or a `VulkanError` from VMA.
   */
  [[nodiscard]] auto CreateBuffer(std::size_t bytes) -> Buffer;
  [[nodiscard]] auto CreateSlab(std::size_t bytes) -> Buffer { return CreateBuffer(bytes); }
  /// Vulkan 1.3 `maxBufferSize` aligned down to 256 bytes, or the value of @ref SetMaxSlabBytes.
  [[nodiscard]] auto MaxSlabBytes() const -> std::size_t;
  /// Three quarters of the device-local heap: the sum limit of the transient arena.
  [[nodiscard]] auto MaxTransientBytes() const -> std::size_t;
  /// Test hook: replaces @ref MaxSlabBytes. Zero restores the device value.
  void               SetMaxSlabBytes(std::size_t bytes) { max_slab_bytes_override_ = bytes; }
  /**
   * @brief A device-local image of @p format. A zero size gives an empty texture.
   * @throws std::runtime_error With the size and the limit when the image is larger than
   *         `maxImageDimension2D` or above the memory limit, with the format name when the device
   *         has no storage and transfer support for it, or a `VulkanError` from VMA.
   */
  [[nodiscard]] auto CreateTexture2D(std::uint32_t width, std::uint32_t height,
                                     TextureFormat format) -> Texture2D;
  /**
   * @brief @ref CreateTexture2D for an entry of a cache that keeps it after the render, with the
   * memory priority @ref kCachePriority (plan section 4.2, VX5: Windows evicts the low priority
   * first). The AI Mask coverage cache allocates its coverage textures with it (phase VK11).
   */
  [[nodiscard]] auto CreateCacheTexture2D(std::uint32_t width, std::uint32_t height,
                                          TextureFormat format) -> Texture2D;
  /// One RGBA32F scene-work member as a row-major buffer.
  [[nodiscard]] auto CreateSceneWorkImage(std::uint32_t width, std::uint32_t height)
      -> SceneWorkImage;

  // ---- Transfers (recorded into the command context) ---------------------------------------

  /// Records a copy of @p bytes to @p buffer at @p offset. The bytes are copied at the call.
  /// @throws std::runtime_error For a range outside the buffer.
  void UploadBufferRange(Buffer& buffer, std::uint32_t offset, std::span<const std::byte> bytes,
                         CommandContext& command_context);
  /**
   * @brief Records a fill of @p bytes of @p buffer at @p offset with the 32-bit @p value
   * (`vkCmdFillBuffer`): the Vulkan form of `OpenClBackend::FillDeviceMemory` (phase VK5).
   * @throws std::runtime_error For a range outside the buffer, or an offset or a size that is not
   *         a multiple of 4. Nothing is recorded.
   */
  void FillBufferRange(Buffer& buffer, std::uint32_t offset, std::size_t bytes, std::uint32_t value,
                       CommandContext& command_context);
  /// Copies the range of @p buffer to @p out. Submits the recording and waits for it.
  void DownloadBufferRange(const Buffer& buffer, std::uint32_t offset, std::span<std::byte> out,
                           CommandContext& command_context);
  /// Records a copy of the packed pixels @p bytes (width * height * texel bytes) to @p texture.
  void UploadTexture2D(Texture2D& texture, std::span<const std::byte> bytes,
                       CommandContext& command_context);
  /// Records a copy of the packed R8 pixels of @p rectangle to @p texture.
  /// @throws std::runtime_error For a texture that is not R8 or a rectangle outside it.
  void UploadR8TextureRect(Texture2D& texture, RectI rectangle, std::span<const std::byte> bytes,
                           CommandContext& command_context);
  /// Copies the packed pixels of @p texture to @p out. Submits the recording and waits for it.
  /// With the export split of @p command_context, each band of rows is a submission of its own.
  void DownloadTexture2D(const Texture2D& texture, std::span<std::byte> out,
                         CommandContext& command_context);
  /// Records a copy of @p src to @p dst (same size and format).
  void CopyTexture2D(const Texture2D& src, Texture2D& dst, CommandContext& command_context);
  /**
   * @brief Copies the RGBA32F @p src into the frame image @p target of the editor viewport and
   * waits for the copy (phase VK18, plan section 4.2).
   *
   * Records the move of the frame image from `VK_IMAGE_LAYOUT_UNDEFINED` (its old content is not
   * kept) to `TRANSFER_DST_OPTIMAL`, the copy, and the release of the image to
   * `VK_QUEUE_FAMILY_EXTERNAL` in `SHADER_READ_ONLY_OPTIMAL`; the display device acquires it in
   * the Qt Quick frame that samples it. Submits the recording with the earlier recorded commands
   * and waits for every batch, so the frame is complete before the viewport receives it.
   * @throws std::runtime_error For a texture that is not RGBA32F or a target of another size, and
   *         the errors of the submission.
   */
  void PresentTexture2D(const Texture2D& src, VkImage target, std::uint32_t target_width,
                        std::uint32_t target_height, CommandContext& command_context);
  /**
   * @brief Records a copy of @p rectangle of @p src to all of @p dst: the Vulkan form of
   * `OpenClImage::CropTo` (phase VK5).
   * @throws std::runtime_error For an empty texture, two textures of different formats, a
   *         rectangle that is empty or not inside @p src, or a @p dst that is not the size of
   *         @p rectangle. Nothing is recorded.
   */
  void CopyTexture2DRegion(const Texture2D& src, RectI rectangle, Texture2D& dst,
                           CommandContext& command_context);
  /// Records a copy of packed pixels from @p src at @p src_offset to all of @p dst.
  void CopyBufferToImage(const Buffer& src, std::uint32_t src_offset, Texture2D& dst,
                         CommandContext& command_context);
  /// Records a copy of all of @p src as packed pixels to @p dst at @p dst_offset.
  void CopyImageToBuffer(const Texture2D& src, Buffer& dst, std::uint32_t dst_offset,
                         CommandContext& command_context);

  /**
   * @brief Records the AI Mask Feather and Expand of the workspace coverage cache (SM8.3): the
   * passes of @p dispatch into @p textures, the form of `OpenClBackend::RecordAiMaskEdge`
   * (phase VK11, kernel group `ai_mask_coverage`).
   *
   * The Expand steps run the morphology kernel into the work textures (the last one into the
   * output without Feather); the Feather runs the horizontal pass into `feather_rows` and the
   * vertical pass into the output. The Feather half kernel goes to a buffer of this call that is
   * given back at the end of the call; the lifetime rule keeps it until its batch completes.
   * Records into the open recording of @p command_context; does not submit or wait.
   *
   * @throws std::runtime_error "VulkanBackend::RecordAiMaskEdge: ..." for a dispatch without work,
   *         a Feather radius above `kAiMaskFeatherMaximumRadius`, or a missing texture or a texture
   *         of the wrong size or format; nothing is recorded. Errors of the upload or the pipeline
   *         cache propagate.
   */
  void RecordAiMaskEdge(const AiMaskEdgeDispatch&            dispatch,
                        const AiMaskEdgeTextures<Texture2D>& textures,
                        CommandContext&                      command_context);

  // ---- LUT cache and pass resources (phase VK8) ---------------------------------------------

  /**
   * @brief The device buffer of the 3D LUT @p packed_rgba with @p edge voxels on each axis, from
   * the LUT cache by content key: the Vulkan form of `OpenClBackend::AcquireLut`.
   *
   * A hit (same @p key and @p edge) records nothing and returns the entry. A miss creates a buffer
   * with the memory priority @ref kCachePriority, records the upload, and adds the entry. Before
   * the miss allocates, the least recently used entries leave the cache until the new entry fits
   * in the byte budget (@ref SetLutByteBudget). An entry that leaves the cache is given back by the
   * lifetime rule of this class, so a recording that uses it stays valid.
   *
   * @return @ref DummyLut for an empty key, an edge below 2, or no bytes.
   * @throws std::runtime_error From the allocation or the upload; the entry is not added.
   */
  [[nodiscard]] auto AcquireLut(ContentKey key, std::span<const std::byte> packed_rgba,
                                std::uint32_t edge, CommandContext& command_context)
      -> VulkanLutBinding;
  /**
   * @brief A device buffer of @p bytes in the byte budget and the cache of @ref AcquireLut: the
   * Vulkan form of `OpenClBackend::AcquireKeyedBuffer` (phase VK13).
   *
   * The film print reads the tables of a selection through this function. @p key names the
   * bytes; the binding has an edge of 0. A hit records nothing; the upload of a miss counts in
   * @ref LutUploadBytes.
   * @throws std::runtime_error For an empty key or table, and from the allocation or the upload.
   */
  [[nodiscard]] auto AcquireKeyedBuffer(ContentKey key, std::span<const std::byte> bytes,
                                        CommandContext& command_context) -> VulkanLutBinding;
  /// A 16-byte buffer for a kernel argument that no kernel reads (edge 0), created on first use.
  [[nodiscard]] auto DummyLut() -> VulkanLutBinding;
  /// The byte budget of the LUT cache; zero removes the limit. Removes the least recently used
  /// entries above a lower budget at once.
  void               SetLutByteBudget(std::size_t bytes);
  [[nodiscard]] auto LutCacheBytes() const -> std::size_t { return lut_cache_bytes_; }
  [[nodiscard]] auto LutCacheEntryCount() const -> std::size_t { return lut_cache_.size(); }
  /// Bytes that @ref AcquireLut uploaded since @ref ResetCounters.
  [[nodiscard]] auto LutUploadBytes() const -> std::uint64_t { return lut_upload_bytes_; }
  [[nodiscard]] auto LastLutResourceId() const -> std::uint64_t { return last_lut_resource_id_; }

  /**
   * @brief A 1x1 storage image of @p format for a binding that a kernel does not read, created on
   * first use: the Vulkan form of the OpenCL dummy scene images (phase VK8). One image fills each
   * unused binding of its format; its content is undefined.
   * @throws std::invalid_argument For a format other than RGBA32F and R8.
   */
  [[nodiscard]] auto DummyStorageImage(TextureFormat format) -> const Texture2D&;

  /// The hash of the fused command offsets of the last Grade that uploaded them (the OpenCL and
  /// Metal rule of `UploadFusedCommands`).
  [[nodiscard]] auto GradeCommandTopologyHash() const -> std::uint64_t {
    return grade_command_topology_hash_;
  }
  void SetGradeCommandTopologyHash(std::uint64_t hash) { grade_command_topology_hash_ = hash; }

  // ---- State of pass modules (phase VK16) ----------------------------------------------------
  /**
   * @brief State that a pass module keeps on the backend: the DemosaicNet weights and the neural
   * tile workspace (phase VK16; the OpenCL backend keeps `OpenClNeuralSessionWorkspace`). The
   * module defines the type. The backend destroys the attachments before its own resources, so the
   * buffers of an attachment go back to the backend by its lifetime rule.
   */
  class Attachment {
   public:
    Attachment()                                     = default;
    Attachment(const Attachment&)                    = delete;
    auto operator=(const Attachment&) -> Attachment& = delete;
    virtual ~Attachment()                            = default;
  };
  enum class AttachmentSlot : std::uint8_t {
    NeuralDemosaicModels,     ///< kept until the backend is destroyed
    NeuralDemosaicWorkspace,  ///< released after each Develop
  };
  /// The attachment of @p slot, or null.
  [[nodiscard]] auto GetAttachment(AttachmentSlot slot) const -> Attachment* {
    return attachments_[static_cast<std::size_t>(slot)].get();
  }
  /// Replaces the attachment of @p slot (null destroys it).
  void SetAttachment(AttachmentSlot slot, std::unique_ptr<Attachment> attachment) {
    attachments_[static_cast<std::size_t>(slot)] = std::move(attachment);
  }
  /// Destroys the neural tile workspace; the model weights stay. `BasicRenderDevice` calls it after
  /// the Develop of a render, as for the OpenCL and CUDA devices.
  void ReleaseNeuralDemosaicWorkspace() {
    SetAttachment(AttachmentSlot::NeuralDemosaicWorkspace, nullptr);
  }

  // ---- Recording support of the pass encoders ----------------------------------------------

  /**
   * @brief The command buffer of the open recording of @p command_context for one command.
   *
   * Opens a recording when none is open. Records a memory barrier first when the recording is new
   * or an earlier command of it wrote memory. After a command that writes, the caller calls
   * `VulkanCommandContext::NoteWrite`.
   */
  [[nodiscard]] auto BeginCommand(CommandContext& command_context) -> VkCommandBuffer;
  /// Records the move of @p texture to `VK_IMAGE_LAYOUT_GENERAL` when it is its first use.
  /// @pre `BeginCommand` opened the recording of @p command_context.
  void               PrepareImage(const Texture2D& texture, CommandContext& command_context);

  // ---- Submission --------------------------------------------------------------------------

  /// Submits the open recording as one batch; the render submission is then in flight.
  void               Submit(CommandContext& command_context);
  /// Submits an open recording, waits for every batch of @p command_context, and completes the
  /// render submission in flight. Destroys the resources that no batch uses now.
  void               Wait(CommandContext& command_context);
  /// Submits an open recording and waits for every batch of @p command_context, without a change
  /// of the render submission in flight: the render records on after the call (phase VK6, the
  /// Develop scratch rule of `PlanExecutor`). Destroys the resources that no batch uses now.
  void               SynchronizeRecordedWork(CommandContext& command_context);

  [[nodiscard]] auto HasInFlightSubmission() const -> bool { return in_flight_submission_ != 0; }
  [[nodiscard]] auto CompletedSubmission() const -> std::uint64_t { return completed_submission_; }
  [[nodiscard]] auto IsResourceBusy(std::uint64_t submitted_on) const -> bool {
    return submitted_on != 0 && submitted_on > completed_submission_;
  }
  [[nodiscard]] auto NextSubmissionId() -> std::uint64_t { return ++next_submission_; }

  // ---- Memory ------------------------------------------------------------------------------

  /// The application memory limit of this backend; zero removes it.
  void               SetMemoryLimitBytes(std::size_t bytes) { memory_limit_bytes_ = bytes; }
  /// Budget and usage of the device-local heap (`VK_EXT_memory_budget`), as free and total bytes.
  [[nodiscard]] auto QueryDeviceMemory() const -> GpuDeviceMemorySnapshot;
  [[nodiscard]] auto AllocationTotals() const -> GpuBackendAllocationTotals {
    return {.live_bytes = live_bytes_, .live_allocations = live_allocations_};
  }
  /// Resources that are given back and wait for their batches.
  [[nodiscard]] auto RetiredResourceCount() const -> std::size_t { return retired_.size(); }

  /**
   * @brief Keep the device memory of the resources given back from now on, for the next
   *        resources (#1283). Off by default; turning it off releases the kept memory.
   *
   * Windows clears new device memory before the first submission that uses it: about 40 ms for
   * a 45 megapixel RGBA32F image on the RTX 3080 Laptop GPU. An export renders the photos of its
   * queue one after the other with about the same sizes, so a render that takes the memory of the
   * previous one has no clear.
   *
   * With the keep on, a buffer or an image is created on memory of its own requirements (not a
   * dedicated allocation of the resource), so the memory can hold another resource after it: a
   * portrait photo takes the memory of the images of a landscape photo. A creation takes the
   * smallest kept memory of a compatible memory type and the same memory priority that holds
   * its requirements and is at most 1 / @ref kKeptMemoryFitDivisor larger than them; with none it
   * allocates new memory. A
   * resource created with the keep off is destroyed with its memory as before.
   *
   * The kept memory counts in the heap usage and in the live bytes. A creation that finds no
   * kept memory for it and would take the heap usage above the memory limit, or the live bytes
   * above the application limit, releases the kept memory first, with the memory that
   * @ref KeepMemoryOutsideTheDevice keeps.
   *
   * Each call with true starts a new use (the renderer calls it at the start of each export):
   * memory kept in the use before the last one that no creation took since is released, so a
   * queue holds about the memory of one render.
   */
  void               SetKeepFreedMemory(bool keep);
  [[nodiscard]] auto KeepsFreedMemory() const -> bool { return keep_freed_memory_; }
  /// Releases the kept memory, and calls the release of @ref KeepMemoryOutsideTheDevice; the
  /// setting of @ref SetKeepFreedMemory stays.
  void               ReleaseKeptMemory() noexcept;
  /**
   * @brief Keeps memory of the process outside this device on the heap of this device as kept
   *        memory (#1287): the AI Denoise session that an export keeps for the next export of its
   *        queue.
   *
   * @ref ReleaseKeptMemory calls @p release once and forgets it: at the end of the queue, at a
   * render without the keep (@ref SetKeepFreedMemory with false), and before a creation that would
   * go above a limit. A later call replaces @p release without calling it. @p release must not
   * throw.
   */
  void               KeepMemoryOutsideTheDevice(std::function<void()> release);
  /// True while @ref KeepMemoryOutsideTheDevice has a release that was not called.
  [[nodiscard]] auto KeepsMemoryOutsideTheDevice() const -> bool {
    return static_cast<bool>(kept_outside_release_);
  }
  /// Bytes of the kept memory.
  [[nodiscard]] auto KeptMemoryBytes() const -> std::size_t { return kept_bytes_; }
  /// The largest live bytes since the last @ref ResetPeakBytes; the kept memory counts.
  [[nodiscard]] auto PeakLiveBytes() const -> std::size_t { return peak_live_bytes_; }
  /// The largest live bytes without the kept memory since the last @ref ResetPeakBytes: the
  /// memory that the resources of the renders needed at one time.
  [[nodiscard]] auto PeakUsedBytes() const -> std::size_t { return peak_used_bytes_; }
  /// Starts a new measurement of @ref PeakLiveBytes and @ref PeakUsedBytes at the current values.
  void               ResetPeakBytes() noexcept {
    peak_live_bytes_ = live_bytes_;
    peak_used_bytes_ = live_bytes_ - (std::min)(live_bytes_, kept_bytes_);
  }
  /// Creations that took kept memory since the last @ref ResetCounters.
  [[nodiscard]] auto KeptMemoryReuseCount() const -> std::uint64_t { return kept_reuse_count_; }
  /// New memory of a resource with the keep on of at least this size gets headroom of
  /// 1 / @ref kKeptMemoryHeadroomDivisor of its size, in whole MiB, for a resource of about its
  /// size later (the image of a photo of the other orientation has other padding).
  static constexpr VkDeviceSize kKeptMemoryHeadroomMinBytes = VkDeviceSize{16} << 20;
  static constexpr VkDeviceSize kKeptMemoryHeadroomDivisor  = 64;
  /// A creation takes kept memory that is at most 1 / this value larger than its requirements
  /// (#1615). The memory of an RGBA32F image (16 bytes per pixel) is 1/3 larger than a plane of
  /// 3 floats per pixel of the same photo: such a plane takes memory of its own size, and the
  /// export of a 100 megapixel photo does not hold 0.4 GiB without use in each plane.
  static constexpr VkDeviceSize kKeptMemoryFitDivisor       = 4;

  // ---- Counters and test hooks -------------------------------------------------------------

  void               NoteHostToDeviceBegin() { last_h2d_ranges_.clear(); }
  void               ResetCounters();
  /// Test hook: let @p uploads_to_pass more uploads run, then fail the next one.
  void FailUploadAfter(std::uint32_t uploads_to_pass) { uploads_before_failure_ = uploads_to_pass; }
  void FailNextUpload() { FailUploadAfter(0); }
  /// Test hook: let @p allocations_to_pass more texture creations run, then fail the next one.
  void FailTextureAllocationAfter(std::uint32_t allocations_to_pass) {
    allocations_before_failure_ = allocations_to_pass;
  }

  [[nodiscard]] auto MallocCount() const -> std::uint64_t { return malloc_count_; }
  [[nodiscard]] auto FreeCount() const -> std::uint64_t { return free_count_; }
  [[nodiscard]] auto BufferCreateCount() const -> std::uint64_t { return buffer_create_count_; }
  [[nodiscard]] auto TextureCreateCount() const -> std::uint64_t { return texture_create_count_; }
  [[nodiscard]] auto SubmitCount() const -> std::uint64_t { return submit_count_; }
  [[nodiscard]] auto WaitCount() const -> std::uint64_t { return wait_count_; }
  [[nodiscard]] auto HostToDeviceCopyCount() const -> std::uint64_t { return h2d_copy_count_; }
  [[nodiscard]] auto HostToDeviceBytes() const -> std::uint64_t { return h2d_bytes_; }
  [[nodiscard]] auto DeviceToHostCopyCount() const -> std::uint64_t { return d2h_copy_count_; }
  [[nodiscard]] auto LastHostToDeviceRanges() const -> const std::vector<ByteRange>& {
    return last_h2d_ranges_;
  }
  [[nodiscard]] auto LastTextureRectangles() const -> const std::vector<RectI>& {
    return last_texture_rectangles_;
  }

 private:
  friend class VulkanCommandContext;

  /// A buffer or an image that is given back, with the last batch serial that can use it.
  struct RetiredResource {
    VkBuffer      buffer     = VK_NULL_HANDLE;
    VkImage       image      = VK_NULL_HANDLE;
    VkImageView   view       = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    std::uint64_t last_batch = 0;
  };

  /// Called by `VulkanCommandContext` when a recording for this backend opens and closes.
  void               NoteRecordingOpened(CommandContext& command_context);
  void               NoteRecordingClosed(CommandContext& command_context) noexcept;

  void               Retire(RetiredResource resource, std::uint64_t image_resource_id) noexcept;
  /// Destroys @p resource, and its memory unless @ref SetKeepFreedMemory keeps it.
  void               DestroyResource(RetiredResource& resource) noexcept;
  /// Memory for a resource of @p requirements with the keep on: kept memory, or new memory.
  [[nodiscard]] auto AcquireKeepableMemory(const VkMemoryRequirements& requirements, float priority,
                                           const char* operation) -> VmaAllocation;
  /// Frees @p allocation of @ref AcquireKeepableMemory whose resource was not created; null is
  /// ignored.
  void               FreeKeepableMemory(VmaAllocation allocation) noexcept;
  /// Frees @p allocation and removes it from the live bytes.
  void               FreeAllocation(VmaAllocation allocation) noexcept;
  /// Makes room when a new allocation of @p bytes would go above a limit: it frees kept memory
  /// of the device for the bytes above the limit, and releases all kept memory (that outside the
  /// device too) when the kept memory of the device does not hold those bytes.
  void               MakeRoomForAllocation(std::size_t bytes) noexcept;
  /// Destroys each retired resource whose last batch is complete.
  void               DestroyCompletedRetired() noexcept;
  /// Submits the open recording of @p command_context as a batch.
  void               SubmitRecording(CommandContext& command_context);
  /// Waits for every batch of @p command_context and destroys the resources free now.
  void               WaitBatches(CommandContext& command_context);
  /// @ref DownloadTexture2D with the export split: bands of rows, one submission each.
  void               DownloadTexture2DInBands(const Texture2D& texture, std::span<std::byte> out,
                                              CommandContext& command_context);

  /**
   * @brief Checks @p bytes against the memory limit of plan section 4.2 and the application
   * limit. A size above either limit on its own writes `gpu.alloc.failed` and throws
   * std::runtime_error with the size and the limit; a heap usage that goes above the memory
   * limit writes `gpu.alloc.above_budget`.
   */
  void               CheckMemoryLimit(const char* operation, std::size_t bytes) const;
  /// Records the live bytes in @ref PeakLiveBytes and @ref PeakUsedBytes.
  void               NotePeakBytes() noexcept;
  /// Counts a successful allocation of @p bytes; the first one writes gpu.alloc.first.
  void               NoteAllocation(std::size_t bytes);
  [[noreturn]] void  ThrowAllocationFailure(const char* operation, std::size_t bytes,
                                            const std::string& message) const;
  [[nodiscard]] auto ReadHeapBudget() const -> VmaBudget;
  [[nodiscard]] auto ConsumeInjectedFailure(std::optional<std::uint32_t>& calls_to_pass) -> bool;
  /// @ref CreateTexture2D with the memory priority @p priority.
  [[nodiscard]] auto CreateTexture2DWithPriority(std::uint32_t width, std::uint32_t height,
                                                 TextureFormat format, float priority) -> Texture2D;
  /// @ref CreateBuffer with the memory priority @p priority.
  [[nodiscard]] auto CreateBufferWithPriority(std::size_t bytes, float priority) -> Buffer;
  /// Removes least recently used LUT cache entries until @p incoming more bytes fit in the budget.
  void               EvictLutsFor(std::size_t incoming);
  /// The LUT cache entry of @p key and @p edge, or a new entry with the upload of @p bytes.
  [[nodiscard]] auto AcquireCachedBuffer(ContentKey key, std::span<const std::byte> bytes,
                                         std::uint32_t edge, CommandContext& command_context)
      -> VulkanLutBinding;
  [[nodiscard]] auto     IsImageInitialized(const Texture2D&      texture,
                                            const CommandContext& command_context) const -> bool;
  void                   RequirePackedTextureBytes(const Texture2D& texture, std::size_t bytes,
                                                   const char* operation) const;

  vulkan::VulkanContext* context_;
  const VolkDeviceTable* functions_;
  VkDevice               device_;
  VmaAllocator           allocator_;
  std::uint32_t          heap_index_          = 0;
  /// The heap usage was above the memory limit at the last allocation.
  mutable bool           above_budget_        = false;
  std::size_t            heap_bytes_          = 0;
  std::size_t            max_buffer_bytes_    = 0;
  std::uint32_t          max_image_dimension_ = 0;

  /// The pass module state of @ref AttachmentSlot, destroyed first in the destructor.
  using Attachments                           = std::array<std::unique_ptr<Attachment>, 2>;
  Attachments                       attachments_;

  std::unordered_set<std::uint64_t> initialized_images_;
  std::vector<RetiredResource>      retired_;

  /// Memory of a resource that is given back, kept for the next resources (#1283).
  struct KeptMemory {
    VmaAllocation allocation  = VK_NULL_HANDLE;
    std::size_t   size        = 0;
    VkDeviceSize  offset      = 0;
    std::uint32_t memory_type = 0;
    float         priority    = 0.0F;
    /// The use of @ref SetKeepFreedMemory in which it was kept.
    std::uint64_t generation  = 0;
  };
  std::vector<KeptMemory>                  kept_;
  /// The memory of the live resources created with the keep on, with its memory priority.
  std::unordered_map<VmaAllocation, float> keepable_;
  std::size_t                              kept_bytes_              = 0;
  /// The release of the memory that @ref KeepMemoryOutsideTheDevice keeps; empty for none.
  std::function<void()>                    kept_outside_release_;
  bool                                     keep_freed_memory_       = false;
  /// Counts the calls of @ref SetKeepFreedMemory with true.
  std::uint64_t                            kept_generation_         = 0;
  std::uint64_t                            kept_reuse_count_        = 0;
  CommandContext*                   recording_context_       = nullptr;
  std::uint64_t                     issued_batch_            = 0;
  std::uint64_t                     completed_batch_         = 0;

  std::uint64_t                     next_resource_id_        = 1;
  std::uint64_t                     next_submission_         = 0;
  std::uint64_t                     in_flight_submission_    = 0;
  std::uint64_t                     completed_submission_    = 0;

  std::size_t                       memory_limit_bytes_      = 0;
  std::size_t                       max_slab_bytes_override_ = 0;
  // Not cleared by ResetCounters: they describe the device memory, not a measurement window.
  std::size_t                       live_bytes_              = 0;
  std::uint64_t                     live_allocations_        = 0;
  std::size_t                       peak_live_bytes_         = 0;
  std::size_t                       peak_used_bytes_         = 0;
  bool                              first_allocation_logged_ = false;

  std::uint64_t                     malloc_count_            = 0;
  std::uint64_t                     free_count_              = 0;
  std::uint64_t                     buffer_create_count_     = 0;
  std::uint64_t                     texture_create_count_    = 0;
  std::uint64_t                     submit_count_            = 0;
  std::uint64_t                     wait_count_              = 0;
  std::uint64_t                     h2d_copy_count_          = 0;
  std::uint64_t                     h2d_bytes_               = 0;
  std::uint64_t                     d2h_copy_count_          = 0;
  std::vector<ByteRange>            last_h2d_ranges_;
  std::vector<RectI>                last_texture_rectangles_;
  std::optional<std::uint32_t>      uploads_before_failure_;
  std::optional<std::uint32_t>      allocations_before_failure_;

  struct LutCacheEntry {
    ContentKey    key;
    Buffer        buffer;
    std::uint32_t edge_size = 0;
    std::uint64_t lru_tick  = 0;
  };
  std::vector<LutCacheEntry> lut_cache_;
  std::size_t                lut_byte_budget_             = kDefaultLutByteBudget;
  std::size_t                lut_cache_bytes_             = 0;
  std::uint64_t              lut_lru_clock_               = 0;
  std::uint64_t              lut_upload_bytes_            = 0;
  std::uint64_t              last_lut_resource_id_        = 0;
  std::uint64_t              grade_command_topology_hash_ = 0;
  Buffer                     dummy_lut_;
  Texture2D                  dummy_rgba32f_image_;
  Texture2D                  dummy_r8_image_;
};

}  // namespace altraw

#endif  // HAVE_VULKAN
