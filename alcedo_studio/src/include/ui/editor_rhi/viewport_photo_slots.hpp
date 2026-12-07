//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QRect>
#include <QSize>
#include <cstdint>
#include <vector>

#include "edit/geometry/resolved_render_geometry.hpp"
#include "ui/edit_viewer/viewport_mapper.hpp"
#include "ui/viewer/viewer_view_state.hpp"

namespace alcedo::editor_rhi {

/**
 * @brief Photo slots of one EditorViewportItem (#1326 step 2).
 *
 * A photo slot is one presentation target of the viewport: its own present queue, frame sink,
 * image session, view state, and displayed layers. The editor presents to slot 0. A comparison
 * presents its two photos to slot 0 (A) and slot 1 (B), so one viewport and one interaction
 * controller show both.
 */
inline constexpr int kViewportPhotoSlotCount = 2;

/// How the composite arranges the photo slots in the viewport.
enum class ViewportSlotArrangement : std::uint8_t {
  /// Slot 0 fills the viewport. Slot 1 is not drawn.
  Single = 0,
  /// Both slots fill the viewport with the same view; a divider splits what each slot shows.
  Divider,
  /// Each slot fills its own half of the viewport.
  SideBySide,
};

/// The axis that splits the viewport in the Divider and SideBySide arrangements.
enum class ViewportSlotSplit : std::uint8_t {
  /// A vertical divider: the first slot on the left, the second on the right.
  LeftRight = 0,
  /// A horizontal divider: the first slot at the top, the second at the bottom.
  TopBottom,
};

/// The arrangement of the photo slots of one viewport. GUI-thread state of EditorViewportItem.
struct ViewportSlotLayout {
  ViewportSlotArrangement arrangement      = ViewportSlotArrangement::Single;
  ViewportSlotSplit       split            = ViewportSlotSplit::LeftRight;
  /// Divider: the position of the divider along the split axis, as a fraction of the viewport
  /// width (LeftRight) or height (TopBottom). Clamped to [0, 1]; a value that is not finite is 0.5.
  float                   divider_position = 0.5f;
  /// The first part (left or top) shows slot 1, and the second part slot 0.
  bool                    swap             = false;

  auto                    operator==(const ViewportSlotLayout& other) const -> bool = default;
};

/// The pixels of one photo slot in a viewport render target. Top-left origin.
struct ViewportSlotRegion {
  int   slot = 0;
  /// The area in which the photo is letterboxed, zoomed, and panned.
  QRect area;
  /// The pixels that the slot draws: the area, cut at the divider.
  QRect visible;

  auto  operator==(const ViewportSlotRegion& other) const -> bool = default;
};

/**
 * @brief The regions of the drawn slots for a render target of @p target_size.
 *
 * Single: slot 0 with the whole target as area and visible pixels. Divider: both slots have the
 * whole target as area; the divider at `round(divider_position × extent)` cuts the visible pixels.
 * SideBySide: each slot has one half of the target (the first half has `extent / 2` pixels,
 * rounded down) as area and visible pixels. A slot without visible pixels is left out, and an
 * empty target has no region.
 *
 * @return The regions in draw order: the first part (left or top) first.
 */
[[nodiscard]] auto ComputeViewportSlotRegions(QSize target_size, const ViewportSlotLayout& layout)
    -> std::vector<ViewportSlotRegion>;

/**
 * @brief The view state of a photo slot whose frame has @p target geometry, so that it shows the
 *        part of the source image that @p source_state shows of a frame with @p source geometry
 *        (#1326 step 3: side B of a comparison follows the view of side A).
 *
 * Both frames map through their common reference space (MapPhotoUvToCoverageUv). The mapped view
 * keeps the reference point at the center of @p area and the screen size of a reference pixel, so
 * two frames that differ in crop or render scale line up at every point. A rotation between the
 * two frames is not applied: each slot shows its frame upright, and the frames line up at the
 * center of the area.
 *
 * The result has the zoom and pan of the mapped view, the render extent of @p target as its
 * render reference, the render region of the mapped view over that reference in @p area
 * (ViewportMapper::ComputeViewportRenderRegion), and the detail rules of @p source_state.
 *
 * @param area The logical size and pixel ratio of the slot area: the metrics of the interaction
 *        controller, which both slots share.
 * @return @p source_state unchanged when a geometry has an empty render or reference extent, or
 *         when the two frames are of different source images.
 */
[[nodiscard]] auto MapPhotoSlotViewState(const ViewerViewState&        source_state,
                                         const ResolvedRenderGeometry& source,
                                         const ResolvedRenderGeometry& target,
                                         const ViewportWidgetInfo& area) -> ViewerViewState;

}  // namespace alcedo::editor_rhi
