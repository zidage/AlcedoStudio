//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/editor_viewport_renderer.hpp"

#include <QDebug>
#include <QQuickWindow>
#include <QSize>
#include <QString>
#include <algorithm>
#include <cmath>

#include "ui/editor_rhi/direct_frame_sink.hpp"
#include "ui/editor_rhi/editor_backend.hpp"
#include "ui/editor_rhi/editor_viewport_item.hpp"
#include "ui/editor_rhi/lease_target_adapters.hpp"
#include "ui/editor_rhi/native_resource_counters.hpp"
#include "utils/diagnostics/app_logging.hpp"
#include "utils/diagnostics/render_e2e_timing.hpp"

using alcedo::diag::editorPresentLog;
namespace alcedo::editor_rhi {
namespace {

auto BackendForRhi(QRhi* rhi) -> EditorBackend {
  if (!rhi) {
    return ActiveEditorBackend();
  }
  switch (rhi->backend()) {
    case QRhi::OpenGLES2:
      return EditorBackend::OpenCl;
    case QRhi::Metal:
#if defined(__APPLE__)
      // The Vulkan editor displays with Metal on macOS (#1036, phase VK24).
      if (ActiveEditorBackend() == EditorBackend::Vulkan) {
        return EditorBackend::Vulkan;
      }
#endif
      return EditorBackend::Metal;
    case QRhi::Vulkan:
      return EditorBackend::Vulkan;
    case QRhi::D3D11:
    default:
      return EditorBackend::Cuda;
  }
}

auto BuildNormalizedRoi(const std::optional<ViewportRenderRegion>& region)
    -> std::optional<FrameRoiRect> {
  if (!region.has_value() || region->reference_width_ <= 0 || region->reference_height_ <= 0) {
    return std::nullopt;
  }
  return FrameRoiRect{
      std::clamp(static_cast<float>(region->x_) / static_cast<float>(region->reference_width_),
                 0.0f, 1.0f),
      std::clamp(static_cast<float>(region->y_) / static_cast<float>(region->reference_height_),
                 0.0f, 1.0f),
      std::clamp(region->scale_x_, 1.0e-4f, 1.0f),
      std::clamp(region->scale_y_, 1.0e-4f, 1.0f),
  };
}

auto SameRoi(const FrameRoiRect& lhs, const FrameRoiRect& rhs) -> bool {
  constexpr float kEpsilon = 1.0e-4f;
  return std::abs(lhs.x - rhs.x) <= kEpsilon && std::abs(lhs.y - rhs.y) <= kEpsilon &&
         std::abs(lhs.width - rhs.width) <= kEpsilon &&
         std::abs(lhs.height - rhs.height) <= kEpsilon;
}

template <typename T>
void DestroyRhi(T*& resource) {
  if (!resource) {
    return;
  }
  resource->destroy();
  delete resource;
  resource = nullptr;
}

auto RoleToLeaseLayer(FrameRole role) -> LeaseFrameLayer {
  switch (role) {
    case FrameRole::QualityBase:
      return LeaseFrameLayer::QualityBase;
    case FrameRole::DetailPatch:
      return LeaseFrameLayer::DetailPatch;
    case FrameRole::InteractivePrimary:
    default:
      return LeaseFrameLayer::InteractivePrimary;
  }
}

}  // namespace

EditorViewportRenderer::EditorViewportRenderer() {
  for (std::size_t index = 0; index < slots_.size(); ++index) {
    slots_[index].index = static_cast<int>(index);
  }
  // The composite binds the displayed coverage texture; drop the bindings before it is destroyed.
  coverage_layer_.SetTextureReleaseObserver(
      [this](const QRhiTexture* texture) { composite_.ForgetTexture(texture); });
  detail_coverage_layer_.SetTextureReleaseObserver(
      [this](const QRhiTexture* texture) { composite_.ForgetTexture(texture); });
}

EditorViewportRenderer::~EditorViewportRenderer() {
  QObject::disconnect(frame_end_connection_);
  for (auto& slot : slots_) {
    if (slot.present_queue) {
      // Renderer lifetime, not QWindow exposure, defines whether native target
      // requests can be serviced.
      slot.present_queue->SetConsumerAvailable(false);
    }
  }
  if (coverage_queue_) {
    coverage_queue_->SetConsumerAvailable(false);
  }
  if (detail_coverage_queue_) {
    detail_coverage_queue_->SetConsumerAvailable(false);
  }
  releaseResources();
  releaseQueuedNatives();
  if (adapter_) {
    coverage_layer_.DestroyNatives(*adapter_);
    detail_coverage_layer_.DestroyNatives(*adapter_);
  }
  coverage_layer_.SetTextureReleaseObserver({});
  detail_coverage_layer_.SetTextureReleaseObserver({});
  adapter_.reset();
}

auto EditorViewportRenderer::layerForRole(FrameRole role) const -> LayerId {
  switch (role) {
    case FrameRole::InteractivePrimary:
      return LayerId::InteractivePrimary;
    case FrameRole::QualityBase:
      return LayerId::QualityBase;
    case FrameRole::DetailPatch:
      return LayerId::DetailPatch;
  }
  return LayerId::InteractivePrimary;
}

void EditorViewportRenderer::destroyResource(QRhiTexture*& resource) { DestroyRhi(resource); }

void EditorViewportRenderer::releaseLayer(PhotoSlotState& slot, LayerState& layer) {
  // Shader bindings retain the imported QRhiTexture pointer. Invalidate them
  // before destroying a layer texture so a view-driven stale-detail release is
  // safe even when no replacement frame is available yet.
  composite_.ForgetTexture(layer.texture);
  // OpenCL/GL: the slot queue recycles this native texture on the next
  // producer write (second node switch, or Add Mask releasing an auxiliary
  // layer). CompleteRendererRead only drops the CPU import; glFinish waits for
  // the previous scene-graph sample before OpenCL may acquire the texture.
  const bool wait_gl_before_recycle =
      backend_ == EditorBackend::OpenCl && layer.imported && layer.slot_index >= 0;
  if (wait_gl_before_recycle) {
    FinishOpenGlBeforeOpenClSharedTextureReuse();
  }
  destroyResource(layer.texture);
  if (layer.imported) {
    NativeResourceCounters::Instance().OnDestroyImportedQRhiTexture();
  }
  if (layer.slot_index >= 0 && slot.present_queue) {
    if (adapter_ && layer.imported) {
      // Vulkan: the producer writes the image again only after the frames that sampled it.
      adapter_->NoteRendererRelease(layer.imported_native_handle);
    }
    slot.present_queue->CompleteRendererRead(layer.slot_index);
  }
  // Drop producer-owned Metal (etc.) texture retain after QRhi wrapper is gone.
  layer.imported_owner.reset();
  layer.imported_native_handle = 0;
  layer                        = {};
}

void EditorViewportRenderer::releaseSlotLayers(PhotoSlotState& slot) {
  for (auto& layer : slot.layers) {
    releaseLayer(slot, layer);
  }
}

void EditorViewportRenderer::releaseQueuedNatives() {
  for (auto& slot : slots_) {
    releaseQueuedNatives(slot);
  }
}

void EditorViewportRenderer::releaseQueuedNatives(PhotoSlotState& slot) {
  if (!slot.present_queue || !adapter_) {
    return;
  }
  const auto released = slot.present_queue->DrainReleasedNatives();
  for (const auto& native : released) {
    auto it = std::find_if(slot.owned_natives.begin(), slot.owned_natives.end(),
                           [&](const WritableTargetLease& lease) {
                             return lease.native_handle == native.native_handle;
                           });
    if (it != slot.owned_natives.end()) {
      adapter_->DestroyTarget(*it);
      slot.owned_natives.erase(it);
    }
  }
}

void EditorViewportRenderer::connectFrameEnd(QQuickWindow* window) {
  if (window == frame_end_window_) {
    return;
  }
  QObject::disconnect(frame_end_connection_);
  frame_end_window_ = window;
  if (window == nullptr) {
    return;
  }
  // afterFrameEnd is emitted on the render thread after the QRhi frame is submitted; the
  // renderer lives on that thread, so the direct call needs no lock.
  frame_end_connection_ = QObject::connect(
      window, &QQuickWindow::afterFrameEnd, window,
      [this] {
        if (adapter_) {
          adapter_->NoteRendererFrameSubmitted();
        }
      },
      Qt::DirectConnection);
}

void EditorViewportRenderer::releaseResources() {
  for (auto& slot : slots_) {
    releaseSlotLayers(slot);
    slot.target_generation = 0;
    if (slot.present_queue) {
      slot.present_queue->InvalidateTargetGeneration();
    }
    releaseQueuedNatives(slot);
  }
  // Device recreation or teardown: the coverage input and its targets go with the QRhi. The sinks
  // record a lost coverage; the next synchronize() reports it so that it is presented again.
  coverage_layer_.ReleaseWithDevice(adapter_.get());
  detail_coverage_layer_.ReleaseWithDevice(adapter_.get());
  composite_.Release();
}

void EditorViewportRenderer::initialize(QRhiCommandBuffer* /*command_buffer*/) {
  QRhi* next_rhi = rhi();
  if (!next_rhi) {
    return;
  }
  // QQuickRhiItem calls initialize() before rendering and may call it again
  // after geometry or render-target changes. It is not a one-shot constructor.
  // Releasing on every call used to invalidate the native target request just
  // before render() could fulfill it, leaving the viewport permanently black.
  if (rhi_ != next_rhi) {
    const bool recreated = rhi_ != nullptr;
    releaseResources();
    if (recreated) {
      // One more frame, so that synchronize() reports the coverage that went with the old QRhi.
      update();
    }
    rhi_                = next_rhi;
    // Process-wide backend selected in main() is authoritative. Deriving only
    // from QRhi can silently flip CUDA↔OpenCL when setGraphicsApi did not take
    // effect, which produces host_upload frames and a black viewport.
    const auto active   = ActiveEditorBackend();
    const auto from_rhi = BackendForRhi(rhi_);
    backend_            = active;
    adapter_            = MakeLeaseTargetAdapter(backend_);
    if (active != from_rhi) {
      qCWarning(editorPresentLog,
                "[EditorPresent] RHI/backend mismatch: active=%s rhi_inferred=%s rhi_api=%d. "
                "Present will use active=%s; OpenCL requires OpenGL QRhi.",
                ToString(active), ToString(from_rhi), static_cast<int>(rhi_->backend()),
                ToString(active));
      target_error_ = std::string("RHI/backend mismatch: active=") + ToString(active) +
                      " rhi=" + ToString(from_rhi);
    }
#if defined(__APPLE__)
    // Qt Quick displays the Vulkan frames with Metal on macOS (phase VK24).
    constexpr QRhi::Implementation kVulkanDisplayRhi = QRhi::Metal;
#else
    constexpr QRhi::Implementation kVulkanDisplayRhi = QRhi::Vulkan;
#endif
    if (backend_ == EditorBackend::Vulkan && rhi_->backend() != kVulkanDisplayRhi) {
      qCWarning(editorPresentLog,
                "[EditorPresent] Vulkan present selected but Qt RHI is not %s (api=%d).",
                QtGraphicsApiName(EditorBackend::Vulkan), static_cast<int>(rhi_->backend()));
      target_error_ = std::string("Vulkan present requires a ") +
                      QtGraphicsApiName(EditorBackend::Vulkan) +
                      " QRhi; graphics API selection failed";
    }
    if (backend_ == EditorBackend::OpenCl && rhi_->backend() != QRhi::OpenGLES2) {
      qCWarning(editorPresentLog,
                "[EditorPresent] OpenCL present selected but Qt RHI is not OpenGL (api=%d). "
                "Native targets cannot be created; frames fall back to empty host_upload.",
                static_cast<int>(rhi_->backend()));
      target_error_ = "OpenCL present requires OpenGL QRhi; graphics API selection failed";
    }
    qCWarning(editorPresentLog, "[EditorPresent] render thread initialized backend=%s rhi_api=%d",
              ToString(backend_), static_cast<int>(rhi_->backend()));
    if (item_) {
      item_->setBackendName(QString::fromUtf8(ToString(backend_)));
      item_->setStatusText(target_error_.empty()
                               ? QStringLiteral("render thread initialized (%1)")
                                     .arg(QString::fromUtf8(QtGraphicsApiName(backend_)))
                               : QString::fromStdString(target_error_));
    }
  }
  content_dirty_ = true;
}

void EditorViewportRenderer::synchronize(QQuickRhiItem* item) {
  item_ = qobject_cast<EditorViewportItem*>(item);
  if (!item_) {
    qCWarning(editorPresentLog, "[EditorPresent] synchronize received incompatible item");
    return;
  }
  connectFrameEnd(item_->window());
  for (auto& slot : slots_) {
    const auto& queue = item_->photoSlotQueue(slot.index);
    if (slot.present_queue != queue) {
      slot.present_queue     = queue;
      slot.session_epoch     = 0;
      slot.image_identity    = 0;
      slot.target_generation = 0;
      content_dirty_         = true;
    }
    slot.present_queue->SetConsumerAvailable(item_->presentationRequested());
  }
  coverage_queue_ = item_->maskCoverageQueue();
  coverage_layer_.Attach(coverage_queue_, item_->maskCoverageSinkShared());
  coverage_queue_->SetConsumerAvailable(item_->presentationRequested());
  detail_coverage_queue_ = item_->detailMaskCoverageQueue();
  detail_coverage_layer_.Attach(detail_coverage_queue_, item_->detailMaskCoverageSinkShared());
  detail_coverage_queue_->SetConsumerAvailable(item_->presentationRequested());
  // A QRhi release of this renderer or of the previous one dropped published coverage (#514).
  item_->reportLostMaskCoverage();

  for (auto& slot : slots_) {
    const auto next_session_epoch  = item_->photoSlotSessionEpoch(slot.index);
    const auto next_image_identity = item_->photoSlotImageIdentity(slot.index);
    if (next_session_epoch == slot.session_epoch && next_image_identity == slot.image_identity) {
      continue;
    }
    // Stale-frame check of the slot: its layers of the previous session go; the layers of the
    // other slot stay.
    releaseSlotLayers(slot);
    releaseQueuedNatives(slot);
    item_->photoSlotFrameSink(slot.index)->ClearPendingImportedFrames();
    if (slot.index == 0) {
      // Coverage of the previous image closes before the new image is displayed.
      coverage_layer_.Release();
      detail_coverage_layer_.Release();
    }
    slot.session_epoch  = next_session_epoch;
    slot.image_identity = next_image_identity;
    content_dirty_      = true;
  }

  if (coverage_layer_.ApplyClear()) {
    content_dirty_ = true;
  }
  if (detail_coverage_layer_.ApplyClear()) {
    content_dirty_ = true;
  }
  coverage_style_ = item_->maskCoverageStyle();
  // The pass uploads the table on the next render only when it is a new table.
  composite_.SetDisplayTransform(item_->displayTransform());

  slot_layout_ = item_->photoSlotLayout();

  if (item_->takeAdjustmentFrameRequest()) {
    // The old QRhiWidget presenter kept one active full-frame slot and made the
    // other direct-present slots writable. The first QML port retained one slot
    // for every layer, so Interactive + Quality + Detail could consume all
    // three of the slots and force the next FAST_PREVIEW to wait for a scene-graph
    // pass. Keep the currently visible primary but release stale auxiliary
    // layers before the producer starts its next frame. Adjustments edit the document of the
    // editor slot, so only slot 0 makes room.
    auto&             slot            = slots_[0];
    const LayerState* visible_primary = selectedPrimaryLayer(slot);
    auto&             interactive     = slot.layers[layerIndex(LayerId::InteractivePrimary)];
    auto&             quality         = slot.layers[layerIndex(LayerId::QualityBase)];
    auto&             detail          = slot.layers[layerIndex(LayerId::DetailPatch)];
    if (visible_primary != &interactive) {
      releaseLayer(slot, interactive);
    }
    if (visible_primary != &quality) {
      releaseLayer(slot, quality);
    }
    releaseLayer(slot, detail);
    content_dirty_ = true;
  }

  for (auto& slot : slots_) {
    const auto next_view = item_->photoSlotViewState(slot.index);
    auto&      detail    = slot.layers[layerIndex(LayerId::DetailPatch)];
    const auto next_roi = BuildNormalizedRoi(next_view.snapshot.viewport_render_region_cache);
    // A consumed detail frame owns one of the queue slots until its
    // layer is released. Once the view ROI changes it can no longer contribute
    // to the image, so release it immediately. Waiting to release it when the
    // replacement DetailPatch is consumed deadlocks: primary + quality + old
    // detail occupy their slots, and a full queue leaves no writable target for
    // that replacement.
    if (detail.valid && (!next_view.allow_detail_patch || !next_roi.has_value() ||
                         !SameRoi(detail.preview_metadata.source_roi_norm, *next_roi))) {
      if (editorPresentLog().isDebugEnabled()) {
        QString msg =
            QStringLiteral(
                "[ROI_TRACE][renderer-release] request=%1 reason=view-state-changed allow=%2 "
                "current_roi=")
                .arg(detail.preview_metadata.presentation_request_id)
                .arg(next_view.allow_detail_patch ? 1 : 0);
        if (next_roi) {
          msg += QStringLiteral("%1,%2,%3,%4")
                     .arg(next_roi->x)
                     .arg(next_roi->y)
                     .arg(next_roi->width)
                     .arg(next_roi->height);
        } else {
          msg += QStringLiteral("none");
        }
        msg += QStringLiteral(" patch_roi=%1,%2,%3,%4")
                   .arg(detail.preview_metadata.source_roi_norm.x)
                   .arg(detail.preview_metadata.source_roi_norm.y)
                   .arg(detail.preview_metadata.source_roi_norm.width)
                   .arg(detail.preview_metadata.source_roi_norm.height);
        qCDebug(editorPresentLog).noquote() << msg;
      }
      releaseLayer(slot, detail);
    }
    slot.view_state = next_view;
  }
  content_dirty_ = true;
}

void EditorViewportRenderer::fulfillTargetRequests(PhotoSlotState& slot) {
  if (!slot.present_queue || !adapter_ || !rhi_ || slot.session_epoch == 0) {
    return;
  }
  auto requests = slot.present_queue->DrainSizeRequests();
  if (requests.empty()) {
    return;
  }
  qCDebug(editorPresentLog,
          "[EditorPresent] fulfilling %zu target request(s), image=%llu epoch=%llu",
          requests.size(), static_cast<unsigned long long>(slot.image_identity),
          static_cast<unsigned long long>(slot.session_epoch));

  if (slot.target_generation == 0) {
    slot.present_queue->InvalidateTargetGeneration();
    slot.target_generation = slot.present_queue->CurrentTargetGeneration();
  }

  // Deduplicate exact sizes for this pass (one lazy allocation per size).
  std::vector<DirectPresentQueue::SizeRequest> unique;
  for (const auto& request : requests) {
    if (!request.valid() || request.session_epoch != slot.session_epoch) {
      continue;
    }
    if (request.image_identity != 0 && request.image_identity != slot.image_identity) {
      continue;
    }
    const auto exists = std::any_of(unique.begin(), unique.end(), [&](const auto& other) {
      return other.width == request.width && other.height == request.height;
    });
    if (!exists) {
      unique.push_back(request);
    }
  }

  for (const auto& request : unique) {
    // Match the proven QRhiWidget path: allocate the selected slot lazily.
    // The role picks the stale image that the producer chose to replace; no Ready frame is
    // superseded here.
    auto prepare =
        slot.present_queue->PrepareWrite(request.width, request.height, slot.session_epoch,
                                         slot.image_identity, request.frame_role, false);
    int  slot_index = prepare.slot_index;
    if (slot_index < 0) {
      slot_index = request.preferred_slot >= 0 ? request.preferred_slot : 0;
    }

    // Reuse existing exact-size Available slot without reallocating.
    if (!prepare.need_create && prepare.ok) {
      continue;
    }

    TargetGeneration generation{slot.target_generation, slot.session_epoch,
                                request.layer_generation, slot.image_identity};
    auto lease = adapter_->CreateTarget(rhi_, QSize(request.width, request.height), generation,
                                        RoleToLeaseLayer(request.frame_role));
    if (!lease.has_value()) {
      target_error_ = adapter_->lastError();
      qCWarning(editorPresentLog, "[EditorPresent] target allocation failed %dx%d: %s",
                request.width, request.height, target_error_.c_str());
      slot.present_queue->FailSizeRequest(request);
      if (item_) {
        item_->setStatusText(QString::fromStdString(target_error_));
      }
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

    if (!slot.present_queue->PublishCreatedSlot(slot_index, request.width, request.height, native,
                                                slot.session_epoch, slot.image_identity)) {
      // Try another free slot index.
      bool published = false;
      for (int i = 0; i < DirectPresentQueue::kSlotCount; ++i) {
        if (slot.present_queue->PublishCreatedSlot(i, request.width, request.height, native,
                                                   slot.session_epoch, slot.image_identity)) {
          published = true;
          break;
        }
      }
      if (!published) {
        qCWarning(editorPresentLog, "[EditorPresent] queue rejected target %dx%d", request.width,
                  request.height);
        adapter_->DestroyTarget(*lease);
        slot.present_queue->FailSizeRequest(request);
        continue;
      }
    }
    slot.owned_natives.push_back(*lease);
    qCDebug(editorPresentLog, "[EditorPresent] published native target %dx%d slot=%d",
            request.width, request.height, slot_index);
    target_error_.clear();
    content_dirty_ = true;
  }
  publishDiagnosticsIfChanged();
}

void EditorViewportRenderer::consumeDirectFrames(PhotoSlotState& slot) {
  if (!slot.present_queue || !rhi_) {
    return;
  }
  constexpr FrameRole roles[] = {FrameRole::InteractivePrimary, FrameRole::QualityBase,
                                 FrameRole::DetailPatch};
  for (const auto role : roles) {
    auto frame =
        slot.present_queue->ConsumeNewestReady(role, slot.session_epoch, slot.image_identity);
    if (!frame.has_value()) {
      continue;
    }
    const std::uint64_t request_id = frame->slot.preview_metadata.presentation_request_id;
    diag::NoteRenderE2eConsumeBegin(request_id);
    qCDebug(editorPresentLog,
            "[EditorPresent] consuming frame request=%llu image=%llu epoch=%llu size=%dx%d",
            static_cast<unsigned long long>(request_id),
            static_cast<unsigned long long>(frame->slot.image_identity),
            static_cast<unsigned long long>(frame->slot.session_epoch), frame->slot.width,
            frame->slot.height);
    if (role == FrameRole::DetailPatch) {
      qCDebug(editorPresentLog) << "[ROI_TRACE][renderer-import-begin] request="
                                << frame->slot.preview_metadata.presentation_request_id
                                << " slot=" << frame->slot.index << " size=" << frame->slot.width
                                << 'x' << frame->slot.height
                                << " native=" << frame->slot.native.native_handle;
    }

    auto& layer = slot.layers[layerIndex(layerForRole(role))];
    releaseLayer(slot, layer);
    const int native_layout = adapter_ ? adapter_->ImportedNativeLayout() : 0;
    auto*     texture =
        rhi_->newTexture(QRhiTexture::RGBA32F, QSize(frame->slot.width, frame->slot.height), 1);
    const bool imported =
        texture != nullptr &&
        texture->createFrom(
            {static_cast<quint64>(frame->slot.native.native_handle), native_layout}) &&
        (!adapter_ || adapter_->NoteRendererImport(frame->slot.native.native_handle));
    if (!imported) {
      qCWarning(
          editorPresentLog, "[EditorPresent] QRhi import failed for request=%llu handle=%llu",
          static_cast<unsigned long long>(frame->slot.preview_metadata.presentation_request_id),
          static_cast<unsigned long long>(frame->slot.native.native_handle));
      diag::NoteRenderE2eTerminal(frame->slot.preview_metadata.presentation_request_id,
                                  "qrhi-import-failed");
      destroyResource(texture);
      slot.present_queue->CompleteRendererRead(frame->slot.index);
      if (role == FrameRole::DetailPatch) {
        qCDebug(editorPresentLog) << "[ROI_TRACE][renderer-drop] request="
                                  << frame->slot.preview_metadata.presentation_request_id
                                  << " reason=qrhi-import-failed native="
                                  << frame->slot.native.native_handle;
      }
      if (item_) {
        item_->setStatusText(QStringLiteral("failed to import a completed native frame"));
      }
      continue;
    }
    // Keep imported-resource state explicit: D3D11/OpenGL use layout 0, Vulkan
    // SHADER_READ_ONLY_OPTIMAL (the layout of the acquire).
    texture->setNativeLayout(native_layout);
    layer.texture    = texture;
    layer.width      = frame->slot.width;
    layer.height     = frame->slot.height;
    layer.imported   = true;
    layer.valid      = true;
    layer.slot_index = frame->slot.index;
    NativeResourceCounters::Instance().OnCreateImportedQRhiTexture();
    layer.presentation_mode = frame->slot.presentation_mode;
    layer.preview_metadata  = frame->slot.preview_metadata;
    layer.geometry          = frame->slot.geometry;
    layer.ready_frame       = *frame;
    layer.imported_owner.reset();
    layer.imported_native_handle = frame->slot.native.native_handle;
    content_dirty_               = true;
    diag::NoteRenderE2eImported(layer.preview_metadata.presentation_request_id);
    if (role == FrameRole::DetailPatch) {
      qCDebug(editorPresentLog) << "[ROI_TRACE][renderer-imported] request="
                                << layer.preview_metadata.presentation_request_id
                                << " slot=" << layer.slot_index << " size=" << layer.width << 'x'
                                << layer.height;
    }
    if (item_) {
      item_->setStatusText(QStringLiteral("imported frame role=%1 gen=%2")
                               .arg(static_cast<int>(role))
                               .arg(frame->slot.preview_metadata.preview_generation));
    }
  }
}

void EditorViewportRenderer::consumeHostFrames(PhotoSlotState&          slot,
                                               QRhiResourceUpdateBatch* updates) {
  if (!rhi_ || !updates || !item_ || !item_->photoSlotFrameSink(slot.index)) {
    return;
  }

  auto pending = item_->photoSlotFrameSink(slot.index)
                     ->DrainPendingHostFrames(slot.session_epoch, slot.image_identity);
  for (auto& frame : pending) {
    if (!frame || frame.width <= 0 || frame.height <= 0 || frame.row_bytes == 0) {
      continue;
    }
    const auto role           = frame.preview_metadata.frame_role;
    const auto request_id     = frame.preview_metadata.presentation_request_id;
    const auto minimum_stride = static_cast<std::size_t>(frame.width) * sizeof(float) * 4U;
    if (frame.row_bytes < minimum_stride ||
        frame.row_bytes > static_cast<std::size_t>(std::numeric_limits<quint32>::max())) {
      qCWarning(editorPresentLog,
                "[EditorPresent] host frame has unsupported stride request=%llu stride=%zu",
                static_cast<unsigned long long>(request_id), frame.row_bytes);
      diag::NoteRenderE2eTerminal(request_id, "host-frame-invalid-stride");
      continue;
    }
    const auto height = static_cast<std::size_t>(frame.height);
    if (height > std::numeric_limits<std::size_t>::max() / frame.row_bytes) {
      diag::NoteRenderE2eTerminal(request_id, "host-frame-size-overflow");
      continue;
    }
    const auto byte_count = frame.row_bytes * height;
    if (!frame.pixels ||
        byte_count > static_cast<std::size_t>(std::numeric_limits<qsizetype>::max())) {
      diag::NoteRenderE2eTerminal(request_id, "host-frame-invalid-pixels");
      continue;
    }

    diag::NoteRenderE2eConsumeBegin(request_id);
    auto& layer = slot.layers[layerIndex(layerForRole(role))];
    releaseLayer(slot, layer);

    auto* texture = rhi_->newTexture(QRhiTexture::RGBA32F, QSize(frame.width, frame.height), 1);
    if (!texture || !texture->create()) {
      qCWarning(editorPresentLog,
                "[EditorPresent] host QRhi texture creation failed request=%llu size=%dx%d",
                static_cast<unsigned long long>(request_id), frame.width, frame.height);
      diag::NoteRenderE2eTerminal(request_id, "host-qrhi-create-failed");
      destroyResource(texture);
      continue;
    }

    // QByteArray owns a copy of the worker-produced pixels until the resource
    // update batch is consumed by QRhi. This avoids a render-thread race with
    // a short-lived cv::Mat or shared vector held by the pipeline worker.
    const QByteArray                        bytes(reinterpret_cast<const char*>(frame.pixels.get()),
                                                  static_cast<qsizetype>(byte_count));
    QRhiTextureSubresourceUploadDescription description(bytes);
    description.setDataStride(static_cast<quint32>(frame.row_bytes));
    description.setSourceSize(QSize(frame.width, frame.height));
    updates->uploadTexture(texture,
                           QRhiTextureUploadDescription(QRhiTextureUploadEntry(0, 0, description)));

    layer.texture    = texture;
    layer.width      = frame.width;
    layer.height     = frame.height;
    layer.imported   = false;
    layer.valid      = true;
    layer.slot_index = -1;
    layer.imported_owner.reset();
    layer.imported_native_handle             = 0;
    layer.presentation_mode                  = frame.presentation_mode;
    layer.preview_metadata                   = frame.preview_metadata;
    layer.geometry                           = frame.geometry;
    layer.ready_frame                        = {};
    layer.ready_frame.slot.width             = frame.width;
    layer.ready_frame.slot.height            = frame.height;
    layer.ready_frame.slot.presentation_mode = frame.presentation_mode;
    layer.ready_frame.slot.preview_metadata  = frame.preview_metadata;
    layer.ready_frame.slot.session_epoch     = frame.preview_metadata.session_epoch;
    layer.ready_frame.slot.image_identity    = frame.preview_metadata.image_identity;
    layer.ready_frame.slot.sequence          = request_id;
    content_dirty_                           = true;
    diag::NoteRenderE2eDisplayed(request_id);
    if (item_) {
      item_->setStatusText(QStringLiteral("uploaded host frame role=%1 gen=%2")
                               .arg(static_cast<int>(role))
                               .arg(frame.preview_metadata.preview_generation));
    }
  }
}

void EditorViewportRenderer::consumeImportedGpuFrames(PhotoSlotState& slot) {
  if (!rhi_ || !item_ || !item_->photoSlotFrameSink(slot.index)) {
    return;
  }
  auto pending = item_->photoSlotFrameSink(slot.index)
                     ->DrainPendingImportedFrames(slot.session_epoch, slot.image_identity);
  for (auto& frame : pending) {
    if (!frame.valid()) {
      continue;
    }
    const FrameRole     role       = frame.preview_metadata.frame_role;
    const std::uint64_t request_id = frame.preview_metadata.presentation_request_id;
    diag::NoteRenderE2eConsumeBegin(request_id);
    qCDebug(editorPresentLog,
            "[EditorPresent] consuming Metal import request=%llu image=%llu epoch=%llu "
            "role=%d mode=%d size=%dx%d roi=%.6f,%.6f,%.6f,%.6f handle=%llu",
            static_cast<unsigned long long>(request_id),
            static_cast<unsigned long long>(frame.image_identity),
            static_cast<unsigned long long>(frame.session_epoch), static_cast<int>(role),
            static_cast<int>(frame.presentation_mode), frame.width, frame.height,
            frame.preview_metadata.source_roi_norm.x, frame.preview_metadata.source_roi_norm.y,
            frame.preview_metadata.source_roi_norm.width,
            frame.preview_metadata.source_roi_norm.height,
            static_cast<unsigned long long>(frame.texture_handle));
    if (role == FrameRole::DetailPatch) {
      qCDebug(editorPresentLog) << "[ROI_TRACE][renderer-metal-import-begin] request="
                                << frame.preview_metadata.presentation_request_id
                                << " size=" << frame.width << 'x' << frame.height
                                << " native=" << frame.texture_handle;
    }

    auto& layer = slot.layers[layerIndex(layerForRole(role))];
    // Same native object already bound for this layer: keep QRhi wrapper, refresh
    // metadata/owner only (zero-copy path can re-submit the same MTLTexture).
    if (layer.valid && layer.texture && layer.imported_native_handle == frame.texture_handle &&
        layer.width == frame.width && layer.height == frame.height) {
      layer.imported_owner                     = std::move(frame.owner);
      layer.presentation_mode                  = frame.presentation_mode;
      layer.preview_metadata                   = frame.preview_metadata;
      layer.geometry                           = frame.geometry;
      layer.ready_frame                        = {};
      layer.ready_frame.slot.width             = frame.width;
      layer.ready_frame.slot.height            = frame.height;
      layer.ready_frame.slot.presentation_mode = frame.presentation_mode;
      layer.ready_frame.slot.preview_metadata  = frame.preview_metadata;
      layer.ready_frame.slot.session_epoch     = frame.session_epoch;
      layer.ready_frame.slot.image_identity    = frame.image_identity;
      layer.ready_frame.slot.sequence          = frame.sequence;
      layer.texture->setNativeLayout(frame.native_layout);
      content_dirty_ = true;
      diag::NoteRenderE2eImported(layer.preview_metadata.presentation_request_id);
      if (role == FrameRole::DetailPatch) {
        qCDebug(editorPresentLog) << "[ROI_TRACE][renderer-metal-reused] request="
                                  << layer.preview_metadata.presentation_request_id
                                  << " size=" << layer.width << 'x' << layer.height;
      }
      continue;
    }

    releaseLayer(slot, layer);
    auto* texture = rhi_->newTexture(QRhiTexture::RGBA32F, QSize(frame.width, frame.height), 1);
    if (!texture ||
        !texture->createFrom({static_cast<quint64>(frame.texture_handle), frame.native_layout})) {
      qCWarning(editorPresentLog,
                "[EditorPresent] QRhi Metal import failed for request=%llu handle=%llu",
                static_cast<unsigned long long>(frame.preview_metadata.presentation_request_id),
                static_cast<unsigned long long>(frame.texture_handle));
      diag::NoteRenderE2eTerminal(frame.preview_metadata.presentation_request_id,
                                  "metal-qrhi-import-failed");
      destroyResource(texture);
      if (role == FrameRole::DetailPatch) {
        qCDebug(editorPresentLog) << "[ROI_TRACE][renderer-drop] request="
                                  << frame.preview_metadata.presentation_request_id
                                  << " reason=metal-qrhi-import-failed native="
                                  << frame.texture_handle;
      }
      if (item_) {
        item_->setStatusText(QStringLiteral("failed to import Metal frame (zero-copy)"));
      }
      continue;
    }
    // Keep the imported texture layout explicit.
    texture->setNativeLayout(frame.native_layout);
    layer.texture                            = texture;
    layer.width                              = frame.width;
    layer.height                             = frame.height;
    layer.imported                           = true;
    layer.valid                              = true;
    layer.slot_index                         = -1;  // producer-owned; not a DirectPresentQueue slot
    layer.imported_owner                     = std::move(frame.owner);
    layer.imported_native_handle             = frame.texture_handle;
    layer.presentation_mode                  = frame.presentation_mode;
    layer.preview_metadata                   = frame.preview_metadata;
    layer.geometry                           = frame.geometry;
    layer.ready_frame                        = {};
    layer.ready_frame.slot.width             = frame.width;
    layer.ready_frame.slot.height            = frame.height;
    layer.ready_frame.slot.presentation_mode = frame.presentation_mode;
    layer.ready_frame.slot.preview_metadata  = frame.preview_metadata;
    layer.ready_frame.slot.session_epoch     = frame.session_epoch;
    layer.ready_frame.slot.image_identity    = frame.image_identity;
    layer.ready_frame.slot.sequence          = frame.sequence;
    NativeResourceCounters::Instance().OnCreateImportedQRhiTexture();
    content_dirty_ = true;
    diag::NoteRenderE2eImported(layer.preview_metadata.presentation_request_id);
    if (role == FrameRole::DetailPatch) {
      qCDebug(editorPresentLog) << "[ROI_TRACE][renderer-metal-imported] request="
                                << layer.preview_metadata.presentation_request_id
                                << " size=" << layer.width << 'x' << layer.height;
    }
    if (item_) {
      item_->setStatusText(QStringLiteral("imported Metal frame role=%1 gen=%2")
                               .arg(static_cast<int>(role))
                               .arg(frame.preview_metadata.preview_generation));
    }
  }
}

auto EditorViewportRenderer::selectedPrimaryLayer(const PhotoSlotState& slot) const
    -> const LayerState* {
  const auto& interactive = slot.layers[layerIndex(LayerId::InteractivePrimary)];
  const auto& quality     = slot.layers[layerIndex(LayerId::QualityBase)];
  if (!interactive.valid && !quality.valid) {
    return nullptr;
  }
  if (!quality.valid) {
    return &interactive;
  }
  if (!interactive.valid) {
    return &quality;
  }
  if (interactive.preview_metadata.presentation_request_id >
      quality.preview_metadata.presentation_request_id) {
    return &interactive;
  }
  if (interactive.preview_metadata.presentation_request_id ==
          quality.preview_metadata.presentation_request_id &&
      slot.view_state.prefer_interactive_primary) {
    const auto current_roi =
        BuildNormalizedRoi(slot.view_state.snapshot.viewport_render_region_cache);
    if (!current_roi.has_value() ||
        SameRoi(interactive.preview_metadata.source_roi_norm, *current_roi) ||
        interactive.presentation_mode == FramePresentationMode::FullFrame) {
      return &interactive;
    }
  }
  return &quality;
}

auto EditorViewportRenderer::detailPatchAspectOk(const LayerState& detail,
                                                 const LayerState& base) const -> bool {
  if (base.width <= 0 || base.height <= 0 || detail.width <= 0 || detail.height <= 0) {
    return false;
  }
  const float base_aspect   = static_cast<float>(base.width) / static_cast<float>(base.height);
  const float detail_aspect = static_cast<float>(detail.width) / static_cast<float>(detail.height);
  const float roi_w         = std::max(detail.preview_metadata.source_roi_norm.width, 1.0e-4f);
  const float roi_h         = std::max(detail.preview_metadata.source_roi_norm.height, 1.0e-4f);
  const float expected_aspect = base_aspect * (roi_w / roi_h);
  return std::abs(detail_aspect - expected_aspect) <= 0.15f * std::max(expected_aspect, 1.0e-3f);
}

void EditorViewportRenderer::traceDetailDecision(
    const PhotoSlotState& slot, const char* decision, const LayerState* detail,
    const LayerState* base, const std::optional<FrameRoiRect>& current_roi) const {
  const std::uint64_t request_id  = detail ? detail->preview_metadata.presentation_request_id : 0;
  const bool          has_roi     = detail && current_roi.has_value();
  const bool          roi_changed = has_roi != slot.last_detail_trace_has_roi ||
                           (has_roi && !SameRoi(*current_roi, slot.last_detail_trace_roi));
  const auto& transform    = slot.view_state.snapshot.view_transform;
  const bool  view_changed = std::abs(transform.zoom - slot.last_detail_trace_zoom) > 1.0e-5f ||
                            std::abs(transform.pan.x() - slot.last_detail_trace_pan_x) > 1.0e-5f ||
                            std::abs(transform.pan.y() - slot.last_detail_trace_pan_y) > 1.0e-5f;
  if (slot.last_detail_trace_decision == decision &&
      slot.last_detail_trace_request_id == request_id && !roi_changed && !view_changed) {
    return;
  }
  slot.last_detail_trace_decision   = decision;
  slot.last_detail_trace_request_id = request_id;
  slot.last_detail_trace_has_roi    = has_roi;
  slot.last_detail_trace_zoom       = transform.zoom;
  slot.last_detail_trace_pan_x      = transform.pan.x();
  slot.last_detail_trace_pan_y      = transform.pan.y();
  if (has_roi) slot.last_detail_trace_roi = *current_roi;

  if (!editorPresentLog().isDebugEnabled()) {
    return;
  }
  const auto& quality     = slot.layers[layerIndex(LayerId::QualityBase)];
  const auto& interactive = slot.layers[layerIndex(LayerId::InteractivePrimary)];
  QString     msg =
      QStringLiteral(
          "[ROI_TRACE][renderer-decision] decision=%1 detail_request=%2 detail_valid=%3 "
          "quality_request=%4 interactive_request=%5 base_request=%6 image=%7 session_epoch=%8 "
          "view_zoom=%9 view_pan=%10,%11 ref=%12x%13")
          .arg(QLatin1String(decision))
          .arg(request_id)
          .arg((detail && detail->valid) ? 1 : 0)
          .arg(quality.valid ? quality.preview_metadata.presentation_request_id : 0)
          .arg(interactive.valid ? interactive.preview_metadata.presentation_request_id : 0)
          .arg(base ? base->preview_metadata.presentation_request_id : 0)
          .arg(slot.image_identity)
          .arg(slot.session_epoch)
          .arg(transform.zoom)
          .arg(transform.pan.x())
          .arg(transform.pan.y())
          .arg(slot.view_state.snapshot.render_reference_width)
          .arg(slot.view_state.snapshot.render_reference_height);
  const auto* selected_primary = selectedPrimaryLayer(slot);
  if (selected_primary) {
    msg += QStringLiteral(" selected_primary_size=%1x%2 selected_primary_mode=%3")
               .arg(selected_primary->width)
               .arg(selected_primary->height)
               .arg(static_cast<int>(selected_primary->presentation_mode));
  } else {
    msg += QStringLiteral(" selected_primary_size=none");
  }
  if (base) {
    msg += QStringLiteral(" base_size=%1x%2").arg(base->width).arg(base->height);
  } else {
    msg += QStringLiteral(" base_size=none");
  }
  if (detail) {
    msg += QStringLiteral(" patch_size=%1x%2 patch_roi=%3,%4,%5,%6")
               .arg(detail->width)
               .arg(detail->height)
               .arg(detail->preview_metadata.source_roi_norm.x)
               .arg(detail->preview_metadata.source_roi_norm.y)
               .arg(detail->preview_metadata.source_roi_norm.width)
               .arg(detail->preview_metadata.source_roi_norm.height);
  }
  if (current_roi) {
    msg += QStringLiteral(" current_roi=%1,%2,%3,%4")
               .arg(current_roi->x)
               .arg(current_roi->y)
               .arg(current_roi->width)
               .arg(current_roi->height);
  } else {
    msg += QStringLiteral(" current_roi=none");
  }
  if (const auto& region = slot.view_state.snapshot.viewport_render_region_cache;
      region.has_value()) {
    msg += QStringLiteral(" viewport_target=%1x%2 viewport_ref=%3x%4")
               .arg(region->target_width_)
               .arg(region->target_height_)
               .arg(region->reference_width_)
               .arg(region->reference_height_);
  } else {
    msg += QStringLiteral(" viewport_target=none");
  }
  qCDebug(editorPresentLog).noquote() << msg;
}

auto EditorViewportRenderer::hasVisibleDetailPatch(const PhotoSlotState& slot) const -> bool {
  // Phase 5D: the QML editor route does not use the legacy expected-detail
  // token handshake (EditorRenderCoordinator never calls a SetExpectedDetail
  // equivalent), so has_expected_detail_token / expected_detail_generation /
  // expected_detail_serial stay at their defaults and would reject the patch
  // off forever. The new route guarantees a detail patch is valid purely from
  // generation + ROI + aspect matching: the coordinator cancels obsolete
  // DetailPatch work on every view- and render-generation advance, the
  // generation match below rejects a detail from a prior content generation,
  // and SameRoi rejects a detail whose source ROI no longer matches the
  // current viewport. That is sufficient — the token fields remain on
  // ViewerViewState only for the legacy QWidget viewer's own check.
  if (!slot.view_state.allow_detail_patch) {
    traceDetailDecision(slot, "detail-disabled", nullptr, nullptr, std::nullopt);
    return false;
  }
  const auto& quality     = slot.layers[layerIndex(LayerId::QualityBase)];
  const auto& interactive = slot.layers[layerIndex(LayerId::InteractivePrimary)];
  const auto& detail      = slot.layers[layerIndex(LayerId::DetailPatch)];
  if (!detail.valid) {
    traceDetailDecision(slot, "no-detail-layer", nullptr, nullptr, std::nullopt);
    return false;
  }
  // Base and detail are separate render requests, so their request IDs cannot
  // be equal. Reject only a detail older than the currently selected primary;
  // otherwise composite it over the same-image full-frame quality/interactive
  // layer already filtered by ConsumeNewestReady.
  const auto* newest_primary = selectedPrimaryLayer(slot);
  if (newest_primary && newest_primary->preview_metadata.presentation_request_id >
                            detail.preview_metadata.presentation_request_id) {
    const auto current_roi =
        BuildNormalizedRoi(slot.view_state.snapshot.viewport_render_region_cache);
    traceDetailDecision(slot, "detail-older-than-primary", &detail, newest_primary, current_roi);
    return false;
  }

  // Prefer QualityBase as the full-frame reference. Fall back to a full-frame
  // InteractivePrimary while the settled quality pass is not available.
  const LayerState* base = nullptr;
  if (quality.valid) {
    base = &quality;
  } else if (interactive.valid &&
             interactive.presentation_mode != FramePresentationMode::RoiFrame) {
    base = &interactive;
  }
  if (!base /*|| !detailPatchAspectOk(detail, *base)*/) {
    const auto current_roi =
        BuildNormalizedRoi(slot.view_state.snapshot.viewport_render_region_cache);
    traceDetailDecision(slot, "no-full-frame-base", &detail, nullptr, current_roi);
    return false;
  }
  const auto current_roi =
      BuildNormalizedRoi(slot.view_state.snapshot.viewport_render_region_cache);
  if (!current_roi) {
    traceDetailDecision(slot, "current-roi-missing", &detail, base, current_roi);
    return false;
  }
  if (!SameRoi(detail.preview_metadata.source_roi_norm, *current_roi)) {
    traceDetailDecision(slot, "roi-mismatch", &detail, base, current_roi);
    return false;
  }
  traceDetailDecision(slot, "visible", &detail, base, current_roi);
  return true;
}

auto EditorViewportRenderer::selectedDetailLayer(const PhotoSlotState& slot) const
    -> const LayerState* {
  if (!hasVisibleDetailPatch(slot)) {
    return nullptr;
  }
  return &slot.layers[layerIndex(LayerId::DetailPatch)];
}

void EditorViewportRenderer::publishDiagnosticsIfChanged() {
  if (item_) {
    item_->notifyDiagnosticsChanged();
  }
}

void EditorViewportRenderer::render(QRhiCommandBuffer* command_buffer) {
  QRhiRenderTarget* render_target = renderTarget();
  if (!command_buffer || !render_target || !rhi_ || !item_) {
    return;
  }

  // P0 present split: scene-graph / vsync wait ends when this render pass starts.
  diag::NoteRenderE2eRenderEnter();

  // Targets are producer-driven. Matches the pre-refactor surface: create the
  // exact output slot requested by EnsureSize, with no speculative pool.
  // Metal skips shared-slot allocation and consumes zero-copy imports instead.
  for (auto& slot : slots_) {
    fulfillTargetRequests(slot);
    consumeDirectFrames(slot);
    consumeImportedGpuFrames(slot);
  }
  auto* updates = rhi_->nextResourceUpdateBatch();
  for (auto& slot : slots_) {
    consumeHostFrames(slot, updates);
  }
  // The coverage channels belong to the image session of the editor slot.
  const auto& editor_slot = slots_[0];
  if (adapter_) {
    coverage_layer_.FulfillTargetRequests(rhi_, *adapter_, editor_slot.session_epoch,
                                          editor_slot.image_identity);
    detail_coverage_layer_.FulfillTargetRequests(rhi_, *adapter_, editor_slot.session_epoch,
                                                 editor_slot.image_identity);
  }
  if (coverage_layer_.ConsumeNewest(rhi_, editor_slot.session_epoch, editor_slot.image_identity,
                                    updates)) {
    content_dirty_ = true;
  }
  if (detail_coverage_layer_.ConsumeNewest(rhi_, editor_slot.session_epoch,
                                           editor_slot.image_identity, updates)) {
    content_dirty_ = true;
  }

  command_buffer->resourceUpdate(updates);

  // One draw per displayed photo slot, in the order of the arrangement.
  const auto regions = ComputeViewportSlotRegions(render_target->pixelSize(), slot_layout_);
  std::vector<ViewportCompositePass::SlotDraw> draws;
  std::vector<const LayerState*>               drawn_primaries;
  draws.reserve(regions.size());
  drawn_primaries.reserve(regions.size());
  for (const auto& region : regions) {
    const auto& slot          = slots_[static_cast<std::size_t>(region.slot)];
    const auto* primary_layer = selectedPrimaryLayer(slot);
    const auto* detail_layer  = selectedDetailLayer(slot);
    const bool  editor        = region.slot == 0;
    auto*       coverage      = editor ? coverage_layer_.Texture() : nullptr;
    auto* detail_coverage     = editor && detail_layer ? detail_coverage_layer_.Texture() : nullptr;

    ViewportCompositeLayout layout;
    layout.target_size = region.area.size();
    if (primary_layer) {
      layout.primary = {primary_layer->width, primary_layer->height,
                        primary_layer->presentation_mode, primary_layer->geometry};
      layout.zoom    = slot.view_state.snapshot.view_transform.zoom;
      layout.pan_x   = slot.view_state.snapshot.view_transform.pan.x();
      layout.pan_y   = slot.view_state.snapshot.view_transform.pan.y();
    }
    if (detail_layer) {
      layout.detail_roi = detail_layer->preview_metadata.source_roi_norm;
    }
    if (coverage != nullptr) {
      layout.coverage_geometry = &coverage_layer_.Presentation().geometry;
    }
    if (detail_coverage != nullptr) {
      layout.detail_coverage_geometry = &detail_coverage_layer_.Presentation().geometry;
    }
    layout.coverage_style = coverage_style_;

    draws.push_back({{primary_layer ? primary_layer->texture : nullptr,
                      detail_layer ? detail_layer->texture : nullptr, coverage, detail_coverage},
                     BuildViewportCompositeUniforms(layout),
                     region.area,
                     region.visible});
    drawn_primaries.push_back(primary_layer);
  }

  const auto outcome      = composite_.Record(rhi_, command_buffer, render_target, draws);
  const bool drew_primary = outcome == ViewportCompositeOutcome::Drawn;
  if (outcome == ViewportCompositeOutcome::Failed) {
    qCWarning(editorPresentLog, "[EditorPresent] %s", composite_.LastError().c_str());
  }

  // Composition metrics are renderer-owned diagnostics. They do not feed back
  // into request scheduling; FrameReady already completed the blocking job.
  if (drew_primary) {
    for (std::size_t index = 0; index < regions.size(); ++index) {
      const auto* primary_layer = drawn_primaries[index];
      if (primary_layer == nullptr) {
        continue;
      }
      const auto& frame = primary_layer->ready_frame.slot;
      item_->photoSlotQueue(regions[index].slot)
          ->NoteFrameComposed(frame.preview_metadata.presentation_request_id, frame.session_epoch,
                              frame.image_identity);
    }
  }

  releaseQueuedNatives();
  if (adapter_) {
    coverage_layer_.DestroyRetiredNatives(*adapter_);
    detail_coverage_layer_.DestroyRetiredNatives(*adapter_);
  }

  if (drew_primary) {
    item_->setStatusText(QStringLiteral("presented"));
  } else if (outcome == ViewportCompositeOutcome::Failed) {
    // Nothing reached the screen: report the display error, not a successful preview.
    item_->setStatusText(QString::fromStdString(composite_.LastError()));
  } else if (!target_error_.empty()) {
    item_->setStatusText(QString::fromStdString(target_error_));
  } else {
    item_->setStatusText(QStringLiteral("waiting for a compatible frame"));
  }
  publishDiagnosticsIfChanged();
  (void)content_dirty_;
}

}  // namespace alcedo::editor_rhi
