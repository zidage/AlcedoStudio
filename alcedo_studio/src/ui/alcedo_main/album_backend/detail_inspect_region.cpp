//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/detail_inspect_region.hpp"

#include <algorithm>
#include <cmath>

namespace alcedo::ui {
namespace {

auto ValidRatio(double device_pixel_ratio) -> bool {
  return std::isfinite(device_pixel_ratio) && device_pixel_ratio > 0.0;
}

/// The center on one axis, so that a region of @p span (UV) stays inside [0, 1].
auto ClampCenter(double center, double span) -> double {
  const double half = span * 0.5;
  return std::clamp(center, half, 1.0 - half);
}

}  // namespace

auto ComputeDetailInspectRegion(QPointF center_uv, QSizeF pane_size, double device_pixel_ratio,
                                QSize edit_extent) -> std::optional<DetailInspectRegion> {
  if (edit_extent.width() <= 0 || edit_extent.height() <= 0 || !ValidRatio(device_pixel_ratio) ||
      !std::isfinite(pane_size.width()) || !std::isfinite(pane_size.height()) ||
      !std::isfinite(center_uv.x()) || !std::isfinite(center_uv.y())) {
    return std::nullopt;
  }
  const int pane_width  = static_cast<int>(std::floor(pane_size.width() * device_pixel_ratio));
  const int pane_height = static_cast<int>(std::floor(pane_size.height() * device_pixel_ratio));
  if (pane_width <= 0 || pane_height <= 0) {
    return std::nullopt;
  }
  const int    width    = std::min(pane_width, edit_extent.width());
  const int    height   = std::min(pane_height, edit_extent.height());
  const double extent_w = static_cast<double>(edit_extent.width());
  const double extent_h = static_cast<double>(edit_extent.height());
  const double span_u   = static_cast<double>(width) / extent_w;
  const double span_v   = static_cast<double>(height) / extent_h;

  DetailInspectRegion result;
  result.center_uv = QPointF(ClampCenter(center_uv.x(), span_u), ClampCenter(center_uv.y(), span_v));
  // The region starts on a pixel of the edited photo.
  const int x = std::clamp(static_cast<int>(std::lround(result.center_uv.x() * extent_w - width * 0.5)),
                           0, edit_extent.width() - width);
  const int y =
      std::clamp(static_cast<int>(std::lround(result.center_uv.y() * extent_h - height * 0.5)), 0,
                 edit_extent.height() - height);

  auto& region             = result.region;
  region.x_                = x;
  region.y_                = y;
  region.scale_x_          = static_cast<float>(span_u);
  region.scale_y_          = static_cast<float>(span_v);
  region.reference_width_  = edit_extent.width();
  region.reference_height_ = edit_extent.height();
  region.target_width_     = width;
  region.target_height_    = height;

  result.uv_rect       = QRectF(x / extent_w, y / extent_h, span_u, span_v);
  result.target_pixels = QSize(width, height);
  result.display_size  = QSizeF(width / device_pixel_ratio, height / device_pixel_ratio);
  return result;
}

auto PanDetailInspectCenter(QPointF center_uv, QPointF delta, double device_pixel_ratio,
                            QSize edit_extent) -> QPointF {
  if (edit_extent.width() <= 0 || edit_extent.height() <= 0 || !ValidRatio(device_pixel_ratio) ||
      !std::isfinite(delta.x()) || !std::isfinite(delta.y())) {
    return center_uv;
  }
  return QPointF(center_uv.x() - delta.x() * device_pixel_ratio / edit_extent.width(),
                 center_uv.y() - delta.y() * device_pixel_ratio / edit_extent.height());
}

}  // namespace alcedo::ui
