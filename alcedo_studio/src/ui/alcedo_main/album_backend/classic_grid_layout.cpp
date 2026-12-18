//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/classic_grid_layout.hpp"

#include <algorithm>
#include <cmath>

namespace altraw::ui {

auto ClassicGridLayout::SetGeometry(const ClassicGridGeometry& geometry) -> bool {
  if (geometry == geometry_) {
    return false;
  }
  geometry_ = geometry;
  return true;
}

auto ClassicGridLayout::SetItemCount(int count) -> bool {
  count = std::max(0, count);
  if (count == count_) {
    return false;
  }
  count_ = count;
  return true;
}

auto ClassicGridLayout::Usable() const -> bool {
  return geometry_.cell_width > 0.0 && geometry_.cell_height > 0.0 && geometry_.view_width > 0.0;
}

auto ClassicGridLayout::ColumnCount() const -> int {
  if (geometry_.cell_width <= 0.0) {
    return 1;
  }
  return std::max(1, static_cast<int>(std::floor(geometry_.view_width / geometry_.cell_width)));
}

auto ClassicGridLayout::RowCount() const -> int {
  const int columns = ColumnCount();
  return (count_ + columns - 1) / columns;
}

auto ClassicGridLayout::TileRect(int index) const -> std::optional<JustifiedTileRect> {
  if (!Usable() || index < 0 || index >= count_) {
    return std::nullopt;
  }
  const int columns = ColumnCount();
  return JustifiedTileRect{
      .x      = (index % columns) * geometry_.cell_width,
      .y      = (index / columns) * geometry_.cell_height,
      .width  = std::max(1.0, geometry_.cell_width - geometry_.cell_gap),
      .height = std::max(1.0, geometry_.cell_height - geometry_.cell_gap),
  };
}

auto ClassicGridLayout::IndexAt(double x, double y) const -> int {
  if (!Usable() || x < 0.0 || y < 0.0) {
    return -1;
  }
  const int column = static_cast<int>(std::floor(x / geometry_.cell_width));
  const int row    = static_cast<int>(std::floor(y / geometry_.cell_height));
  if (column >= ColumnCount()) {
    return -1;
  }
  const int  index = row * ColumnCount() + column;
  const auto tile  = TileRect(index);
  if (!tile.has_value() || x >= tile->x + tile->width || y >= tile->y + tile->height) {
    return -1;
  }
  return index;
}

auto ClassicGridLayout::NearestIndex(double x, double y) const -> int {
  if (!Usable() || count_ <= 0) {
    return -1;
  }
  const int columns = ColumnCount();
  const int column =
      std::clamp(static_cast<int>(std::floor(x / geometry_.cell_width)), 0, columns - 1);
  const int row = std::max(0, static_cast<int>(std::floor(y / geometry_.cell_height)));
  return std::min(count_ - 1, row * columns + column);
}

auto ClassicGridLayout::IndicesInRect(double x0, double y0, double x1, double y1) const
    -> std::vector<int> {
  std::vector<int> out;
  if (!Usable() || count_ <= 0 || x1 < 0.0 || y1 < 0.0 || x1 < x0 || y1 < y0) {
    return out;
  }
  const int columns   = ColumnCount();
  const int first_col = std::clamp(
      static_cast<int>(std::floor(std::max(0.0, x0) / geometry_.cell_width)), 0, columns - 1);
  const int last_col =
      std::clamp(static_cast<int>(std::floor(x1 / geometry_.cell_width)), 0, columns - 1);
  const int first_row =
      std::max(0, static_cast<int>(std::floor(std::max(0.0, y0) / geometry_.cell_height)));
  const int last_row =
      std::min(RowCount() - 1, static_cast<int>(std::floor(y1 / geometry_.cell_height)));
  for (int row = first_row; row <= last_row; ++row) {
    for (int column = first_col; column <= last_col; ++column) {
      const int index = row * columns + column;
      if (index < count_) {
        out.push_back(index);
      }
    }
  }
  return out;
}

auto ClassicGridLayout::IndexRangeForY(double y0, double y1) const
    -> JustifiedRowLayout::IndexRange {
  if (!Usable() || count_ <= 0 || y1 < y0 || y1 < 0.0) {
    return {};
  }
  const int rows      = RowCount();
  const int first_row = std::max(0, static_cast<int>(std::floor(y0 / geometry_.cell_height)));
  const int last_row = std::min(rows - 1, static_cast<int>(std::floor(y1 / geometry_.cell_height)));
  if (first_row > last_row) {
    return {};
  }
  const int columns = ColumnCount();
  return JustifiedRowLayout::IndexRange{first_row * columns,
                                        std::min(count_ - 1, (last_row + 1) * columns - 1)};
}

auto ClassicGridLayout::RowTop(int index) const -> double {
  if (index < 0) {
    return 0.0;
  }
  return (index / ColumnCount()) * geometry_.cell_height;
}

auto ClassicGridLayout::IndexAtY(double y) const -> int {
  if (!Usable()) {
    return 0;
  }
  return std::max(0, static_cast<int>(std::floor(y / geometry_.cell_height))) * ColumnCount();
}

auto ClassicGridLayout::HeightOf(int count) const -> double {
  if (geometry_.cell_height <= 0.0 || count <= 0) {
    return 0.0;
  }
  const int columns = ColumnCount();
  return ((count + columns - 1) / columns) * geometry_.cell_height;
}

}  // namespace altraw::ui
