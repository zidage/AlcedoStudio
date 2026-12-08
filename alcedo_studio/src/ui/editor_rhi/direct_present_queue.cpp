//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/direct_present_queue.hpp"

#include <algorithm>
#include <utility>

#include "ui/editor_rhi/lease_target_adapters.hpp"
#include "utils/diagnostics/app_logging.hpp"
#include "utils/diagnostics/render_e2e_timing.hpp"

namespace alcedo::editor_rhi {
using alcedo::diag::editorPresentLog;

namespace {

auto SameSizeRequest(const DirectPresentQueue::SizeRequest& lhs,
                     const DirectPresentQueue::SizeRequest& rhs) -> bool {
  return lhs.width == rhs.width && lhs.height == rhs.height &&
         lhs.session_epoch == rhs.session_epoch && lhs.image_identity == rhs.image_identity &&
         lhs.frame_role == rhs.frame_role;
}

}  // namespace

auto SelectDirectPresentWriteSlotGeneric(const DirectPresentSlotInfo* slot_infos,
                                         std::size_t slot_count, int preferred_slot, int width,
                                         int height) -> DirectPresentWriteSelection {
  if (!slot_infos || slot_count == 0) {
    return {};
  }

  auto is_valid_index = [slot_count](int slot_index) {
    return slot_index >= 0 && static_cast<std::size_t>(slot_index) < slot_count;
  };
  auto reusable = [width, height](const DirectPresentSlotInfo& slot) {
    return !slot.unavailable && slot.has_resource && slot.width == width && slot.height == height;
  };
  auto idle = [&](const DirectPresentSlotInfo& slot) {
    return reusable(slot) && !slot.write_pending;
  };

  int selected_slot = is_valid_index(preferred_slot) ? preferred_slot : 0;
  if (idle(slot_infos[selected_slot])) {
    return {selected_slot, false};
  }

  for (std::size_t i = 0; i < slot_count; ++i) {
    if (idle(slot_infos[i])) {
      return {static_cast<int>(i), false};
    }
  }

  // A producer that outruns the display finds the displayed image, its own last frame (Ready),
  // and the image released by the newest display frame. The Ready frame was never displayed and
  // the new frame supersedes it, so its image is written instead of waiting for that display
  // frame (#1267). The slot is busy only for the display copy.
  //
  // The write is chosen when the render of the new frame starts, so the Ready frame is lost a
  // whole render before its successor exists. A producer in step with the display (one render in
  // each display period) would lose every frame that way (#1263). A slot without an image
  // therefore gets one, as does a stale image: from the next frame on an idle image exists and
  // the Ready frame stays until the display takes it.
  for (std::size_t i = 0; i < slot_count; ++i) {
    const auto& slot = slot_infos[i];
    if (slot.supersedable && slot.has_resource && !slot.write_pending && slot.width == width &&
        slot.height == height) {
      for (std::size_t j = 0; j < slot_count; ++j) {
        if (!slot_infos[j].unavailable && !slot_infos[j].has_resource) {
          return {static_cast<int>(j), true, static_cast<int>(i), true};
        }
      }
      for (std::size_t j = 0; j < slot_count; ++j) {
        if (!slot_infos[j].unavailable && slot_infos[j].stale_image) {
          return {static_cast<int>(j), true, static_cast<int>(i), true};
        }
      }
      return {static_cast<int>(i), false, -1, true};
    }
  }

  // Every compatible image is still read by a display frame (#1267). The image released first
  // has the shortest wait. A slot without an image gets one, so later frames do not wait, and so
  // does a stale image (#1269). Another image of another size stays, since frames of that size
  // (a detail patch, a settled frame) still use it.
  int pending = -1;
  for (std::size_t i = 0; i < slot_count; ++i) {
    if (reusable(slot_infos[i]) &&
        (pending < 0 ||
         slot_infos[i].release_order < slot_infos[static_cast<std::size_t>(pending)].release_order)) {
      pending = static_cast<int>(i);
    }
  }
  if (pending >= 0) {
    for (std::size_t i = 0; i < slot_count; ++i) {
      if (!slot_infos[i].unavailable && !slot_infos[i].has_resource) {
        return {static_cast<int>(i), true, pending};
      }
    }
    for (std::size_t i = 0; i < slot_count; ++i) {
      if (!slot_infos[i].unavailable && slot_infos[i].stale_image) {
        return {static_cast<int>(i), true, pending};
      }
    }
    return {pending, false};
  }

  if (!slot_infos[selected_slot].unavailable) {
    return {selected_slot, true};
  }

  for (std::size_t i = 0; i < slot_count; ++i) {
    if (!slot_infos[i].unavailable) {
      return {static_cast<int>(i), true};
    }
  }

  return {selected_slot, !reusable(slot_infos[selected_slot])};
}

DirectPresentQueue::DirectPresentQueue(WritableIdleQuery writable_idle)
    : writable_idle_(std::move(writable_idle)) {
  if (!writable_idle_) {
    writable_idle_ = [](const SlotNative& native) {
      return ProducerWritableIdle(native.writable_kind, native.writable_resource);
    };
  }
}

auto DirectPresentQueue::IsValidSlot(int index) const -> bool {
  return index >= 0 && index < kSlotCount;
}

auto DirectPresentQueue::SnapshotLocked(int index) const -> SlotSnapshot {
  SlotSnapshot snap;
  if (!IsValidSlot(index)) {
    return snap;
  }
  const auto& slot       = slots_[static_cast<std::size_t>(index)];
  snap.index             = index;
  snap.state             = slot.state;
  snap.width             = slot.width;
  snap.height            = slot.height;
  snap.native            = slot.native;
  snap.presentation_mode = slot.presentation_mode;
  snap.preview_metadata  = slot.preview_metadata;
  snap.geometry          = slot.geometry;
  snap.session_epoch  = slot.session_epoch;
  snap.image_identity    = slot.image_identity;
  snap.sequence          = slot.sequence;
  return snap;
}

auto DirectPresentQueue::SlotUnavailableLocked(int index) const -> bool {
  if (!IsValidSlot(index)) {
    return true;
  }
  const auto& slot = slots_[static_cast<std::size_t>(index)];
  // Match the legacy surface: active display, ready queue, and mapped write
  // slots are not recyclable for a new write.
  if (index == active_idx_ && slot.state == SlotState::RendererReading) {
    return true;
  }
  return slot.state != SlotState::Available;
}

void DirectPresentQueue::RecycleSlotLocked(int index, bool queue_native_release) {
  if (!IsValidSlot(index)) {
    return;
  }
  auto& slot = slots_[static_cast<std::size_t>(index)];
  if (queue_native_release && slot.native.valid()) {
    release_queue_.push_back(slot.native);
  }
  slot.state             = SlotState::Available;
  slot.presentation_mode = FramePresentationMode::FullFrame;
  slot.preview_metadata  = {};
  slot.sequence          = 0;
  if (queue_native_release) {
    slot.native           = {};
    slot.width            = 0;
    slot.height           = 0;
    slot.session_epoch = 0;
    slot.image_identity   = 0;
    slot.image_role.reset();
  }
  if (mapped_slot_idx_ == index) {
    mapped_slot_idx_ = -1;
  }
}

auto DirectPresentQueue::SelectWriteSlotLocked(int width, int height,
                                               std::optional<FrameRole> frame_role,
                                               bool may_supersede) -> PrepareResult {
  std::array<DirectPresentSlotInfo, kSlotCount> infos{};
  for (int i = 0; i < kSlotCount; ++i) {
    const auto& slot = slots_[static_cast<std::size_t>(i)];
    auto&       info = infos[static_cast<std::size_t>(i)];
    info = DirectPresentSlotInfo{slot.width, slot.height, slot.native.valid(),
                                 SlotUnavailableLocked(i)};
    info.release_order = slot.release_order;
    info.supersedable = may_supersede && frame_role.has_value() && slot.state == SlotState::Ready &&
                        slot.preview_metadata.frame_role == *frame_role;
    info.stale_image = frame_role.has_value() && !info.unavailable && info.has_resource &&
                       (slot.width != width || slot.height != height) &&
                       slot.image_role == frame_role;
    // Ask only for an image that this write could use.
    if ((!info.unavailable || info.supersedable) && info.has_resource && slot.width == width &&
        slot.height == height) {
      info.write_pending = !writable_idle_(slot.native);
    }
  }
  const auto selection =
      SelectDirectPresentWriteSlotGeneric(infos.data(), infos.size(), write_idx_, width, height);
  PrepareResult result;
  result.slot_index  = selection.slot_index;
  result.need_create = selection.need_create;
  result.reuse_slot  = selection.reuse_slot;
  result.superseded  = selection.supersede;
  if (selection.supersede) {
    result.ok = true;
    return result;
  }
  result.ok          = IsValidSlot(selection.slot_index) &&
              (!infos[static_cast<std::size_t>(selection.slot_index)].unavailable ||
               !selection.need_create);
  if (!result.ok && IsValidSlot(selection.slot_index) &&
      infos[static_cast<std::size_t>(selection.slot_index)].unavailable && selection.need_create) {
    // All slots busy and none reusable — producer must wait for recycle.
    result.ok          = false;
    result.need_create = true;
  } else if (IsValidSlot(selection.slot_index)) {
    result.ok = true;
  }
  return result;
}

auto DirectPresentQueue::MatchesSizeRequestLocked(const SizeRequest& request, int slot_index) const
    -> bool {
  if (!IsValidSlot(slot_index) || !request.valid()) {
    return false;
  }
  const auto& slot = slots_[static_cast<std::size_t>(slot_index)];
  return slot.state == SlotState::Available && slot.native.valid() && slot.width == request.width &&
         slot.height == request.height &&
         (request.session_epoch == 0 || slot.session_epoch == request.session_epoch) &&
         (request.image_identity == 0 || slot.image_identity == request.image_identity);
}

auto DirectPresentQueue::PrepareWrite(int width, int height, std::uint64_t session_epoch,
                                      std::uint64_t            image_identity,
                                      std::optional<FrameRole> frame_role, bool may_supersede)
    -> PrepareResult {
  std::lock_guard lock(mutex_);
  if (shutdown_ || width <= 0 || height <= 0) {
    return {};
  }
  auto result = SelectWriteSlotLocked(width, height, frame_role, may_supersede);
  if (!result.ok) {
    return result;
  }
  if (result.superseded) {
    // The new frame replaces the Ready frame, as NotifyReady would supersede it. With
    // need_create the Ready frame is in reuse_slot, and slot_index receives a new image.
    const int ready_index = IsValidSlot(result.reuse_slot) ? result.reuse_slot : result.slot_index;
    auto&     ready       = slots_[static_cast<std::size_t>(ready_index)];
    diag::NoteRenderE2eTerminal(ready.preview_metadata.presentation_request_id,
                                "superseded-present-queue");
    ++dropped_stale_frame_count_;
    RecycleSlotLocked(ready_index, false);
  }
  if (result.need_create && IsValidSlot(result.reuse_slot)) {
    // The producer writes reuse_slot now; the render thread creates slot_index for later frames.
    write_idx_  = result.reuse_slot;
    auto& reuse = slots_[static_cast<std::size_t>(result.reuse_slot)];
    reuse.session_epoch  = session_epoch;
    reuse.image_identity = image_identity;
    if (frame_role.has_value()) {
      reuse.image_role = frame_role;
    }
    return result;
  }
  result.reuse_slot = -1;
  write_idx_ = result.slot_index;
  auto& slot = slots_[static_cast<std::size_t>(result.slot_index)];
  if (!result.need_create && slot.native.valid() && slot.width == width && slot.height == height) {
    // Reusable exact-size target: stamp session identity for stale rejection.
    slot.session_epoch = session_epoch;
    slot.image_identity   = image_identity;
    if (frame_role.has_value()) {
      slot.image_role = frame_role;
    }
  } else {
    result.need_create = true;
  }
  return result;
}

void DirectPresentQueue::NoteSizeRequest(const SizeRequest& request) {
  std::lock_guard lock(mutex_);
  if (shutdown_ || !request.valid()) {
    return;
  }
  // Replace an equivalent pending request so resize storms stay bounded.
  pending_requests_.erase(std::remove_if(pending_requests_.begin(), pending_requests_.end(),
                                         [&](const SizeRequest& existing) {
                                           return SameSizeRequest(existing, request);
                                         }),
                          pending_requests_.end());
  pending_requests_.push_back(request);
  wake_.notify_all();
}

void DirectPresentQueue::FailSizeRequest(const SizeRequest& request) {
  std::lock_guard lock(mutex_);
  failed_requests_.push_back(request);
  pending_requests_.erase(std::remove_if(pending_requests_.begin(), pending_requests_.end(),
                                         [&](const SizeRequest& existing) {
                                           return SameSizeRequest(existing, request);
                                         }),
                          pending_requests_.end());
  wake_.notify_all();
}

auto DirectPresentQueue::DrainSizeRequests() -> std::vector<SizeRequest> {
  std::lock_guard          lock(mutex_);
  std::vector<SizeRequest> out(pending_requests_.begin(), pending_requests_.end());
  pending_requests_.clear();
  return out;
}

auto DirectPresentQueue::WaitUntilConsumerAvailable(std::chrono::milliseconds timeout) -> bool {
  std::unique_lock lock(mutex_);
  if (!wake_.wait_for(lock, timeout, [&] {
        return shutdown_ || presentation_suspended_ || consumer_available_;
      })) {
    return false;
  }
  return consumer_available_ && !shutdown_ && !presentation_suspended_;
}

auto DirectPresentQueue::WaitForWritableSlot(const SizeRequest& request) -> std::optional<int> {
  std::unique_lock lock(mutex_);
  // Keep waiting while the consumer is offline: the first editor frame often
  // lands before synchronize() has flipped consumer_available. Suspend and
  // shutdown are terminal: a minimized window never services the request, and
  // waiting here would hold the render lock until the window is restored.
  wake_.wait(lock, [&] {
    if (shutdown_ || presentation_suspended_) {
      return true;
    }
    if (!consumer_available_) {
      return false;
    }
    if (session_epoch_ != 0 && request.session_epoch != 0 &&
        session_epoch_ != request.session_epoch) {
      return true;
    }
    if (image_identity_ != 0 && request.image_identity != 0 &&
        image_identity_ != request.image_identity) {
      return true;
    }
    for (const auto& failed : failed_requests_) {
      if (SameSizeRequest(failed, request)) {
        return true;
      }
    }
    for (int i = 0; i < kSlotCount; ++i) {
      if (MatchesSizeRequestLocked(request, i)) {
        return true;
      }
    }
    return false;
  });

  if (shutdown_ || presentation_suspended_ || !consumer_available_) {
    return std::nullopt;
  }
  if (session_epoch_ != 0 && request.session_epoch != 0 &&
      session_epoch_ != request.session_epoch) {
    return std::nullopt;
  }
  if (image_identity_ != 0 && request.image_identity != 0 &&
      image_identity_ != request.image_identity) {
    return std::nullopt;
  }
  failed_requests_.erase(
      std::remove_if(failed_requests_.begin(), failed_requests_.end(),
                     [&](const SizeRequest& failed) { return SameSizeRequest(failed, request); }),
      failed_requests_.end());
  for (int i = 0; i < kSlotCount; ++i) {
    if (MatchesSizeRequestLocked(request, i)) {
      write_idx_ = i;
      return i;
    }
  }
  return std::nullopt;
}

auto DirectPresentQueue::PublishCreatedSlot(int slot_index, int width, int height,
                                            SlotNative native, std::uint64_t session_epoch,
                                            std::uint64_t image_identity) -> bool {
  std::lock_guard lock(mutex_);
  if (shutdown_ || !IsValidSlot(slot_index) || !native.valid() || width <= 0 || height <= 0) {
    return false;
  }
  auto& slot = slots_[static_cast<std::size_t>(slot_index)];
  if (slot.state != SlotState::Available && slot.state != SlotState::Ready) {
    // Do not clobber a live write/read.
    return false;
  }
  if (slot.native.valid() && (slot.native.native_handle != native.native_handle ||
                              slot.width != width || slot.height != height)) {
    release_queue_.push_back(slot.native);
  }
  slot.state             = SlotState::Available;
  slot.width             = width;
  slot.height            = height;
  slot.native            = native;
  slot.session_epoch  = session_epoch;
  slot.image_identity    = image_identity;
  slot.presentation_mode = FramePresentationMode::FullFrame;
  slot.preview_metadata  = {};
  slot.sequence          = 0;
  slot.release_order     = 0;
  slot.image_role.reset();
  write_idx_             = slot_index;
  wake_.notify_all();
  return true;
}

auto DirectPresentQueue::BeginWrite(int slot_index) -> std::optional<SlotSnapshot> {
  std::lock_guard lock(mutex_);
  if (shutdown_ || !consumer_available_ || !IsValidSlot(slot_index)) {
    return std::nullopt;
  }
  auto& slot = slots_[static_cast<std::size_t>(slot_index)];
  if (slot.state != SlotState::Available || !slot.native.valid()) {
    return std::nullopt;
  }
  slot.state       = SlotState::ProducerWriting;
  mapped_slot_idx_ = slot_index;
  return SnapshotLocked(slot_index);
}

void DirectPresentQueue::EndWrite(int slot_index) {
  std::lock_guard lock(mutex_);
  if (!IsValidSlot(slot_index)) {
    return;
  }
  auto& slot = slots_[static_cast<std::size_t>(slot_index)];
  if (slot.state != SlotState::ProducerWriting) {
    return;
  }
  // Keep ProducerWriting until NotifyReady or AbandonWrite. EndWrite only marks
  // the GPU ownership handoff complete.
  if (mapped_slot_idx_ == slot_index) {
    mapped_slot_idx_ = -1;
  }
}

void DirectPresentQueue::NotifyReady(int slot_index, FramePresentationMode mode,
                                     const FramePreviewMetadata&   metadata,
                                     const ResolvedRenderGeometry& geometry) {
  std::lock_guard lock(mutex_);
  if (!IsValidSlot(slot_index)) {
    if (metadata.frame_role == FrameRole::DetailPatch) {
      qCDebug(editorPresentLog)
        << "[ROI_TRACE][queue-drop] request=" << metadata.presentation_request_id
          << " reason=invalid-slot slot=" << slot_index;
    }
    return;
  }
  auto& slot = slots_[static_cast<std::size_t>(slot_index)];
  // EndWrite may already have cleared mapped_slot_idx while leaving the slot
  // in ProducerWriting until this handoff.
  if (slot.state != SlotState::ProducerWriting) {
    if (metadata.frame_role == FrameRole::DetailPatch) {
      qCDebug(editorPresentLog)
        << "[ROI_TRACE][queue-drop] request=" << metadata.presentation_request_id
          << " reason=slot-not-producer-writing slot=" << slot_index
          << " state=" << static_cast<int>(slot.state);
    }
    return;
  }
  if (!slot.native.valid()) {
    if (metadata.frame_role == FrameRole::DetailPatch) {
      qCDebug(editorPresentLog)
        << "[ROI_TRACE][queue-drop] request=" << metadata.presentation_request_id
          << " reason=invalid-native slot=" << slot_index;
    }
    RecycleSlotLocked(slot_index, false);
    return;
  }
  // Stale session rejection.
  if (session_epoch_ != 0 && slot.session_epoch != 0 &&
      slot.session_epoch != session_epoch_) {
    if (metadata.frame_role == FrameRole::DetailPatch) {
      qCDebug(editorPresentLog)
        << "[ROI_TRACE][queue-drop] request=" << metadata.presentation_request_id
          << " reason=session-epoch-mismatch slot_epoch=" << slot.session_epoch
          << " queue_epoch=" << session_epoch_;
    }
    ++dropped_stale_frame_count_;
    RecycleSlotLocked(slot_index, false);
    wake_.notify_all();
    return;
  }
  if (image_identity_ != 0 && slot.image_identity != 0 && slot.image_identity != image_identity_) {
    if (metadata.frame_role == FrameRole::DetailPatch) {
      qCDebug(editorPresentLog)
        << "[ROI_TRACE][queue-drop] request=" << metadata.presentation_request_id
          << " reason=image-identity-mismatch slot_image=" << slot.image_identity
          << " queue_image=" << image_identity_;
    }
    ++dropped_stale_frame_count_;
    RecycleSlotLocked(slot_index, false);
    wake_.notify_all();
    return;
  }

  // Supersede older Ready frames for the same layer (latest-compatible wins).
  for (int i = 0; i < kSlotCount; ++i) {
    if (i == slot_index) {
      continue;
    }
    auto& other = slots_[static_cast<std::size_t>(i)];
    if (other.state == SlotState::Ready &&
        other.preview_metadata.frame_role == metadata.frame_role) {
      if (metadata.frame_role == FrameRole::DetailPatch) {
        qCDebug(editorPresentLog)
        << "[ROI_TRACE][queue-supersede] old_request="
            << other.preview_metadata.presentation_request_id
            << " new_request=" << metadata.presentation_request_id << " old_slot=" << i
            << " new_slot=" << slot_index;
      }
      diag::NoteRenderE2eTerminal(other.preview_metadata.presentation_request_id,
                                  "superseded-present-queue");
      ++dropped_stale_frame_count_;
      RecycleSlotLocked(i, false);
    }
  }

  slot.state             = SlotState::Ready;
  slot.presentation_mode = mode;
  slot.preview_metadata  = metadata;
  slot.geometry          = geometry;
  slot.sequence          = ++sequence_;
  if (metadata.frame_role == FrameRole::DetailPatch) {
    qCDebug(editorPresentLog)
        << "[ROI_TRACE][queue-ready] request=" << metadata.presentation_request_id
        << " slot=" << slot_index << " sequence=" << slot.sequence << " size=" << slot.width << 'x'
        << slot.height << " image=" << slot.image_identity
        << " session_epoch=" << slot.session_epoch << " roi_norm="
        << metadata.source_roi_norm.x << ',' << metadata.source_roi_norm.y << ','
        << metadata.source_roi_norm.width << ',' << metadata.source_roi_norm.height;
  }
  if (mapped_slot_idx_ == slot_index) {
    mapped_slot_idx_ = -1;
  }
  wake_.notify_all();
}

void DirectPresentQueue::AbandonWrite(int slot_index) {
  std::lock_guard lock(mutex_);
  if (!IsValidSlot(slot_index)) {
    return;
  }
  auto& slot = slots_[static_cast<std::size_t>(slot_index)];
  if (slot.state == SlotState::ProducerWriting) {
    RecycleSlotLocked(slot_index, false);
    wake_.notify_all();
  }
}

auto DirectPresentQueue::ConsumeNewestReady(FrameRole layer, std::uint64_t session_epoch,
                                            std::uint64_t image_identity)
    -> std::optional<ReadyFrame> {
  std::lock_guard lock(mutex_);
  int             best          = -1;
  std::uint64_t   best_request  = 0;
  std::uint64_t   best_sequence = 0;
  for (int i = 0; i < kSlotCount; ++i) {
    const auto& slot = slots_[static_cast<std::size_t>(i)];
    if (slot.state != SlotState::Ready || !slot.native.valid()) {
      continue;
    }
    if (slot.preview_metadata.frame_role != layer) {
      continue;
    }
    if (session_epoch != 0 && slot.session_epoch != 0 &&
        slot.session_epoch != session_epoch) {
      continue;
    }
    if (image_identity != 0 && slot.image_identity != 0 && slot.image_identity != image_identity) {
      continue;
    }
    const auto request_id = slot.preview_metadata.presentation_request_id;
    const bool better     = best < 0 || request_id > best_request ||
                        (request_id == best_request && slot.sequence > best_sequence);
    if (better) {
      best         = i;
      best_request = request_id;
      best_sequence = slot.sequence;
    }
  }
  if (best < 0) {
    return std::nullopt;
  }

  // Supersede other Ready frames for this layer.
  for (int i = 0; i < kSlotCount; ++i) {
    if (i == best) {
      continue;
    }
    auto& other = slots_[static_cast<std::size_t>(i)];
    if (other.state == SlotState::Ready && other.preview_metadata.frame_role == layer) {
      ++dropped_stale_frame_count_;
      RecycleSlotLocked(i, false);
    }
  }

  auto& chosen = slots_[static_cast<std::size_t>(best)];
  chosen.state = SlotState::RendererReading;
  active_idx_  = best;
  if (layer == FrameRole::DetailPatch) {
    qCDebug(editorPresentLog)
        << "[ROI_TRACE][queue-consume] request="
        << chosen.preview_metadata.presentation_request_id << " slot=" << best
        << " sequence=" << chosen.sequence << " size=" << chosen.width << 'x' << chosen.height
        << " image=" << chosen.image_identity << " session_epoch=" << chosen.session_epoch
        << " roi_norm=" << chosen.preview_metadata.source_roi_norm.x << ','
        << chosen.preview_metadata.source_roi_norm.y << ','
        << chosen.preview_metadata.source_roi_norm.width << ','
        << chosen.preview_metadata.source_roi_norm.height;
  }
  ReadyFrame frame;
  frame.slot = SnapshotLocked(best);
  return frame;
}

void DirectPresentQueue::CompleteRendererRead(int slot_index) {
  std::lock_guard lock(mutex_);
  if (!IsValidSlot(slot_index)) {
    return;
  }
  auto& slot = slots_[static_cast<std::size_t>(slot_index)];
  if (slot.state != SlotState::RendererReading) {
    return;
  }
  // Keep the native resource; slot returns to Available for reuse at same size.
  RecycleSlotLocked(slot_index, false);
  slot.release_order = ++release_count_;
  wake_.notify_all();
}

void DirectPresentQueue::NoteFrameComposed(std::uint64_t request_id, std::uint64_t session_epoch,
                                           std::uint64_t image_identity) {
  std::lock_guard lock(mutex_);
  last_composed_session_epoch_ = session_epoch;
  if (request_id != 0) {
    last_composed_request_id_ = request_id;
  }
  (void)image_identity;
  ++composed_frame_count_;
}

void DirectPresentQueue::SetConsumerAvailable(bool available) {
  std::lock_guard lock(mutex_);
  consumer_available_ = available;
  if (!available) {
    // Wake producers blocked in WaitForWritableSlot so they observe failure.
    wake_.notify_all();
  } else {
    wake_.notify_all();
  }
}

void DirectPresentQueue::SetPresentationSuspended(bool suspended) {
  std::lock_guard lock(mutex_);
  presentation_suspended_ = suspended;
  wake_.notify_all();
}

auto DirectPresentQueue::PresentationSuspended() const -> bool {
  std::lock_guard lock(mutex_);
  return presentation_suspended_;
}

void DirectPresentQueue::InvalidateTargetsLocked(bool bump_target_generation) {
  if (bump_target_generation) {
    ++target_generation_;
  }
  for (int i = 0; i < kSlotCount; ++i) {
    auto& slot = slots_[static_cast<std::size_t>(i)];
    if (slot.state == SlotState::ProducerWriting) {
      // Leave producer-writing slots; AbandonWrite will recycle.
      if (slot.native.valid()) {
        // Mark identity stale so NotifyReady drops them.
        slot.session_epoch = 0;
      }
      continue;
    }
    RecycleSlotLocked(i, true);
  }
  pending_requests_.clear();
  failed_requests_.clear();
  mapped_slot_idx_ = -1;
  active_idx_      = 0;
  write_idx_       = 1;
  wake_.notify_all();
}

void DirectPresentQueue::InvalidateSessionEpoch(std::uint64_t session_epoch,
                                                   std::uint64_t image_identity) {
  std::lock_guard lock(mutex_);
  session_epoch_                   = session_epoch;
  image_identity_                     = image_identity;
  // Drop ready/available content from the previous session; keep producer writes
  // until they abandon so Map cannot hang forever without a wake.
  for (int i = 0; i < kSlotCount; ++i) {
    auto& slot = slots_[static_cast<std::size_t>(i)];
    if (slot.state == SlotState::ProducerWriting) {
      slot.session_epoch = 0;
      continue;
    }
    if (slot.state == SlotState::Ready || slot.state == SlotState::RendererReading ||
        slot.state == SlotState::Available) {
      // Keep native capacity; clear ready content and session stamp.
      if (slot.state == SlotState::Ready || slot.state == SlotState::RendererReading) {
        slot.state            = SlotState::Available;
        slot.preview_metadata = {};
        slot.sequence         = 0;
      }
      slot.session_epoch = session_epoch;
      slot.image_identity   = image_identity;
    }
  }
  pending_requests_.clear();
  failed_requests_.clear();
  wake_.notify_all();
}

void DirectPresentQueue::InvalidateTargetGeneration() {
  std::lock_guard lock(mutex_);
  InvalidateTargetsLocked(true);
}

void DirectPresentQueue::Shutdown() {
  std::lock_guard lock(mutex_);
  shutdown_           = true;
  consumer_available_ = false;
  InvalidateTargetsLocked(false);
}

auto DirectPresentQueue::DrainReleasedNatives() -> std::vector<SlotNative> {
  std::lock_guard         lock(mutex_);
  std::vector<SlotNative> out(release_queue_.begin(), release_queue_.end());
  release_queue_.clear();
  return out;
}

auto DirectPresentQueue::CurrentTargetGeneration() const -> std::uint64_t {
  std::lock_guard lock(mutex_);
  return target_generation_;
}

auto DirectPresentQueue::CurrentSessionEpoch() const -> std::uint64_t {
  std::lock_guard lock(mutex_);
  return session_epoch_;
}

auto DirectPresentQueue::CurrentImageIdentity() const -> std::uint64_t {
  std::lock_guard lock(mutex_);
  return image_identity_;
}

auto DirectPresentQueue::DiagnosticsSnapshot() const -> Diagnostics {
  std::lock_guard lock(mutex_);
  Diagnostics     diag;
  diag.target_generation              = target_generation_;
  diag.session_epoch               = session_epoch_;
  diag.image_identity                 = image_identity_;
  diag.last_composed_session_epoch = last_composed_session_epoch_;
  diag.last_composed_request_id       = last_composed_request_id_;
  diag.composed_frame_count           = composed_frame_count_;
  diag.dropped_stale_frame_count      = dropped_stale_frame_count_;
  diag.consumer_available             = consumer_available_ && !shutdown_;
  diag.presentation_suspended         = presentation_suspended_;
  for (const auto& slot : slots_) {
    if (slot.native.valid()) {
      ++diag.live_target_count;
    }
    switch (slot.state) {
      case SlotState::Available:
        if (slot.native.valid()) {
          ++diag.available_count;
        }
        break;
      case SlotState::ProducerWriting:
        ++diag.producer_writing_count;
        break;
      case SlotState::Ready:
        ++diag.ready_count;
        break;
      case SlotState::RendererReading:
        break;
    }
  }
  return diag;
}

auto DirectPresentQueue::SlotAt(int index) const -> std::optional<SlotSnapshot> {
  std::lock_guard lock(mutex_);
  if (!IsValidSlot(index)) {
    return std::nullopt;
  }
  return SnapshotLocked(index);
}

auto DirectPresentQueue::HasWritableSlot(int width, int height, std::uint64_t session_epoch,
                                         std::uint64_t image_identity) const -> bool {
  std::lock_guard lock(mutex_);
  for (int i = 0; i < kSlotCount; ++i) {
    const auto& slot = slots_[static_cast<std::size_t>(i)];
    if (slot.state == SlotState::Available && slot.native.valid() && slot.width == width &&
        slot.height == height &&
        (session_epoch == 0 || slot.session_epoch == session_epoch) &&
        (image_identity == 0 || slot.image_identity == image_identity)) {
      return true;
    }
  }
  return false;
}

auto DirectPresentQueue::HasReadyFrame() const -> bool {
  std::lock_guard lock(mutex_);
  for (const auto& slot : slots_) {
    if (slot.state == SlotState::Ready) {
      return true;
    }
  }
  return !pending_requests_.empty();
}

}  // namespace alcedo::editor_rhi
