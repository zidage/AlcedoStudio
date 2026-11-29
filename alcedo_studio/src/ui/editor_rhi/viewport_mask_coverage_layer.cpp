//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/viewport_mask_coverage_layer.hpp"

#include <QByteArray>
#include <QSize>
#include <algorithm>
#include <utility>

#include "ui/edit_viewer/frame_sink.hpp"
#include "ui/editor_rhi/editor_backend.hpp"
#include "ui/editor_rhi/native_resource_counters.hpp"
#include "utils/diagnostics/app_logging.hpp"

using alcedo::diag::editorPresentLog;

namespace alcedo::editor_rhi {

ViewportMaskCoverageLayer::~ViewportMaskCoverageLayer() { Release(); }

void ViewportMaskCoverageLayer::Attach(std::shared_ptr<DirectPresentQueue>       queue,
                                       std::shared_ptr<ViewportMaskCoverageSink> sink) {
  if (queue == queue_ && sink == sink_) {
    return;
  }
  Release();
  queue_         = std::move(queue);
  sink_          = std::move(sink);
  applied_clear_ = sink_ ? sink_->ClearedThrough() : 0;
}

auto ViewportMaskCoverageLayer::ApplyClear() -> bool {
  if (!sink_) {
    return false;
  }
  const auto cleared_through = sink_->ClearedThrough();
  if (cleared_through == applied_clear_) {
    return false;
  }
  applied_clear_ = cleared_through;
  if (texture_ == nullptr || sequence_ > cleared_through) {
    return false;
  }
  Release();
  return true;
}

auto ViewportMaskCoverageLayer::ClearedBySink(std::uint64_t sequence) const -> bool {
  return sink_ && sequence <= sink_->ClearedThrough();
}

void ViewportMaskCoverageLayer::FulfillTargetRequests(QRhi* rhi, ILeaseTargetAdapter& adapter,
                                                      std::uint64_t session_epoch,
                                                      std::uint64_t image_identity) {
  if (!queue_ || rhi == nullptr || session_epoch == 0) {
    return;
  }
  adapter_ = &adapter;
  for (const auto& request : queue_->DrainSizeRequests()) {
    if (!request.valid() || request.session_epoch != session_epoch ||
        (request.image_identity != 0 && request.image_identity != image_identity)) {
      continue;
    }
    const auto prepare =
        queue_->PrepareWrite(request.width, request.height, session_epoch, image_identity);
    if (prepare.ok && !prepare.need_create) {
      continue;  // An earlier request of this pass created the same size.
    }
    const TargetGeneration generation{queue_->CurrentTargetGeneration(), session_epoch,
                                      request.layer_generation, image_identity};
    const auto layer = sink_ != nullptr ? sink_->LeaseLayer() : LeaseFrameLayer::MaskCoverage;
    auto lease = adapter.CreateTarget(rhi, QSize(request.width, request.height), generation, layer);
    if (!lease.has_value()) {
      last_error_ = adapter.lastError();
      qCWarning(editorPresentLog, "[EditorPresent] coverage target allocation failed %dx%d: %s",
                request.width, request.height, last_error_.c_str());
      queue_->FailSizeRequest(request);
      continue;
    }
    DirectPresentQueue::SlotNative native;
    native.backend           = lease->backend;
    native.handle_kind       = lease->handle_kind;
    native.writable_kind     = lease->writable_kind;
    native.native_handle     = lease->native_handle;
    native.writable_resource = lease->writable_resource;
    native.sync_object       = lease->sync_object;
    native.sync_value        = lease->sync_value;
    native.adapter_cookie    = lease->native_handle;
    bool published           = prepare.slot_index >= 0 &&
                     queue_->PublishCreatedSlot(prepare.slot_index, request.width, request.height,
                                                native, session_epoch, image_identity);
    for (int i = 0; !published && i < DirectPresentQueue::kSlotCount; ++i) {
      published = queue_->PublishCreatedSlot(i, request.width, request.height, native,
                                             session_epoch, image_identity);
    }
    if (!published) {
      last_error_ = "the coverage queue has no free slot for a new target";
      adapter.DestroyTarget(*lease);
      queue_->FailSizeRequest(request);
      continue;
    }
    owned_natives_.push_back(*lease);
    last_error_.clear();
  }
}

auto ViewportMaskCoverageLayer::ConsumeNewest(QRhi* rhi, std::uint64_t session_epoch,
                                              std::uint64_t            image_identity,
                                              QRhiResourceUpdateBatch* updates) -> bool {
  if (!queue_ || rhi == nullptr) {
    return false;
  }
  if (updates && sink_) {
    auto pending = sink_->TakePendingHostCoverage(session_epoch, image_identity);
    if (pending && !ClearedBySink(pending->sequence)) {
      const auto& frame = pending->frame;
      auto* texture = rhi->newTexture(QRhiTexture::RGBA32F, QSize(frame.width, frame.height), 1);
      if (!texture || !texture->create()) {
        delete texture;
        last_error_ = "failed to create the coverage upload texture";
        return false;
      }
      // The upload batch owns these bytes until QRhi consumes the update.
      QByteArray bytes(static_cast<const char*>(frame.pixels.get()),
                       static_cast<qsizetype>(frame.row_bytes * frame.height));
      QRhiTextureSubresourceUploadDescription description(bytes);
      description.setDataStride(static_cast<quint32>(frame.row_bytes));
      description.setSourceSize(QSize(frame.width, frame.height));
      updates->uploadTexture(
          texture, QRhiTextureUploadDescription(QRhiTextureUploadEntry(0, 0, description)));
      NativeResourceCounters::Instance().OnCreateImportedQRhiTexture();
      Install(texture, -1, {}, pending->presentation, pending->sequence);
      return true;
    }
  }
  return queue_->backend() == EditorBackend::Metal
             ? ConsumeMetal(rhi, session_epoch, image_identity)
             : ConsumeQueued(rhi, session_epoch, image_identity);
}

auto ViewportMaskCoverageLayer::ConsumeQueued(QRhi* rhi, std::uint64_t session_epoch,
                                              std::uint64_t image_identity) -> bool {
  const auto frame =
      queue_->ConsumeNewestReady(FrameRole::InteractivePrimary, session_epoch, image_identity);
  if (!frame.has_value()) {
    return false;
  }
  const auto& slot     = frame->slot;
  const auto& metadata = slot.preview_metadata;
  if (metadata.session_epoch != session_epoch || metadata.image_identity != image_identity) {
    // Written for an image session that ended while the frame was in flight.
    queue_->CompleteRendererRead(slot.index);
    return false;
  }
  const auto sequence = sink_ ? sink_->SequenceOfSlot(slot.index) : 0;
  if (ClearedBySink(sequence)) {
    // Published before a ClearCoverage: never displayed.
    queue_->CompleteRendererRead(slot.index);
    return false;
  }
  auto* texture = Import(rhi, slot.width, slot.height, slot.native.native_handle);
  if (texture != nullptr && adapter_ != nullptr &&
      !adapter_->NoteRendererImport(slot.native.native_handle)) {
    last_error_ = adapter_->lastError();
    qCWarning(editorPresentLog, "[EditorPresent] coverage import failed: %s", last_error_.c_str());
    texture->destroy();
    delete texture;
    NativeResourceCounters::Instance().OnDestroyImportedQRhiTexture();
    texture = nullptr;
  }
  if (texture == nullptr) {
    queue_->CompleteRendererRead(slot.index);
    return false;
  }
  Install(texture, slot.index, {},
          sink_ ? sink_->PresentationOfSlot(slot.index) : MaskCoveragePresentation{}, sequence);
  native_handle_ = slot.native.native_handle;
  return true;
}

auto ViewportMaskCoverageLayer::ConsumeMetal(QRhi* rhi, std::uint64_t session_epoch,
                                             std::uint64_t image_identity) -> bool {
#ifdef HAVE_METAL
  if (!sink_) {
    return false;
  }
  auto pending = sink_->TakePendingMetalCoverage(session_epoch, image_identity);
  if (!pending.has_value() || ClearedBySink(pending->sequence)) {
    return false;
  }
  auto* texture =
      Import(rhi, pending->frame.width, pending->frame.height, pending->frame.texture_handle);
  if (texture == nullptr) {
    return false;
  }
  Install(texture, -1, std::move(pending->frame.owner), pending->presentation, pending->sequence);
  return true;
#else
  (void)rhi;
  (void)session_epoch;
  (void)image_identity;
  return false;
#endif
}

auto ViewportMaskCoverageLayer::Import(QRhi* rhi, int width, int height,
                                       std::uintptr_t native_handle) -> QRhiTexture* {
  const int layout  = adapter_ != nullptr ? adapter_->ImportedNativeLayout() : 0;
  auto*     texture = rhi->newTexture(QRhiTexture::RGBA32F, QSize(width, height), 1);
  if (texture == nullptr || !texture->createFrom({static_cast<quint64>(native_handle), layout})) {
    last_error_ = "failed to import a completed coverage frame";
    qCWarning(editorPresentLog, "[EditorPresent] coverage import failed handle=%llu",
              static_cast<unsigned long long>(native_handle));
    delete texture;
    return nullptr;
  }
  texture->setNativeLayout(layout);
  NativeResourceCounters::Instance().OnCreateImportedQRhiTexture();
  return texture;
}

void ViewportMaskCoverageLayer::Install(QRhiTexture* texture, int slot_index,
                                        std::shared_ptr<const void>     owner,
                                        const MaskCoveragePresentation& presentation,
                                        std::uint64_t                   sequence) {
  // The replacement is imported; only now may the previous frame go.
  Release();
  texture_      = texture;
  slot_index_   = slot_index;
  owner_        = std::move(owner);
  presentation_ = presentation;
  sequence_     = sequence;
  last_error_.clear();
}

void ViewportMaskCoverageLayer::Release() {
  if (texture_ != nullptr) {
    if (texture_release_observer_) {
      texture_release_observer_(texture_);
    }
    texture_->destroy();
    delete texture_;
    texture_ = nullptr;
    NativeResourceCounters::Instance().OnDestroyImportedQRhiTexture();
  }
  if (slot_index_ >= 0 && queue_) {
    // OpenCL acquires the same GL texture for the next write: the last OpenGL sample must finish.
    if (queue_->backend() == EditorBackend::OpenCl) {
      FinishOpenGlBeforeOpenClSharedTextureReuse();
    }
    if (adapter_ != nullptr && native_handle_ != 0) {
      adapter_->NoteRendererRelease(native_handle_);
    }
    queue_->CompleteRendererRead(slot_index_);
  }
  slot_index_    = -1;
  native_handle_ = 0;
  owner_.reset();
  presentation_ = {};
  sequence_     = 0;
}

void ViewportMaskCoverageLayer::ReleaseWithDevice(ILeaseTargetAdapter* adapter) {
  if (sink_) {
    sink_->MarkDisplayLost();
  }
  Release();
  if (queue_) {
    queue_->InvalidateTargetGeneration();
  }
  if (adapter != nullptr) {
    DestroyRetiredNatives(*adapter);
  }
  adapter_ = nullptr;
}

void ViewportMaskCoverageLayer::DestroyRetiredNatives(ILeaseTargetAdapter& adapter) {
  if (!queue_) {
    return;
  }
  for (const auto& native : queue_->DrainReleasedNatives()) {
    const auto it = std::find_if(owned_natives_.begin(), owned_natives_.end(),
                                 [&](const WritableTargetLease& lease) {
                                   return lease.native_handle == native.native_handle;
                                 });
    if (it != owned_natives_.end()) {
      adapter.DestroyTarget(*it);
      owned_natives_.erase(it);
    }
  }
}

void ViewportMaskCoverageLayer::DestroyNatives(ILeaseTargetAdapter& adapter) {
  for (const auto& lease : owned_natives_) {
    adapter.DestroyTarget(lease);
  }
  owned_natives_.clear();
  adapter_ = nullptr;
}

}  // namespace alcedo::editor_rhi
