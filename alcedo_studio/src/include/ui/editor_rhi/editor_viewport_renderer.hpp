//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QtGui/rhi/qrhi.h>

#include <QMetaObject>
#include <QQuickRhiItem>
#include <QQuickWindow>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "edit/geometry/resolved_render_geometry.hpp"
#include "ui/edit_viewer/frame_sink.hpp"
#include "ui/editor_rhi/direct_present_queue.hpp"
#include "ui/editor_rhi/editor_backend.hpp"
#include "ui/editor_rhi/lease_target_adapters.hpp"
#include "ui/editor_rhi/viewport_composite_pass.hpp"
#include "ui/editor_rhi/viewport_mask_coverage_layer.hpp"
#include "ui/editor_rhi/viewport_photo_slots.hpp"
#include "ui/viewer/viewer_view_state.hpp"

namespace alcedo::editor_rhi {

class EditorViewportItem;

// Scene-graph render-thread half of the production viewport. Owns QRhi wrappers
// and native target adapters. The fixed four-slot DirectPresentQueue of each photo slot is shared
// with the producer (the DirectFrameSink of the slot) and holds ownership state only.
class EditorViewportRenderer final : public QQuickRhiItemRenderer {
 public:
  EditorViewportRenderer();
  ~EditorViewportRenderer() override;


 protected:
  void initialize(QRhiCommandBuffer* command_buffer) override;
  void synchronize(QQuickRhiItem* item) override;
  void render(QRhiCommandBuffer* command_buffer) override;

 public:
  enum class LayerId : std::uint8_t {
    InteractivePrimary = 0,
    QualityBase,
    DetailPatch,
  };

  struct LayerState {
    QRhiTexture*                   texture    = nullptr;
    int                            width      = 0;
    int                            height     = 0;
    bool                           imported   = false;
    bool                           valid      = false;
    int                            slot_index = -1;
    // Keeps Metal (or other producer-owned) textures alive until QRhi release.
    std::shared_ptr<const void>    imported_owner{};
    std::uintptr_t                 imported_native_handle = 0;
    FramePresentationMode          presentation_mode      = FramePresentationMode::FullFrame;
    FramePreviewMetadata           preview_metadata{};
    // ResolveRenderGeometry result of the frame; maps coverage to this layer (SM8.6).
    ResolvedRenderGeometry         geometry{};
    DirectPresentQueue::ReadyFrame ready_frame{};
  };

  /// The render-thread state of one photo slot of the item (#1326 step 2): its queue, its
  /// displayed layers and their native targets, and the session and view state of the slot.
  struct PhotoSlotState {
    int                                 index = 0;
    std::shared_ptr<DirectPresentQueue> present_queue;
    std::array<LayerState, 3>           layers{};
    // Maps adapter_cookie (native_handle) -> last WritableTargetLease for destroy.
    std::vector<WritableTargetLease>    owned_natives;
    ViewerViewState                     view_state{};
    std::uint64_t                       target_generation = 0;
    std::uint64_t                       session_epoch     = 0;
    std::uint64_t                       image_identity    = 0;
    // ROI tracing is transition-based so a rejected patch does not print
    // once per scene-graph frame and create a second performance problem.
    mutable std::string                 last_detail_trace_decision;
    mutable std::uint64_t               last_detail_trace_request_id = 0;
    mutable bool                        last_detail_trace_has_roi    = false;
    mutable FrameRoiRect                last_detail_trace_roi{};
    mutable float                       last_detail_trace_zoom  = 0.0f;
    mutable float                       last_detail_trace_pan_x = 0.0f;
    mutable float                       last_detail_trace_pan_y = 0.0f;
  };

 private:
  [[nodiscard]] auto layerIndex(LayerId layer) const -> std::size_t {
    return static_cast<std::size_t>(layer);
  }
  [[nodiscard]] auto layerForRole(FrameRole role) const -> LayerId;
  void               destroyResource(QRhiTexture*& resource);
  void               releaseLayer(PhotoSlotState& slot, LayerState& layer);
  void               releaseSlotLayers(PhotoSlotState& slot);
  void               releaseResources();
  void               releaseQueuedNatives(PhotoSlotState& slot);
  void               releaseQueuedNatives();
  /// Connects QQuickWindow::afterFrameEnd of @p window to the adapter (Vulkan frame signal).
  void               connectFrameEnd(QQuickWindow* window);
  void               fulfillTargetRequests(PhotoSlotState& slot);
  void               consumeDirectFrames(PhotoSlotState& slot);
  void               consumeHostFrames(PhotoSlotState& slot, QRhiResourceUpdateBatch* updates);
  void               consumeImportedGpuFrames(PhotoSlotState& slot);
  [[nodiscard]] auto selectedPrimaryLayer(const PhotoSlotState& slot) const -> const LayerState*;
  [[nodiscard]] auto selectedDetailLayer(const PhotoSlotState& slot) const -> const LayerState*;
  [[nodiscard]] auto hasVisibleDetailPatch(const PhotoSlotState& slot) const -> bool;
  // base: QualityBase preferred, else full-frame InteractivePrimary.
  [[nodiscard]] auto detailPatchAspectOk(const LayerState& detail, const LayerState& base) const
      -> bool;
  void traceDetailDecision(const PhotoSlotState& slot, const char* decision,
                           const LayerState* detail, const LayerState* base,
                           const std::optional<FrameRoiRect>& current_roi) const;
  void publishDiagnosticsIfChanged();

  EditorViewportItem*                  item_ = nullptr;
  std::array<PhotoSlotState, kViewportPhotoSlotCount> slots_{};
  // Copied from EditorViewportItem::photoSlotLayout in synchronize().
  ViewportSlotLayout                   slot_layout_{};
  // Coverage presentation channel (SM8.5) of slot 0: the viewport coverage input of the
  // composite. Its frames never enter the photo layers.
  std::shared_ptr<DirectPresentQueue>                   coverage_queue_;
  ViewportMaskCoverageLayer                             coverage_layer_;
  // Coverage of the detail ROI render (Mask ranges D10), composited inside the DetailPatch ROI.
  std::shared_ptr<DirectPresentQueue>                   detail_coverage_queue_;
  ViewportMaskCoverageLayer                             detail_coverage_layer_;
  // The one display composite (SM8.6): photo base/detail selection and the coverage tint.
  ViewportCompositePass                                 composite_;
  // Copied from EditorViewportItem::maskCoverageStyle in synchronize().
  MaskCoverageDisplayStyle                              coverage_style_{};
  std::unique_ptr<ILeaseTargetAdapter> adapter_;
  // afterFrameEnd of the window of the item (render thread, direct): the adapter counts the
  // submitted QRhi frames (VulkanLeaseAdapter::NoteRendererFrameSubmitted).
  QMetaObject::Connection                               frame_end_connection_;
  QQuickWindow*                                         frame_end_window_ = nullptr;
  EditorBackend                        backend_                  = EditorBackend::Cuda;
  QRhi*                                rhi_                      = nullptr;
  bool                                 content_dirty_            = false;
  std::string                          target_error_;
};

}  // namespace alcedo::editor_rhi
