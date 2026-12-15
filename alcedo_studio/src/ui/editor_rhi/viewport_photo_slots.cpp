//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/editor_rhi/viewport_photo_slots.hpp"

#include <QVector2D>
#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "ui/editor_rhi/viewport_composite_pass.hpp"

namespace alcedo::editor_rhi {

auto ComputeViewportSlotRegions(QSize target_size, const ViewportSlotLayout& layout)
    -> std::vector<ViewportSlotRegion> {
  std::vector<ViewportSlotRegion> regions;
  const int                       width  = target_size.width();
  const int                       height = target_size.height();
  if (width <= 0 || height <= 0) {
    return regions;
  }
  const QRect whole(0, 0, width, height);
  if (layout.arrangement == ViewportSlotArrangement::Single) {
    regions.push_back({0, whole, whole});
    return regions;
  }
  const bool left_right  = layout.split == ViewportSlotSplit::LeftRight;
  const int  extent      = left_right ? width : height;
  const int  first_slot  = layout.swap ? 1 : 0;
  const int  second_slot = layout.swap ? 0 : 1;
  // The first part covers [0, cut) along the split axis, the second part [cut, extent).
  int        cut         = extent / 2;
  if (layout.arrangement == ViewportSlotArrangement::Divider) {
    const float position = std::isfinite(layout.divider_position)
                               ? std::clamp(layout.divider_position, 0.0f, 1.0f)
                               : 0.5f;
    cut = std::clamp(static_cast<int>(std::lround(static_cast<double>(position) * extent)), 0,
                     extent);
  }
  const QRect first = left_right ? QRect(0, 0, cut, height) : QRect(0, 0, width, cut);
  const QRect second =
      left_right ? QRect(cut, 0, width - cut, height) : QRect(0, cut, width, height - cut);
  const bool divider = layout.arrangement == ViewportSlotArrangement::Divider;
  if (!first.isEmpty()) {
    regions.push_back({first_slot, divider ? whole : first, first});
  }
  if (!second.isEmpty()) {
    regions.push_back({second_slot, divider ? whole : second, second});
  }
  return regions;
}

namespace {

/// Square root of the local area scale at the reference point shared by both slots.
auto RenderPixelsPerReferencePixel(const ResolvedRenderGeometry& geometry, Point2d reference)
    -> double {
  const auto [dx, dy] = geometry.ReferenceToRenderMap().Jacobian(reference);
  return std::sqrt(std::abs(dx.x * dy.y - dx.y * dy.x));
}

}  // namespace

auto MapPhotoSlotViewState(const ViewerViewState& source_state, const ResolvedRenderGeometry& source,
                           const ResolvedRenderGeometry& target, const ViewportWidgetInfo& area)
    -> ViewerViewState {
  const auto source_uv_to_target_uv = MapPhotoUvToCoverageUv(source, target);
  if (!source_uv_to_target_uv || area.widget_width <= 0 || area.widget_height <= 0) {
    return source_state;
  }
  const int  source_width  = static_cast<int>(source.render_extent.width);
  const int  source_height = static_cast<int>(source.render_extent.height);
  const int  target_width  = static_cast<int>(target.render_extent.width);
  const int  target_height = static_cast<int>(target.render_extent.height);
  const auto source_box =
      ViewportMapper::ComputeLetterboxScale(area, ViewportImageInfo{source_width, source_height});
  const auto target_box =
      ViewportMapper::ComputeLetterboxScale(area, ViewportImageInfo{target_width, target_height});
  const auto&  source_view = source_state.snapshot.view_transform;
  const double source_zoom = std::max(static_cast<double>(source_view.zoom), 1.0e-4);

  // The source UV at the center of the area (NDC 0, 0).
  const double source_x = -static_cast<double>(source_view.pan.x()) / (source_box.x * source_zoom);
  const double source_y = -static_cast<double>(source_view.pan.y()) / (source_box.y * source_zoom);
  const double source_u = (source_x + 1.0) * 0.5;
  const double source_v = (1.0 - source_y) * 0.5;
  const auto& map = *source_uv_to_target_uv;
  const double w = map.w_row[0] * source_u + map.w_row[1] * source_v + map.w_row[2];
  const double target_u = (map.u_row[0] * source_u + map.u_row[1] * source_v + map.u_row[2]) / w;
  const double target_v = (map.v_row[0] * source_u + map.v_row[1] * source_v + map.v_row[2]) / w;

  double source_scale;
  double target_scale;
  try {
    const auto reference =
        source.RenderToReferenceMap().Map({source_u * source_width, source_v * source_height});
    source_scale = RenderPixelsPerReferencePixel(source, reference);
    target_scale = RenderPixelsPerReferencePixel(target, reference);
  } catch (const std::runtime_error&) {
    return source_state;
  }
  if (!(source_scale > 0.0) || !(target_scale > 0.0)) {
    return source_state;
  }

  // Screen pixels per reference pixel along x: box * zoom * viewport / render * render-per-ref.
  // The letterbox keeps the aspect ratio of the frame, so the y axis gives the same value.
  const double target_zoom = (source_box.x * source_zoom * source_scale / source_width) *
                             (static_cast<double>(target_width) / (target_box.x * target_scale));
  if (!std::isfinite(target_zoom) || !std::isfinite(target_u) || !std::isfinite(target_v) ||
      !(target_zoom > 0.0)) {
    return source_state;
  }
  const double target_x = 2.0 * target_u - 1.0;
  const double target_y = 1.0 - 2.0 * target_v;
  const QVector2D target_pan(static_cast<float>(-target_x * target_box.x * target_zoom),
                             static_cast<float>(-target_y * target_box.y * target_zoom));

  ViewerViewState mapped                       = source_state;
  mapped.snapshot.view_transform.zoom          = static_cast<float>(target_zoom);
  mapped.snapshot.view_transform.pan           = target_pan;
  mapped.snapshot.render_reference_width       = target_width;
  mapped.snapshot.render_reference_height      = target_height;
  mapped.snapshot.viewport_render_region_cache = ViewportMapper::ComputeViewportRenderRegion(
      area, mapped.snapshot.view_transform.zoom, target_pan, target_width, target_height);
  return mapped;
}

}  // namespace alcedo::editor_rhi
