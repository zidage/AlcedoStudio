//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <vector>

#include "edit/geometry/resolved_render_geometry.hpp"
#include "ui/edit_viewer/frame_sink.hpp"
#include "ui/editor_rhi/editor_backend.hpp"
#include "ui/editor_rhi/frame_presentation_lease.hpp"

namespace alcedo::editor_rhi {

// Fixed four-slot direct-present queue restored from the pre-unified-QML
// The direct-presentation path owns each slot exclusively; there is no
// application-wide lease protocol or dual-sided completion map.
//
// Slots get a native target lazily, on the first write that needs one. On Vulkan a released
// image stays in use until the display frames that sampled it complete, about two display
// frames after its release. A producer that outruns the display then finds the displayed image
// and two released images that are both still in use; the fourth slot gives it an image that
// is not, so it does not wait for the display (#1267).
//
// Slot states:
//   Available        -> free for prepare/write
//   ProducerWriting  -> mapped by the pipeline worker
//   Ready            -> written, waiting for the render thread
//   RendererReading  -> imported/sampled by QQuickRhiItemRenderer
//
// Producer path: EnsureSize/Prepare -> Map -> write -> Unmap -> NotifyReady
// Render path:   create requested natives -> ConsumeNewestReady -> draw -> Recycle
class DirectPresentQueue final {
 public:
  static constexpr int kSlotCount = 4;

  enum class SlotState : std::uint8_t {
    Available = 0,
    ProducerWriting,
    Ready,
    RendererReading,
  };

  struct SizeRequest {
    int                width            = 0;
    int                height           = 0;
    int                preferred_slot   = -1;
    std::uint64_t      session_epoch    = 0;
    std::uint64_t      image_identity   = 0;
    std::uint64_t      layer_generation = 0;
    FrameRole          frame_role       = FrameRole::InteractivePrimary;

    [[nodiscard]] auto valid() const -> bool {
      return width > 0 && height > 0 && session_epoch != 0;
    }
  };

  struct SlotNative {
    EditorBackend             backend           = EditorBackend::Cuda;
    LeaseNativeHandleKind     handle_kind       = LeaseNativeHandleKind::None;
    LeaseWritableResourceKind writable_kind     = LeaseWritableResourceKind::None;
    std::uintptr_t            native_handle     = 0;
    std::uintptr_t            writable_resource = 0;
    std::uintptr_t            sync_object       = 0;
    std::uint64_t             sync_value        = 0;
    // Opaque adapter cookie so the render thread can destroy the resource.
    std::uintptr_t            adapter_cookie    = 0;

    [[nodiscard]] auto        valid() const -> bool {
      return native_handle != 0 && writable_resource != 0 &&
             handle_kind != LeaseNativeHandleKind::None &&
             writable_kind != LeaseWritableResourceKind::None;
    }
  };

  struct SlotSnapshot {
    int                   index  = -1;
    SlotState             state  = SlotState::Available;
    int                   width  = 0;
    int                   height = 0;
    SlotNative            native{};
    FramePresentationMode presentation_mode = FramePresentationMode::FullFrame;
    FramePreviewMetadata  preview_metadata{};
    /// ResolveRenderGeometry result of the frame (FrameCompletionSubmission::geometry). Set by
    /// NotifyReady; empty for a frame without geometry. Valid while the slot is Ready or
    /// RendererReading.
    ResolvedRenderGeometry geometry{};
    std::uint64_t         session_epoch  = 0;
    std::uint64_t         image_identity = 0;
    std::uint64_t         sequence       = 0;
  };

  struct ReadyFrame {
    SlotSnapshot slot{};
  };

  struct Diagnostics {
    EditorBackend backend                     = EditorBackend::Cuda;
    std::uint64_t target_generation           = 0;
    std::uint64_t session_epoch               = 0;
    std::uint64_t image_identity              = 0;
    std::uint64_t last_composed_session_epoch = 0;
    std::uint64_t last_composed_request_id    = 0;
    std::uint64_t composed_frame_count        = 0;
    std::uint64_t dropped_stale_frame_count   = 0;
    std::size_t   live_target_count           = 0;
    std::size_t   available_count             = 0;
    std::size_t   producer_writing_count      = 0;
    std::size_t   ready_count                 = 0;
    bool          consumer_available          = true;
    bool          presentation_suspended      = false;
  };

  struct PrepareResult {
    int  slot_index  = -1;
    bool need_create = false;
    bool ok          = false;
    /// Set with need_create: a compatible slot that the producer writes at once. Its image is
    /// still read by a display frame, so the write waits for that frame; the new image in
    /// slot_index lets later frames skip the wait (#1267). -1: none.
    int  reuse_slot  = -1;
    /// The write replaced the Ready frame of slot_index, which the new frame supersedes.
    bool superseded  = false;
  };

  explicit DirectPresentQueue(EditorBackend backend);

  [[nodiscard]] auto backend() const -> EditorBackend { return backend_; }

  // Producer: select a write slot (legacy SelectDirectPresentWriteSlot rules).
  // Does not block. When need_create is true, the producer must NoteSizeRequest
  // and WaitForWritableSlot after requesting a render-thread update.
  // @p frame_role: the role of the frame to write. When every image of this size is read by a
  // display frame, an idle image of another size that last held a frame of this role gets a new
  // image of this size: frames of that role no longer use the old size (#1269).
  // @p may_supersede: also, when no Available image is free of display frames, a Ready frame of
  // @p frame_role gives up its image: the new frame supersedes it at NotifyReady anyway (#1267).
  // The render thread passes false.
  [[nodiscard]] auto PrepareWrite(int width, int height, std::uint64_t session_epoch,
                                  std::uint64_t            image_identity,
                                  std::optional<FrameRole> frame_role    = std::nullopt,
                                  bool                     may_supersede = true) -> PrepareResult;

  void               NoteSizeRequest(const SizeRequest& request);
  void               FailSizeRequest(const SizeRequest& request);
  [[nodiscard]] auto DrainSizeRequests() -> std::vector<SizeRequest>;

  // Producer wait for an explicit create/fail/invalidate/suspend/shutdown result.
  // Never uses a timer as a correctness mechanism.
  [[nodiscard]] auto WaitForWritableSlot(const SizeRequest& request) -> std::optional<int>;

  // Worker-thread producers: wait briefly for synchronize() to enable the
  // consumer. The timeout prevents a hidden/unloaded viewport from retaining a
  // pipeline worker indefinitely. GUI-thread callers must not use this.
  // Returns false at once while presentation is suspended.
  [[nodiscard]] auto WaitUntilConsumerAvailable(std::chrono::milliseconds timeout) -> bool;

  // Render thread publishes a fully created native into a selected slot.
  auto               PublishCreatedSlot(int slot_index, int width, int height, SlotNative native,
                                        std::uint64_t session_epoch, std::uint64_t image_identity) -> bool;

  // Producer write lifecycle (mutex held across Map until Unmap, matching the
  // old surface lock that spans map→write→unmap).
  [[nodiscard]] auto BeginWrite(int slot_index) -> std::optional<SlotSnapshot>;
  void               EndWrite(int slot_index);
  /// Hand a written slot to the render thread. @p geometry is the ResolveRenderGeometry result of
  /// the frame; the viewport maps coverage to the photo with it (SM8.6).
  void NotifyReady(int slot_index, FramePresentationMode mode, const FramePreviewMetadata& metadata,
                   const ResolvedRenderGeometry& geometry = {});
  void               AbandonWrite(int slot_index);

  // Render-thread consumption. Newest compatible ready frame wins per layer;
  // older undisplayed ready frames for that layer are superseded and recycled.
  [[nodiscard]] auto ConsumeNewestReady(FrameRole layer, std::uint64_t session_epoch,
                                        std::uint64_t image_identity) -> std::optional<ReadyFrame>;
  // Marks a RendererReading slot Available. The render thread must finish GPU
  // sampling first: OpenCL acquires the same GL texture on the next write, and
  // destroying the QRhi wrapper is not a GPU wait. CUDA/D3D11 serialize in the
  // graphics/compute runtime; OpenCL needs an explicit glFinish (see
  // FinishOpenGlBeforeOpenClSharedTextureReuse).
  void               CompleteRendererRead(int slot_index);

  // Diagnostic: every composed primary frame increments composed_frame_count
  // and records the active session_epoch / request_id.
  void               NoteFrameComposed(std::uint64_t request_id, std::uint64_t session_epoch,
                                       std::uint64_t image_identity);

  void               SetConsumerAvailable(bool available);
  // The viewport is minimized or hidden. Unlike a consumer that is not
  // synchronized yet, a suspended consumer does not come back on its own, so
  // producers fail at once instead of waiting with the render lock held.
  void               SetPresentationSuspended(bool suspended);
  [[nodiscard]] auto PresentationSuspended() const -> bool;
  void InvalidateSessionEpoch(std::uint64_t session_epoch, std::uint64_t image_identity = 0);
  void InvalidateTargetGeneration();
  void Shutdown();

  // Render thread drains released natives that must be destroyed after QRhi
  // wrappers are gone.
  [[nodiscard]] auto DrainReleasedNatives() -> std::vector<SlotNative>;

  [[nodiscard]] auto CurrentTargetGeneration() const -> std::uint64_t;
  [[nodiscard]] auto CurrentSessionEpoch() const -> std::uint64_t;
  [[nodiscard]] auto CurrentImageIdentity() const -> std::uint64_t;
  [[nodiscard]] auto DiagnosticsSnapshot() const -> Diagnostics;
  [[nodiscard]] auto SlotAt(int index) const -> std::optional<SlotSnapshot>;
  [[nodiscard]] auto HasWritableSlot(int width, int height, std::uint64_t session_epoch,
                                     std::uint64_t image_identity) const -> bool;
  /// True when a Ready slot is waiting, or a size request still needs a
  /// render-thread turn to create the native resource.
  [[nodiscard]] auto HasReadyFrame() const -> bool;

 private:
  struct Slot {
    SlotState             state  = SlotState::Available;
    int                   width  = 0;
    int                   height = 0;
    SlotNative            native{};
    FramePresentationMode presentation_mode = FramePresentationMode::FullFrame;
    FramePreviewMetadata  preview_metadata{};
    ResolvedRenderGeometry geometry{};
    std::uint64_t         session_epoch  = 0;
    std::uint64_t         image_identity = 0;
    std::uint64_t         sequence       = 0;
    /// Order of the last CompleteRendererRead of the slot; 0: the renderer never read it.
    std::uint64_t         release_order  = 0;
    /// The role of the last frame written into the image; none for a new image.
    std::optional<FrameRole> image_role;
  };

  [[nodiscard]] auto IsValidSlot(int index) const -> bool;
  [[nodiscard]] auto SnapshotLocked(int index) const -> SlotSnapshot;
  void               RecycleSlotLocked(int index, bool queue_native_release);
  void               InvalidateTargetsLocked(bool bump_target_generation);
  [[nodiscard]] auto SlotUnavailableLocked(int index) const -> bool;
  [[nodiscard]] auto SelectWriteSlotLocked(int width, int height,
                                           std::optional<FrameRole> frame_role, bool may_supersede)
      -> PrepareResult;
  [[nodiscard]] auto MatchesSizeRequestLocked(const SizeRequest& request, int slot_index) const
      -> bool;

  mutable std::mutex           mutex_;
  std::condition_variable      wake_;
  EditorBackend                backend_;
  // Starts unavailable: producers must not block on WaitForWritableSlot until
  // a visible exposed window publishes consumer availability.
  bool                         consumer_available_          = false;
  bool                         shutdown_                    = false;
  bool                         presentation_suspended_      = false;
  std::uint64_t                target_generation_           = 0;
  std::uint64_t                session_epoch_               = 0;
  std::uint64_t                image_identity_              = 0;
  std::uint64_t                sequence_                    = 0;
  std::uint64_t                last_composed_session_epoch_ = 0;
  std::uint64_t                last_composed_request_id_    = 0;
  std::uint64_t                composed_frame_count_        = 0;
  std::uint64_t                dropped_stale_frame_count_   = 0;
  std::uint64_t                release_count_               = 0;
  int                          write_idx_                   = 1;
  int                          active_idx_                  = 0;
  int                          mapped_slot_idx_             = -1;
  std::array<Slot, kSlotCount> slots_{};
  std::deque<SizeRequest>      pending_requests_;
  std::deque<SizeRequest>      failed_requests_;
  std::deque<SlotNative>       release_queue_;
};

// Platform-agnostic slot selection (also used by OpenCL). Mirrors the helpers
// historically gated behind CUDA-only headers.
struct DirectPresentSlotInfo {
  int           width         = 0;
  int           height        = 0;
  bool          has_resource  = false;
  bool          unavailable   = false;
  /// A display frame still reads the image: a write waits for it (Vulkan, #1267).
  bool          write_pending = false;
  /// Order of the last renderer release; a lower value was released earlier.
  std::uint64_t release_order = 0;
  /// Ready with a frame of the role of the new frame, which supersedes it at NotifyReady anyway.
  /// The renderer never imported that frame, so the write may replace it (#1267).
  bool          supersedable  = false;
  /// Available with an image of another size that last held a frame of the role of the new
  /// frame. Frames of that role now have the new size, so none uses the image again (#1269).
  bool          stale_image   = false;
};

struct DirectPresentWriteSelection {
  int  slot_index  = 0;
  bool need_create = false;
  /// Set with need_create when every compatible slot is write_pending: the slot that is
  /// written meanwhile, while slot_index receives a new image. -1: none.
  int  reuse_slot  = -1;
  /// The write replaces a supersedable Ready frame: the one of slot_index, or with need_create
  /// the one of reuse_slot while slot_index receives a new image for the next frames.
  bool supersede   = false;
};

[[nodiscard]] auto SelectDirectPresentWriteSlotGeneric(const DirectPresentSlotInfo* slot_infos,
                                                       std::size_t slot_count, int preferred_slot,
                                                       int width, int height)
    -> DirectPresentWriteSelection;

}  // namespace alcedo::editor_rhi
