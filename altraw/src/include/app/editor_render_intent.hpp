//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "app/editor_session_request_ids.hpp"
#include "edit/frame_presentation_types.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/runtime/curve_input_histogram.hpp"
#include "edit/runtime/mask_coverage_probe.hpp"
#include "edit/runtime/pipeline_point_sample.hpp"
#include "edit/runtime/render_progress.hpp"
#include "type/type.hpp"

namespace altraw {

/// Why the editor requested a pipeline render. Maps to coordinator policy
/// (priority, quality ladder / fixed slots), not to QML control identity.
enum class EditorRenderReason : std::uint8_t {
  InitialFrame = 0,
  InteractiveAdjustment,
  SettledAdjustment,
  ZoomPan,
  Resize,
  DetailRefresh,
  UndoRedo,
  ImageSwitch,
  Retry,
  // Geometry (crop rect / rotation) changes the rendered content, not just the
  // view transform. Distinct from ZoomPan so the coordinator can decide a new
  // InteractivePrimary render instead of reusing the current full frame.
  CropRotate,
  // A newly selected scope needs a fresh final-display frame and the scope tap
  // holds none: one interactive frame of the whole photograph (#1596).
  ScopeRefresh,
  GraphTopologyChanged,
  SettledMaskEdit,
  // Same-image Version checkout / root / branch: one Quality rebuild of the
  // live DAG. Distinct from InitialFrame so the session stays Interactive.
  VersionDocumentChanged,
  // Typed Paste replaced transferable Grades, Masks, and DRT/Post on a new
  // root-relative Version. Quality rebuild of the live DAG.
  PastedPipelineDocument,
  // An external resource of the current document changed without a document edit: a
  // referenced LUT file was updated, went missing, or became available again. Quality
  // rebuild of the live DAG; result validity finds the affected Grades. No history change.
  ResourceChanged,
  // The editor comparison closed. One Quality render of the current document with the current
  // view reconciles the downstream runtime state; no history change.
  ComparisonClosed,
  // The Mask coverage probe of the editor changed (Mask ranges D9): one Quality render presents
  // the coverage of the newly probed Mask. The photo pixels do not change; no history change.
  MaskCoverageProbeChanged,
  // A consumer asked for the curve input histogram of a Color Grade (issue #888): one Quality
  // render of the whole frame counts it. The photo pixels do not change; no history change.
  CurveInputHistogramRequested,
  // A consumer asked for a pipeline point sample (eyedropper, issue #1457): one Quality render of
  // the whole frame samples it. The photo pixels do not change; no history change.
  PipelinePointSampleRequested,
  // The editor comparison opened, its sources changed, or it renders its pair again after a
  // failure (#1326 step 3): one Quality render of both documents of the pair into their photo
  // slots. No history change.
  ComparisonSourcesChanged,
};

enum class EditorRenderQuality : std::uint8_t {
  Interactive = 0,
  Quality,
  Detail,
};

/// Higher value is scheduled sooner among pending work.
enum class EditorRenderPriority : std::uint8_t {
  Low = 0,
  Normal,
  High,
};

enum class EditorRenderResultKind : std::uint8_t {
  RequestAccepted = 0,
  RenderStarted,
  // The blocking pipeline call finished and the sink published a Ready frame.
  // Qt Quick composition is deliberately outside the request scheduler.
  FrameReady,
  Replaced,
  Cancelled,
  Failed,
  // The coordinator accepted the view change but did not schedule a pipeline
  // task: the existing full frame is reused (renderer re-samples via the
  // item-to-renderer synchronize() path).
  Reused,
  // The pipeline rendered the frame, but the presentation sink refused it
  // because the viewport is suspended (window minimized or hidden). Not an
  // error: the session renders the current state again when presentation
  // resumes.
  PresentationSuspended,
};

/// Opaque presentation-sink identity. The coordinator never owns the sink; the
/// session service resolves it and stamps the identity on each intent.
using PresentationSinkId = std::uint64_t;

/// One document of a comparison frame: what renders, and the presentation target it goes to.
struct EditorComparisonFrameDocument {
  /// Immutable comparison side (EditorComparisonInput::snapshot) of the held image.
  std::shared_ptr<const PipelineGraphSnapshot> snapshot;
  /// The photo slot target of the side: A presents to the editor target (slot 0), B to the
  /// comparison target (slot 1).
  PresentationSinkId                           target = 0;
  /// Render region of a detail frame of the target, frozen at submit; none for a full frame.
  std::optional<ViewportRenderRegion>          view_region;
};

/**
 * @brief The two documents of the open comparison that one render presents (#1326 step 3).
 *
 * A render intent that carries it renders A and then B, each into its own target, as one job on
 * the editor executor, so the two photo slots always show the same view. The coordinator handles
 * the intent as one request: A and B never replace or cancel each other.
 */
struct EditorComparisonFrame {
  /// The pair generation of the comparison service (EditorComparisonState::pair_id).
  std::uint64_t                                pair_id = 0;
  /// A, then B.
  std::array<EditorComparisonFrameDocument, 2> documents{};
};

/// Cancellation token shared by intent producers and the coordinator. Setting
/// `cancelled` to true rejects or aborts the matching request generation.
struct EditorRenderCancellationToken {
  std::atomic<bool> cancelled{false};

  void Cancel() { cancelled.store(true, std::memory_order_release); }
  [[nodiscard]] auto IsCancelled() const -> bool {
    return cancelled.load(std::memory_order_acquire);
  }
};

/// Render intent accepted only by EditorRenderCoordinator.
///
/// Producers fill defaults before Submit. After Submit accepts the request the
/// coordinator does not mutate the stored intent.
struct EditorRenderIntent {
  sl_element_id_t                                element_id         = 0;
  image_id_t                                     image_id           = 0;
  std::uint64_t                                  operation_id       = 0;
  ImageLoadRequestId                             image_load_request_id{};
  EditorRenderReason                             reason = EditorRenderReason::InitialFrame;
  std::optional<ViewportRenderRegion>            view_region;
  int                                            requested_width  = 0;
  int                                            requested_height = 0;
  FrameRole                                      frame_role       = FrameRole::InteractivePrimary;
  EditorRenderQuality                            quality  = EditorRenderQuality::Interactive;
  EditorRenderPriority                           priority = EditorRenderPriority::Normal;
  std::shared_ptr<EditorRenderCancellationToken> cancellation;
  PresentationSinkId                             presentation_sink_id  = 0;
  // The presentation target of a detail region that is not the editor target (#1489), or 0.
  // The frame renders `view_region` of the working document and presents it to this target
  // only. The coordinator keeps one pending request for each such target, and the frame needs
  // no base frame of the editor target. `presentation_sink_id` stays the editor target.
  PresentationSinkId                             region_target         = 0;
  // Geometry-panel previews show the whole rotated source while the crop frame is
  // edited. The port maps this to DocumentGeometryUse::RotatedUncroppedSource; the
  // overlay maps the crop frame through the presented frame's geometry. The
  // document is not changed.
  bool                                           geometry_overlay_only = false;
  // The Mask whose coverage this frame also presents (Mask ranges D9). Presentation state: the
  // port hands it to the renderer with the coverage channel of the frame role; it is in no key.
  std::optional<MaskCoverageProbe>               mask_coverage_probe;
  // The Color Grade whose curve input this frame also counts, and the receiver of the counts
  // (issue #888). Presentation state in no key; only a render of the whole frame counts it.
  std::optional<CurveInputHistogramRequest>      curve_input_histogram;
  // The point that this frame also samples, and the receiver of the sample (issue #1457).
  // Presentation state in no key; only a render of the whole frame samples it.
  std::optional<PipelinePointSampleRequest>      pipeline_point_sample;
  // Whether the render presents its photo frame. False only for a render whose reason is
  // PipelinePointSampleRequested (issue #1457): its full frame is newer than the Detail patch of
  // a zoomed view and would hide that sharper patch until the next view change. The coordinator
  // sets it again when such an intent replaces an intent that presents.
  bool                                           present_frame = true;
  // Receives the steps of the render when it reads the RAW file or runs the AI Denoise model
  // (AI Denoise plan, DN14). Presentation state in no key; called on the render worker.
  RenderProgressCallback                         render_progress;
  // While a comparison is open, every frame renders its pair (#1326 step 3): the documents of A
  // and B and their targets, in place of the working document and `presentation_sink_id`. It
  // carries no Mask coverage probe, no curve input histogram, and no pipeline point sample.
  std::shared_ptr<const EditorComparisonFrame>   comparison_frame;
};

struct EditorRenderRequest {
  std::uint64_t      request_id = 0;
  EditorRenderIntent intent{};
};

struct EditorRenderResult {
  EditorRenderResultKind kind       = EditorRenderResultKind::RequestAccepted;
  std::uint64_t          request_id = 0;
  EditorRenderIntent     intent{};
  std::string            message;
};

[[nodiscard]] inline auto FrameRoleForQuality(EditorRenderQuality quality) -> FrameRole {
  switch (quality) {
    case EditorRenderQuality::Interactive:
      return FrameRole::InteractivePrimary;
    case EditorRenderQuality::Quality:
      return FrameRole::QualityBase;
    case EditorRenderQuality::Detail:
      return FrameRole::DetailPatch;
  }
  return FrameRole::InteractivePrimary;
}

[[nodiscard]] inline auto DefaultPriorityForReason(EditorRenderReason reason)
    -> EditorRenderPriority {
  switch (reason) {
    case EditorRenderReason::InitialFrame:
    case EditorRenderReason::ImageSwitch:
    case EditorRenderReason::Retry:
      return EditorRenderPriority::High;
    case EditorRenderReason::InteractiveAdjustment:
    case EditorRenderReason::ZoomPan:
    case EditorRenderReason::Resize:
      return EditorRenderPriority::Normal;
    case EditorRenderReason::SettledAdjustment:
    case EditorRenderReason::DetailRefresh:
    case EditorRenderReason::UndoRedo:
    case EditorRenderReason::CropRotate:
    case EditorRenderReason::ScopeRefresh:
    case EditorRenderReason::GraphTopologyChanged:
    case EditorRenderReason::SettledMaskEdit:
    case EditorRenderReason::VersionDocumentChanged:
    case EditorRenderReason::PastedPipelineDocument:
    case EditorRenderReason::ResourceChanged:
    case EditorRenderReason::ComparisonClosed:
    case EditorRenderReason::MaskCoverageProbeChanged:
    case EditorRenderReason::CurveInputHistogramRequested:
    case EditorRenderReason::PipelinePointSampleRequested:
    case EditorRenderReason::ComparisonSourcesChanged:
      return EditorRenderPriority::Normal;
  }
  return EditorRenderPriority::Normal;
}

[[nodiscard]] inline auto DefaultQualityForReason(EditorRenderReason reason)
    -> EditorRenderQuality {
  switch (reason) {
    case EditorRenderReason::DetailRefresh:
      return EditorRenderQuality::Detail;
    case EditorRenderReason::SettledAdjustment:
    case EditorRenderReason::UndoRedo:
    case EditorRenderReason::GraphTopologyChanged:
    case EditorRenderReason::SettledMaskEdit:
    case EditorRenderReason::VersionDocumentChanged:
    case EditorRenderReason::PastedPipelineDocument:
    case EditorRenderReason::ResourceChanged:
    case EditorRenderReason::ComparisonClosed:
    case EditorRenderReason::MaskCoverageProbeChanged:
    case EditorRenderReason::CurveInputHistogramRequested:
    case EditorRenderReason::PipelinePointSampleRequested:
    case EditorRenderReason::ComparisonSourcesChanged:
      return EditorRenderQuality::Quality;
    case EditorRenderReason::InitialFrame:
    case EditorRenderReason::InteractiveAdjustment:
    case EditorRenderReason::ZoomPan:
    case EditorRenderReason::Resize:
    case EditorRenderReason::ImageSwitch:
    case EditorRenderReason::Retry:
    case EditorRenderReason::CropRotate:
    case EditorRenderReason::ScopeRefresh:
      return EditorRenderQuality::Interactive;
  }
  return EditorRenderQuality::Interactive;
}

/// A pure view-transform change (zoom/pan/resize) reuses the current
/// full frame — the renderer re-samples it through synchronize(). The
/// coordinator drops these intents without scheduling a pipeline task. Only
/// content-changing or detail-refresh reasons produce a render.
[[nodiscard]] inline auto ReasonReusesCurrentFrame(EditorRenderReason reason) -> bool {
  return reason == EditorRenderReason::ZoomPan || reason == EditorRenderReason::Resize;
}

/// Scope reads image content, so view-only re-sampling and view-dependent ROI
/// refreshes retain the last content frame instead of replacing the scope input.
[[nodiscard]] inline auto ScopeUpdateAllowedForReason(EditorRenderReason reason) -> bool {
  return reason != EditorRenderReason::ZoomPan && reason != EditorRenderReason::Resize &&
         reason != EditorRenderReason::DetailRefresh &&
         reason != EditorRenderReason::MaskCoverageProbeChanged &&
         reason != EditorRenderReason::CurveInputHistogramRequested &&
         reason != EditorRenderReason::PipelinePointSampleRequested;
}

/// Fill frame-role defaults derived from quality before Submit stores the
/// intent. Producers should set reason/quality/priority (or accept reason defaults).
/// Coalesce uses fixed quality slots — no string replacement key.
inline void FillRenderIntentDefaults(EditorRenderIntent& intent) {
  // Align InteractivePrimary with quality ladder role.
  if (intent.frame_role == FrameRole::InteractivePrimary) {
    intent.frame_role = FrameRoleForQuality(intent.quality);
  }
}

}  // namespace altraw
