//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QAbstractListModel>
#include <QHash>
#include <QPointer>
#include <QRectF>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <optional>
#include <vector>

#include "ui/alcedo_main/album_backend/album_thumbnail_model.hpp"
#include "ui/alcedo_main/album_backend/classic_grid_layout.hpp"
#include "ui/alcedo_main/album_backend/justified_row_layout.hpp"
#include "ui/alcedo_main/album_backend/library_display_model.hpp"

namespace alcedo::ui {

/**
 * @brief The layout of the flat Library photo grid (the justified rows or the classic grid) of
 *        source occurrences, and the delegate slots of its viewport window.
 *
 * @details The source is a LibraryDisplayModel or AlbumThumbnailModel. With `classic` false the
 * model lays out the loaded occurrences with JustifiedRowLayout (row height `rowHeight`, view
 * width `viewWidth`). With `classic` true it lays out every occurrence of the source (its row
 * count) in the fixed cells of ClassicGridLayout (`cellWidth`, `cellHeight`, `cellGap`). The
 * window is the occurrences of the layout rows that intersect
 * `[viewportY - overscan, viewportY + viewportHeight + overscan]`: source photos
 * `[firstIndex, firstIndex + count)`.
 *
 * The rows of this model are delegate slots, so that a view keeps its delegates while the window
 * moves (slotOfIndex). A photo of the window gets a slot, except with `markedPhotosOnly` (a zoom
 * level without text): then only a photo that shows a QML mark gets one (an edit mark, a stack
 * control, or an element id of `markedElementIds`); LibraryTileLayer draws the others. A photo
 * keeps its slot while it stays in the window; a photo that enters the window takes an empty
 * slot, the lowest first, and the model appends slots only when no slot is empty. A slot has
 * every role of its source photo, plus `photoIndex` and the tile rectangle (`tileX`, `tileY`,
 * `tileWidth`, `tileHeight`) in layout coordinates. An empty slot has `photoIndex` -1, a null
 * tile rectangle, and the role values of a default AlbumItem.
 *
 * A slot whose photo changes gets every role (dataChanged); a photo that stays gets nothing on a
 * scroll and the tile roles on a layout change. A source insert or remove shifts the source
 * indexes of surviving photos without reassigning their slots. After a layout or source
 * change that leaves fewer than half of the slots in use, the model removes the slots from
 * `count` on; a photo of a removed slot moves to an empty kept slot. A source reset resets this
 * model and moves the viewport to the top (viewportReset), so the new result shows from its
 * first photo.
 *
 * The justified layout reads the `aspectRatio` role of each source photo. A change of that role
 * lays out the rows from the row of the photo. Appended pages lay out the last row and the rows
 * after it.
 *
 * Slot hold (a zoom step, #1551). holdSlots keeps the slots, the window, and the tile roles that
 * the delegates read: a geometry, viewport, or `markedPhotosOnly` change lays out the tiles
 * (tileRect, indexAt, and the other queries answer for the new layout) but changes no slot and
 * notifies no tile role, so no delegate is made, removed, or moved. releaseSlots applies the
 * held changes in one window update (or one reset after a `markedPhotosOnly` change). A source
 * insert, remove, page publication, or reset ends the hold first: an index can then name another
 * photo, so the slots follow the source at once.
 *
 * Fill budget. releaseSlots(@p budget) gives at most @p budget photos of the window a new slot,
 * the photos nearest the middle of the viewport first; the others have no slot (slotOf -1) and
 * `slotsPending` is true until fillSlots gives them one, @p budget at a time. So the delegates of
 * a zoom step are made over several frames. Any other window update fills every slot.
 *
 * Thread: GUI thread only.
 */
class LibraryGridLayoutModel : public QAbstractListModel {
  Q_OBJECT
  Q_PROPERTY(QObject* source READ source WRITE setSource NOTIFY sourceChanged)
  /// True: the classic grid of fixed cells. False: the justified rows.
  Q_PROPERTY(bool classic READ classic WRITE setClassic NOTIFY geometryChanged)
  Q_PROPERTY(qreal viewWidth READ viewWidth WRITE setViewWidth NOTIFY geometryChanged)
  Q_PROPERTY(qreal rowHeight READ rowHeight WRITE setRowHeight NOTIFY geometryChanged)
  Q_PROPERTY(qreal spacing READ spacing WRITE setSpacing NOTIFY geometryChanged)
  Q_PROPERTY(qreal captionHeight READ captionHeight WRITE setCaptionHeight NOTIFY geometryChanged)
  /// Classic grid: column pitch, row pitch, and the gap right of and below each tile.
  Q_PROPERTY(qreal cellWidth READ cellWidth NOTIFY geometryChanged)
  Q_PROPERTY(qreal cellHeight READ cellHeight NOTIFY geometryChanged)
  Q_PROPERTY(qreal cellGap READ cellGap NOTIFY geometryChanged)
  /// Classic grid: photos of one row.
  Q_PROPERTY(int classicColumnCount READ classicColumnCount NOTIFY geometryChanged)
  Q_PROPERTY(qreal viewportY READ viewportY WRITE setViewportY NOTIFY viewportChanged)
  Q_PROPERTY(
      qreal viewportHeight READ viewportHeight WRITE setViewportHeight NOTIFY viewportChanged)
  Q_PROPERTY(qreal overscan READ overscan WRITE setOverscan NOTIFY viewportChanged)
  /// Slots only for the photos that show a QML mark (see the class description).
  Q_PROPERTY(bool markedPhotosOnly READ markedPhotosOnly WRITE setMarkedPhotosOnly NOTIFY
                 markedPhotosChanged)
  /// Element ids (as the keys, decimal text) whose photos show a mark of their own, such as the
  /// source-changed mark; read with `markedPhotosOnly`.
  Q_PROPERTY(QVariantMap markedElementIds READ markedElementIds WRITE setMarkedElementIds NOTIFY
                 markedPhotosChanged)
  /// Height of all photos of the result: the laid-out rows and the estimated rows of the photos
  /// that are not loaded.
  Q_PROPERTY(qreal contentHeight READ contentHeight NOTIFY tilesChanged)
  /// Bottom of the last loaded tile.
  Q_PROPERTY(qreal loadedHeight READ loadedHeight NOTIFY tilesChanged)
  /// Source index of the first photo of the window; 0 when the window is empty.
  Q_PROPERTY(int firstIndex READ firstIndex NOTIFY windowChanged)
  /// Photos in the window.
  Q_PROPERTY(int count READ count NOTIFY windowChanged)
  /// Laid-out rows.
  Q_PROPERTY(int layoutRowCount READ layoutRowCount NOTIFY tilesChanged)
  /// Increments after each change of the tiles.
  Q_PROPERTY(int tilesRevision READ tilesRevision NOTIFY tilesChanged)
  /// True between holdSlots and releaseSlots (or the source change that ends the hold).
  Q_PROPERTY(bool slotsHeld READ slotsHeld NOTIFY slotsHeldChanged)
  /// True while photos of the window wait for a slot (see the fill budget).
  Q_PROPERTY(bool slotsPending READ slotsPending NOTIFY slotsPendingChanged)

 public:
  enum Roles {
    PhotoIndex = Qt::UserRole + 1000,
    TileX,
    TileY,
    TileWidth,
    TileHeight,
  };

  explicit LibraryGridLayoutModel(QObject* parent = nullptr);

  // QAbstractListModel
  int                    rowCount(const QModelIndex& parent = QModelIndex()) const override;
  QVariant               data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  QHash<int, QByteArray> roleNames() const override;

  [[nodiscard]] auto     source() const -> QObject* { return source_.data(); }
  /// The LibraryDisplayModel or AlbumThumbnailModel to lay out.
  void                   setSource(QObject* source);
  [[nodiscard]] auto     classic() const -> bool { return classic_; }
  void                   setClassic(bool classic);
  [[nodiscard]] auto     viewWidth() const -> qreal { return geometry_.view_width; }
  void                   setViewWidth(qreal value);
  [[nodiscard]] auto     rowHeight() const -> qreal { return geometry_.row_height; }
  void                   setRowHeight(qreal value);
  [[nodiscard]] auto     spacing() const -> qreal { return geometry_.spacing; }
  void                   setSpacing(qreal value);
  [[nodiscard]] auto     captionHeight() const -> qreal { return geometry_.caption_height; }
  void                   setCaptionHeight(qreal value);
  [[nodiscard]] auto     cellWidth() const -> qreal { return grid_.geometry().cell_width; }
  [[nodiscard]] auto     cellHeight() const -> qreal { return grid_.geometry().cell_height; }
  [[nodiscard]] auto     cellGap() const -> qreal { return grid_.geometry().cell_gap; }
  [[nodiscard]] auto     classicColumnCount() const -> int { return grid_.ColumnCount(); }
  [[nodiscard]] auto     viewportY() const -> qreal { return viewport_y_; }
  void                   setViewportY(qreal value);
  [[nodiscard]] auto     viewportHeight() const -> qreal { return viewport_height_; }
  void                   setViewportHeight(qreal value);
  [[nodiscard]] auto     overscan() const -> qreal { return overscan_; }
  void                   setOverscan(qreal value);
  [[nodiscard]] auto     markedPhotosOnly() const -> bool { return marked_photos_only_; }
  void                   setMarkedPhotosOnly(bool value);
  [[nodiscard]] auto     markedElementIds() const -> QVariantMap { return marked_element_ids_; }
  void                   setMarkedElementIds(const QVariantMap& ids);

  [[nodiscard]] auto     contentHeight() const -> qreal;
  [[nodiscard]] auto     loadedHeight() const -> qreal;
  [[nodiscard]] auto     firstIndex() const -> int { return window_count_ > 0 ? first_ : 0; }
  [[nodiscard]] auto     count() const -> int { return window_count_; }
  [[nodiscard]] auto     layoutRowCount() const -> int;
  [[nodiscard]] auto     tilesRevision() const -> int { return tiles_revision_; }
  [[nodiscard]] auto     slotsHeld() const -> bool { return slots_held_; }
  [[nodiscard]] auto     slotsPending() const -> bool { return slots_pending_; }
  [[nodiscard]] auto     layout() const -> const JustifiedRowLayout& { return layout_; }
  [[nodiscard]] auto     classicLayout() const -> const ClassicGridLayout& { return grid_; }

  /// Tile of source photo @p index in layout coordinates; nullopt when the photo is not laid out.
  [[nodiscard]] auto     TileAt(int index) const -> std::optional<JustifiedTileRect>;
  /// Source photos of the rows that intersect [@p y0, @p y1].
  [[nodiscard]] auto     IndexRangeAt(double y0, double y1) const -> JustifiedRowLayout::IndexRange;
  /// Pitch of one row: the cell height, or the row height with the caption and the gap.
  [[nodiscard]] auto     RowPitch() const -> double;

  /// Set the justified view width, row height, spacing, and caption height in one layout pass.
  Q_INVOKABLE void       setGeometry(qreal viewWidth, qreal rowHeight, qreal spacing,
                                     qreal captionHeight);
  /// Set the classic view width and cells in one layout pass.
  Q_INVOKABLE void       setClassicGeometry(qreal viewWidth, qreal cellWidth, qreal cellHeight,
                                            qreal cellGap);
  /**
   * @brief Set the justified view values and move the viewport so that a point of one tile
   *        stays at the same viewport height, with one layout pass and one window update.
   *
   * @param anchorIndex Source photo that keeps its place; -1 keeps viewportY.
   * @param anchorFraction Point of the anchor tile as a fraction of its height, in [0, 1].
   * @param anchorViewportY Viewport height of that point.
   * @return The new viewportY, clamped to [0, contentHeight - viewportHeight].
   */
  Q_INVOKABLE qreal      setGeometryAnchored(qreal viewWidth, qreal rowHeight, qreal spacing,
                                             qreal captionHeight, int anchorIndex, qreal anchorFraction,
                                             qreal anchorViewportY);
  /// setGeometryAnchored for the classic cells.
  Q_INVOKABLE qreal setClassicGeometryAnchored(qreal viewWidth, qreal cellWidth, qreal cellHeight,
                                               qreal cellGap, int anchorIndex, qreal anchorFraction,
                                               qreal anchorViewportY);
  /// Tile of source photo @p index in layout coordinates; a null rectangle when the photo is not
  /// laid out.
  [[nodiscard]] Q_INVOKABLE QRectF       tileRect(int index) const;
  /// Source photo whose tile holds the layout point; -1 in a gap or outside the tiles.
  [[nodiscard]] Q_INVOKABLE int          indexAt(qreal x, qreal y) const;
  /// Source photo whose tile is nearest to the layout point; -1 without tiles.
  [[nodiscard]] Q_INVOKABLE int          nearestIndex(qreal x, qreal y) const;
  /// Slot (row of this model) of source photo @p index; -1 when the photo has no slot.
  [[nodiscard]] Q_INVOKABLE int          slotOfIndex(int index) const;
  /// Source photos whose tiles intersect the layout rectangle, in order.
  [[nodiscard]] Q_INVOKABLE QVariantList indicesInRect(qreal x, qreal y, qreal width,
                                                       qreal height) const;
  /// Top of the row of source photo @p index; an estimated row for a photo not loaded yet.
  [[nodiscard]] Q_INVOKABLE qreal        rowTopOfIndex(int index) const;
  /// Photo at the start of the row at @p y; an estimated index below the loaded rows.
  [[nodiscard]] Q_INVOKABLE int          indexAtY(qreal y) const;
  /// `{first, last}` source photos of the rows that intersect [@p y0, @p y1]; last is -1 when
  /// no row does.
  [[nodiscard]] Q_INVOKABLE QVariantMap  indexRangeForY(qreal y0, qreal y1) const;
  /// Keep the slots and their tile roles until releaseSlots (see the class description).
  Q_INVOKABLE void                       holdSlots();
  /// Apply the changes held since holdSlots; nothing when the slots are not held. A @p budget of
  /// 0 or more gives at most that many photos a new slot (see the fill budget).
  Q_INVOKABLE void                       releaseSlots(int budget = -1);
  /// Give at most @p budget more photos of the window a slot; nothing when none waits.
  Q_INVOKABLE void                       fillSlots(int budget);

 signals:
  void sourceChanged();
  void geometryChanged();
  void viewportChanged();
  void tilesChanged();
  void windowChanged();
  void markedPhotosChanged();
  /// A source reset moved viewportY to 0; the view moves its content position there.
  void viewportReset();
  void slotsHeldChanged();
  void slotsPendingChanged();

 private:
  /// What changed before a window update.
  enum class WindowChange {
    kViewport,  ///< The viewport moved; the tiles and the photo of each index are the same.
    kTiles,   ///< The tiles moved (geometry or aspect ratio); the photo of each index is the same.
    kPhotos,  ///< Source rows were inserted or removed: an index can name another photo.
  };

  [[nodiscard]] auto sourceModel() const -> QAbstractListModel*;
  /// Loaded extent supplied by the source owner; total rows may include unloaded pages.
  [[nodiscard]] auto SourceCount() const -> int;
  [[nodiscard]] auto AspectRatioAt(int source_row) const -> double;
  [[nodiscard]] auto AspectRatios(int first, int last) const -> std::vector<double>;
  /// Lay out every photo of the source again in the shown layout.
  void               RebuildLayout();
  void               ApplyGeometry(const JustifiedLayoutGeometry& geometry);
  void               ApplyClassicGeometry(const ClassicGridGeometry& geometry);
  /// A photo of the window that gets a slot (see markedPhotosOnly).
  [[nodiscard]] auto WantsSlot(int photo) const -> bool;
  /// Rows of the window for the current layout and viewport.
  [[nodiscard]] auto WantedWindow() const -> JustifiedRowLayout::IndexRange;
  /// Move the window to WantedWindow, give the photos that enter it a slot, and notify the slots
  /// whose photo or tile changed.
  void               UpdateWindow(WindowChange change);
  /// Put the photos of WantedWindow in slots 0 to n - 1, in order, with no other slot (a new
  /// source or a source reset).
  void               PlaceWindowInOrder();
  /// End a slot hold without applying the held changes (the caller places the window).
  void               DropSlotHold();
  /// Keep the photos of @p photos (in index order) that a fill budget lets take a slot: all
  /// without a budget, else the ones nearest the middle of the viewport. Returns true when it
  /// left some out.
  auto               ChooseSlotPhotos(std::vector<int>& photos) const -> bool;
  void               SetSlotsPending(bool value);
  void               OnSourceReset();
  void               OnSourceRowsInserted(const QModelIndex& parent, int first, int last);
  void               OnSourceRowsRemoved(const QModelIndex& parent, int first, int last);
  void OnSourceDataChanged(const QModelIndex& top_left, const QModelIndex& bottom_right,
                           const QList<int>& roles);

  QPointer<QAbstractListModel>         source_;
  std::vector<QMetaObject::Connection> source_connections_;
  bool                                 classic_ = false;
  JustifiedLayoutGeometry              geometry_{};
  JustifiedRowLayout                   layout_{};
  ClassicGridLayout                    grid_{};
  qreal                                viewport_y_         = 0.0;
  qreal                                viewport_height_    = 0.0;
  qreal                                overscan_           = 0.0;
  bool                                 marked_photos_only_ = false;
  QVariantMap                          marked_element_ids_;
  /// Window: source rows [first_, first_ + window_count_).
  int                                  first_        = 0;
  int                                  window_count_ = 0;
  /// Photo of each slot (row of this model); -1 for an empty slot.
  std::vector<int>                     slot_photo_;
  /// Slot of each photo of the window: window_slot_[p - first_] for photo p; -1 for a photo
  /// without a slot (markedPhotosOnly).
  std::vector<int>                     window_slot_;
  int                                  tiles_revision_ = 0;
  /// Slot hold: the strongest held window change, and a held markedPhotosOnly change.
  bool                                 slots_held_     = false;
  std::optional<WindowChange>          held_change_;
  bool                                 held_reset_ = false;
  /// Fill budget of the running window update; -1 for none.
  int                                  fill_budget_   = -1;
  bool                                 slots_pending_ = false;
};

/// Register LibraryGridLayoutModel as `Alcedo.Main 1.0 LibraryGridLayoutModel`.
void RegisterLibraryGridLayoutQmlType();

}  // namespace alcedo::ui
