//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <optional>
#include <vector>

#include "ui/alcedo_main/album_backend/justified_row_layout.hpp"

namespace alcedo::ui {

/// View values of the classic Library grid. All values are in view pixels.
struct ClassicGridGeometry {
  double view_width  = 0.0;  ///< Width of the view; the column count is view_width / cell_width.
  double cell_width  = 0.0;  ///< Column pitch.
  double cell_height = 0.0;  ///< Row pitch.
  double cell_gap    = 0.0;  ///< Gap on the right and below each tile, inside its cell.

  auto   operator==(const ClassicGridGeometry&) const -> bool = default;
};

/**
 * @brief Classic grid geometry of all photos of a Library result: one tile in each cell of
 *        fixed cells, in rows of ColumnCount() photos.
 *
 * @details Photo i is in column i % ColumnCount() and row i / ColumnCount(). Its tile is the
 * cell without the gap: (column * cell_width, row * cell_height, cell_width - cell_gap,
 * cell_height - cell_gap). The layout covers every photo of the result, loaded or not, so a
 * position needs no loaded page. Coordinates are layout coordinates: 0 is the top of the first
 * row.
 *
 * Thread: not synchronized; the owner uses it from one thread.
 */
class ClassicGridLayout {
 public:
  /// Set the view values. Returns true when they changed.
  auto               SetGeometry(const ClassicGridGeometry& geometry) -> bool;
  [[nodiscard]] auto geometry() const -> const ClassicGridGeometry& { return geometry_; }
  /// Set the photo count of the result. Returns true when it changed.
  auto               SetItemCount(int count) -> bool;
  [[nodiscard]] auto ItemCount() const -> int { return count_; }

  /// True when the cells have a size.
  [[nodiscard]] auto Usable() const -> bool;
  /// Photos of one row: view_width / cell_width, at least 1.
  [[nodiscard]] auto ColumnCount() const -> int;
  [[nodiscard]] auto RowCount() const -> int;

  /// Tile of photo @p index; nullopt outside [0, ItemCount()) or without cells.
  [[nodiscard]] auto TileRect(int index) const -> std::optional<JustifiedTileRect>;
  /// Photo whose tile holds the point; -1 in a gap or outside the tiles.
  [[nodiscard]] auto IndexAt(double x, double y) const -> int;
  /// Photo of the cell nearest to the point; -1 without photos.
  [[nodiscard]] auto NearestIndex(double x, double y) const -> int;
  /// Photos whose cells intersect the rectangle [x0, x1] x [y0, y1], in order.
  [[nodiscard]] auto IndicesInRect(double x0, double y0, double x1, double y1) const
      -> std::vector<int>;
  /// Photos of the rows whose cells intersect [y0, y1]; empty when no row does.
  [[nodiscard]] auto IndexRangeForY(double y0, double y1) const -> JustifiedRowLayout::IndexRange;
  /// Top of the row of photo @p index.
  [[nodiscard]] auto RowTop(int index) const -> double;
  /// Photo at the start of the row at @p y (not clamped to the result).
  [[nodiscard]] auto IndexAtY(double y) const -> int;
  /// Bottom of the cells of the first @p count photos.
  [[nodiscard]] auto HeightOf(int count) const -> double;

 private:
  ClassicGridGeometry geometry_{};
  int                 count_ = 0;
};

}  // namespace alcedo::ui
