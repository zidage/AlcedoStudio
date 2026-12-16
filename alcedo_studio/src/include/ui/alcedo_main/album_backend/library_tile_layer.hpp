//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QPointer>
#include <QQuickItem>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QThreadPool>
#include <QTimer>
#include <QVariant>
#include <QVariantAnimation>
#include <QVariantList>
#include <QVariantMap>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "type/type.hpp"
#include "ui/alcedo_main/album_backend/library_grid_layout_model.hpp"
#include "ui/alcedo_main/album_backend/library_module.hpp"

namespace alcedo::ui {

/**
 * @brief The photo tiles of a Library grid, drawn by one scene graph item (#1550).
 *
 * @details The layer fills the viewport of its view and draws the photo of each tile that is in
 * the view: the card, the photo well, the photo, the selection outline, the Delete mark, the
 * loading mark, the missing-source mark, and the error mark. One material draws a tile; its
 * fragment shader draws each of these parts. QML delegates keep the captions, the stars, the
 * color label dots, the edit mark, the stack control, and the pointer input.
 *
 * Tiles. A tile index is the display position of the photo (LibraryDisplayModel). In the flat
 * views the tile rectangles come from `layout` (the classic cells or the justified rows) and the
 * scroll position (`contentX`, `contentY`, layout coordinates of the top-left corner of the view).
 * In the grouped view (`sectionRows`) each photo row of the list registers its item and its
 * occurrences (setSectionRow); a tile is a cell of `cellWidth` x `cellHeight` of its row, without
 * `cellMargin` on each side.
 *
 * Pins. The layer owns the thumbnail pins of its tiles: each photo of a tile in the view or in
 * the prefetch rows is pinned at `pinMaxEdge` (ThumbnailManager::SetThumbnailVisible), and a
 * photo that leaves these rows is released, which cancels its request before its decode starts.
 * The prefetch rows (#1552) are the `prefetchRowsAhead` rows after the view in the direction of
 * the last scroll (down before the first scroll) and the `prefetchRowsBehind` rows before it.
 * The pins start in this order, and their requests wait in it (ThumbnailRequestPriority): the
 * tiles in the view (kVisible), then the rows ahead, then the rows behind, the nearest row first
 * (kPrefetch). A pinned photo that enters the view or leaves it changes the priority of its
 * waiting request. The new tier of a photo is pinned before its old tier is released. A zoom to
 * a smaller tier keeps the larger pin of a photo that already shows a larger thumbnail and has no
 * error (#1547). While `pinsSuspended` (a zoom step) no pin changes; the end of the suspension
 * changes the pins of every tile in one pass. A pin of an older pin generation
 * (LibraryModule::thumbnailPinGeneration, #1553) is gone: the layer never releases it, and it
 * pins the photo again.
 *
 * Scroll bar drag (#1552). While `scrollDragging`, the layer releases the pins of the photos
 * that leave the pinned rows but pins no photo until the view rests for kDragRestMs: a drag over
 * a long distance requests no thumbnail of the rows that it passes. The end of the drag pins at
 * once.
 *
 * Pixels. The thumbnail URL of the row of a photo names the tier and the revision of its stored
 * pixels (ThumbnailImageStore::MakeUrl). The layer reads the display pixels of that entry
 * (ThumbnailImageStore::GetForDisplay) on its own worker threads and uploads them to the GPU.
 * Thumbnails of the 256 px tier go to texture atlas pages that the layer owns; a larger tier has
 * one texture for each photo. A new tier of a photo replaces the shown tier only when its pixels
 * are ready. The pixels of a photo stay while its tile is in the pinned rows or in a transition.
 *
 * Transitions. One animation of `transitionDuration` drives every transition: its progress p runs
 * from 0 to 1 in time, and the moves use OutCubic(p) (`transitionProgress`).
 *
 * - Move (an in-place change, and a zoom step of the grouped view): captureTiles records the
 *   drawn rectangle of each tile in the view; startTransition then moves each tile from its
 *   recorded rectangle to its new one. A recorded tile that has no new rectangle in the view
 *   moves to its new rectangle (a zoom) or stays (a change) and fades out.
 * - Zoom (a zoom step of the flat views, #1551): captureZoom keeps the tiles as they are drawn,
 *   as held layers; after the new layout, startZoom zooms every layer about the focus point. A
 *   held layer grows by the scale s of the step (s^e at e = OutCubic(p)) and fades out over
 *   p in [0.2, 0.7]; the tiles of the new layout grow from 1/s to 1 (s^(e - 1)) and fade in over
 *   p in [0, 0.45]. The held layers draw below the new layout. A tile that keeps its place
 *   relative to the focus point, scaled by s, is drawn at the same rectangle in both layers. A
 *   second step during a zoom keeps every drawn layer of that moment, so nothing jumps. The
 *   first held layer of a run of steps holds the captions of the QML delegates: its transform
 *   since captureZoom (`heldScale`, `heldX`, `heldY`) and the opacity of its captions
 *   (`heldCaptionOpacity`, faded out over `captionFadeDuration`) move the delegates with it.
 *
 * The Qt Quick software renderer (offscreen tests) draws no custom material: the layer draws
 * nothing there and keeps its pins, pixels, and geometry. The tests read the tiles through
 * indexAt, tileRect, shownTier, and the pin queries.
 *
 * Thread: the GUI thread; updatePaintNode on the render thread while the GUI thread is blocked.
 */
class LibraryTileLayer : public QQuickItem {
  Q_OBJECT
  /// The LibraryModule of the photos, the pins, and the image store.
  Q_PROPERTY(QObject* library READ library WRITE setLibrary NOTIFY libraryChanged)
  /// Flat views: the tile rectangles. Null in the grouped view.
  Q_PROPERTY(LibraryGridLayoutModel* layout READ layout WRITE setLayout NOTIFY layoutChanged)
  /// Grouped view: the tiles come from the registered photo rows (setSectionRow).
  Q_PROPERTY(bool sectionRows READ sectionRows WRITE setSectionRows NOTIFY geometryChanged)
  Q_PROPERTY(qreal contentX READ contentX WRITE setContentX NOTIFY geometryChanged)
  Q_PROPERTY(qreal contentY READ contentY WRITE setContentY NOTIFY geometryChanged)
  /// Grouped view: cell size and the margin of the card inside its cell.
  Q_PROPERTY(qreal cellWidth READ cellWidth WRITE setCellWidth NOTIFY geometryChanged)
  Q_PROPERTY(qreal cellHeight READ cellHeight WRITE setCellHeight NOTIFY geometryChanged)
  Q_PROPERTY(qreal cellMargin READ cellMargin WRITE setCellMargin NOTIFY geometryChanged)

  /// Thumbnail tier (max edge, px) that the tiles pin.
  Q_PROPERTY(int pinMaxEdge READ pinMaxEdge WRITE setPinMaxEdge NOTIFY pinsChanged)
  Q_PROPERTY(bool pinsSuspended READ pinsSuspended WRITE setPinsSuspended NOTIFY pinsChanged)
  /// Rows after the view in the scroll direction, and rows before it, whose photos are pinned
  /// and read (#1552).
  Q_PROPERTY(int prefetchRowsAhead READ prefetchRowsAhead WRITE setPrefetchRowsAhead NOTIFY
                 pinsChanged)
  Q_PROPERTY(int prefetchRowsBehind READ prefetchRowsBehind WRITE setPrefetchRowsBehind NOTIFY
                 pinsChanged)
  /// True while the scroll bar of the view is dragged: new pins wait until the view rests.
  Q_PROPERTY(bool scrollDragging READ scrollDragging WRITE setScrollDragging NOTIFY pinsChanged)

  Q_PROPERTY(int hoveredIndex READ hoveredIndex WRITE setHoveredIndex NOTIFY stateChanged)
  /// Grouped view: the tile with the keyboard focus (a thin outline); -1 for none.
  Q_PROPERTY(int focusedIndex READ focusedIndex WRITE setFocusedIndex NOTIFY stateChanged)

  // ── Look (the values of the delegates of the view) ──
  /// True: a card around the photo well (classic grid, grouped view). False: the photo fills the
  /// top of the tile, above captionless text room (justified rows).
  Q_PROPERTY(bool cardMode READ cardMode WRITE setCardMode NOTIFY styleChanged)
  /// True: the photo fits into its frame (PreserveAspectFit). False: it fills it (crop).
  Q_PROPERTY(bool fitPhoto READ fitPhoto WRITE setFitPhoto NOTIFY styleChanged)
  /// Inset of the photo well from the left, the top, and the right edge of the tile.
  Q_PROPERTY(qreal wellInset READ wellInset WRITE setWellInset NOTIFY styleChanged)
  /// Height of the text below the well (the caption area of the delegate).
  Q_PROPERTY(qreal textHeight READ textHeight WRITE setTextHeight NOTIFY styleChanged)
  /// Gap between the well and the text, when the text has a height.
  Q_PROPERTY(qreal textGap READ textGap WRITE setTextGap NOTIFY styleChanged)
  Q_PROPERTY(qreal minWellHeight READ minWellHeight WRITE setMinWellHeight NOTIFY styleChanged)
  /// Inset of the photo frame from the well.
  Q_PROPERTY(qreal photoInset READ photoInset WRITE setPhotoInset NOTIFY styleChanged)
  Q_PROPERTY(qreal cardRadius READ cardRadius WRITE setCardRadius NOTIFY styleChanged)
  Q_PROPERTY(qreal wellRadius READ wellRadius WRITE setWellRadius NOTIFY styleChanged)
  Q_PROPERTY(
      qreal wellBorderWidth READ wellBorderWidth WRITE setWellBorderWidth NOTIFY styleChanged)
  Q_PROPERTY(qreal photoRadius READ photoRadius WRITE setPhotoRadius NOTIFY styleChanged)
  /// The small marks of a dense level (8 columns and more).
  Q_PROPERTY(bool compactMarks READ compactMarks WRITE setCompactMarks NOTIFY styleChanged)
  /// Size of the missing-source mark.
  Q_PROPERTY(
      qreal missingIconSize READ missingIconSize WRITE setMissingIconSize NOTIFY styleChanged)
  Q_PROPERTY(QColor cardColor READ cardColor WRITE setCardColor NOTIFY styleChanged)
  Q_PROPERTY(QColor cardHoverColor READ cardHoverColor WRITE setCardHoverColor NOTIFY styleChanged)
  Q_PROPERTY(QColor wellColor READ wellColor WRITE setWellColor NOTIFY styleChanged)
  Q_PROPERTY(
      QColor wellBorderColor READ wellBorderColor WRITE setWellBorderColor NOTIFY styleChanged)
  Q_PROPERTY(QColor outlineColor READ outlineColor WRITE setOutlineColor NOTIFY styleChanged)
  Q_PROPERTY(QColor focusColor READ focusColor WRITE setFocusColor NOTIFY styleChanged)
  Q_PROPERTY(QColor badgeColor READ badgeColor WRITE setBadgeColor NOTIFY styleChanged)
  Q_PROPERTY(
      QColor badgeBorderColor READ badgeBorderColor WRITE setBadgeBorderColor NOTIFY styleChanged)
  Q_PROPERTY(QColor iconColor READ iconColor WRITE setIconColor NOTIFY styleChanged)
  Q_PROPERTY(QColor mutedIconColor READ mutedIconColor WRITE setMutedIconColor NOTIFY styleChanged)
  Q_PROPERTY(QColor dangerColor READ dangerColor WRITE setDangerColor NOTIFY styleChanged)
  Q_PROPERTY(
      QColor dangerTintColor READ dangerTintColor WRITE setDangerTintColor NOTIFY styleChanged)
  /// Loading mark: the tile color, the wave color, and the shared wave clock
  /// (AppTheme.loadingWavePhase); loadingAnimated false draws every tile at rest.
  Q_PROPERTY(QColor markTileColor READ markTileColor WRITE setMarkTileColor NOTIFY styleChanged)
  Q_PROPERTY(QColor markWaveColor READ markWaveColor WRITE setMarkWaveColor NOTIFY styleChanged)
  Q_PROPERTY(qreal loadingPhase READ loadingPhase WRITE setLoadingPhase NOTIFY loadingPhaseChanged)
  Q_PROPERTY(bool loadingAnimated READ loadingAnimated WRITE setLoadingAnimated NOTIFY styleChanged)
  /// True while a tile in the view shows the loading mark; the view holds the wave clock then.
  Q_PROPERTY(bool hasLoadingTiles READ hasLoadingTiles NOTIFY hasLoadingTilesChanged)

  /// Duration of a transition (ms); 0 shows the new rectangles at once.
  Q_PROPERTY(int transitionDuration READ transitionDuration WRITE setTransitionDuration NOTIFY
                 transitionChanged)
  Q_PROPERTY(bool transitionRunning READ transitionRunning NOTIFY transitionChanged)
  /// Changes of an in-place change with more appearing and disappearing tiles than this show
  /// without a transition.
  Q_PROPERTY(int changeTransitionLimit READ changeTransitionLimit WRITE setChangeTransitionLimit
                 NOTIFY transitionChanged)
  /// OutCubic of the progress of the running transition; 1 without a transition.
  Q_PROPERTY(qreal transitionProgress READ transitionProgress NOTIFY transitionProgressChanged)
  /// Zoom: the transform of the caption layer since captureZoom (viewport x' = heldScale * x +
  /// heldX); 1, 0, 0 without a held caption layer.
  Q_PROPERTY(qreal heldScale READ heldScale NOTIFY heldLayerChanged)
  Q_PROPERTY(qreal heldX READ heldX NOTIFY heldLayerChanged)
  Q_PROPERTY(qreal heldY READ heldY NOTIFY heldLayerChanged)
  /// Zoom: the opacity of the held captions; 0 without a held caption layer.
  Q_PROPERTY(qreal heldCaptionOpacity READ heldCaptionOpacity NOTIFY heldLayerChanged)
  /// Zoom: the time (ms) in which the held captions fade out.
  Q_PROPERTY(int captionFadeDuration READ captionFadeDuration WRITE setCaptionFadeDuration NOTIFY
                 transitionChanged)

 public:
  explicit LibraryTileLayer(QQuickItem* parent = nullptr);
  ~LibraryTileLayer() override;

  [[nodiscard]] auto library() const -> QObject*;
  void               setLibrary(QObject* library);
  [[nodiscard]] auto layout() const -> LibraryGridLayoutModel* { return layout_.data(); }
  void               setLayout(LibraryGridLayoutModel* layout);
  [[nodiscard]] auto sectionRows() const -> bool { return section_rows_; }
  void               setSectionRows(bool value);
  [[nodiscard]] auto contentX() const -> qreal { return content_x_; }
  void               setContentX(qreal value);
  [[nodiscard]] auto contentY() const -> qreal { return content_y_; }
  void               setContentY(qreal value);
  [[nodiscard]] auto cellWidth() const -> qreal { return cell_width_; }
  void               setCellWidth(qreal value);
  [[nodiscard]] auto cellHeight() const -> qreal { return cell_height_; }
  void               setCellHeight(qreal value);
  [[nodiscard]] auto cellMargin() const -> qreal { return cell_margin_; }
  void               setCellMargin(qreal value);
  [[nodiscard]] auto pinMaxEdge() const -> int { return pin_max_edge_; }
  void               setPinMaxEdge(int value);
  [[nodiscard]] auto pinsSuspended() const -> bool { return pins_suspended_; }
  void               setPinsSuspended(bool value);
  [[nodiscard]] auto prefetchRowsAhead() const -> int { return prefetch_rows_ahead_; }
  void               setPrefetchRowsAhead(int value);
  [[nodiscard]] auto prefetchRowsBehind() const -> int { return prefetch_rows_behind_; }
  void               setPrefetchRowsBehind(int value);
  [[nodiscard]] auto scrollDragging() const -> bool { return scroll_dragging_; }
  void               setScrollDragging(bool value);
  /// Time without a move of the view during a scroll bar drag after which the layer pins.
  static constexpr int kDragRestMs = 150;
  [[nodiscard]] auto hoveredIndex() const -> int { return hovered_index_; }
  void               setHoveredIndex(int value);
  [[nodiscard]] auto focusedIndex() const -> int { return focused_index_; }
  void               setFocusedIndex(int value);

  [[nodiscard]] auto cardMode() const -> bool { return style_.card_mode; }
  void               setCardMode(bool value);
  [[nodiscard]] auto fitPhoto() const -> bool { return style_.fit_photo; }
  void               setFitPhoto(bool value);
  [[nodiscard]] auto wellInset() const -> qreal { return style_.well_inset; }
  void               setWellInset(qreal value);
  [[nodiscard]] auto textHeight() const -> qreal { return style_.text_height; }
  void               setTextHeight(qreal value);
  [[nodiscard]] auto textGap() const -> qreal { return style_.text_gap; }
  void               setTextGap(qreal value);
  [[nodiscard]] auto minWellHeight() const -> qreal { return style_.min_well_height; }
  void               setMinWellHeight(qreal value);
  [[nodiscard]] auto photoInset() const -> qreal { return style_.photo_inset; }
  void               setPhotoInset(qreal value);
  [[nodiscard]] auto cardRadius() const -> qreal { return style_.card_radius; }
  void               setCardRadius(qreal value);
  [[nodiscard]] auto wellRadius() const -> qreal { return style_.well_radius; }
  void               setWellRadius(qreal value);
  [[nodiscard]] auto wellBorderWidth() const -> qreal { return style_.well_border_width; }
  void               setWellBorderWidth(qreal value);
  [[nodiscard]] auto photoRadius() const -> qreal { return style_.photo_radius; }
  void               setPhotoRadius(qreal value);
  [[nodiscard]] auto compactMarks() const -> bool { return style_.compact_marks; }
  void               setCompactMarks(bool value);
  [[nodiscard]] auto missingIconSize() const -> qreal { return style_.missing_icon_size; }
  void               setMissingIconSize(qreal value);
  [[nodiscard]] auto cardColor() const -> QColor { return style_.card_color; }
  void               setCardColor(const QColor& value);
  [[nodiscard]] auto cardHoverColor() const -> QColor { return style_.card_hover_color; }
  void               setCardHoverColor(const QColor& value);
  [[nodiscard]] auto wellColor() const -> QColor { return style_.well_color; }
  void               setWellColor(const QColor& value);
  [[nodiscard]] auto wellBorderColor() const -> QColor { return style_.well_border_color; }
  void               setWellBorderColor(const QColor& value);
  [[nodiscard]] auto outlineColor() const -> QColor { return style_.outline_color; }
  void               setOutlineColor(const QColor& value);
  [[nodiscard]] auto focusColor() const -> QColor { return style_.focus_color; }
  void               setFocusColor(const QColor& value);
  [[nodiscard]] auto badgeColor() const -> QColor { return style_.badge_color; }
  void               setBadgeColor(const QColor& value);
  [[nodiscard]] auto badgeBorderColor() const -> QColor { return style_.badge_border_color; }
  void               setBadgeBorderColor(const QColor& value);
  [[nodiscard]] auto iconColor() const -> QColor { return style_.icon_color; }
  void               setIconColor(const QColor& value);
  [[nodiscard]] auto mutedIconColor() const -> QColor { return style_.muted_icon_color; }
  void               setMutedIconColor(const QColor& value);
  [[nodiscard]] auto dangerColor() const -> QColor { return style_.danger_color; }
  void               setDangerColor(const QColor& value);
  [[nodiscard]] auto dangerTintColor() const -> QColor { return style_.danger_tint_color; }
  void               setDangerTintColor(const QColor& value);
  [[nodiscard]] auto markTileColor() const -> QColor { return style_.mark_tile_color; }
  void               setMarkTileColor(const QColor& value);
  [[nodiscard]] auto markWaveColor() const -> QColor { return style_.mark_wave_color; }
  void               setMarkWaveColor(const QColor& value);
  [[nodiscard]] auto loadingPhase() const -> qreal { return style_.loading_phase; }
  void               setLoadingPhase(qreal value);
  [[nodiscard]] auto loadingAnimated() const -> bool { return style_.loading_animated; }
  void               setLoadingAnimated(bool value);
  [[nodiscard]] auto hasLoadingTiles() const -> bool { return has_loading_tiles_; }

  [[nodiscard]] auto transitionDuration() const -> int { return transition_duration_; }
  void               setTransitionDuration(int value);
  [[nodiscard]] auto transitionRunning() const -> bool;
  [[nodiscard]] auto changeTransitionLimit() const -> int { return change_transition_limit_; }
  void               setChangeTransitionLimit(int value);
  [[nodiscard]] auto transitionProgress() const -> qreal { return ProgressEase(); }
  [[nodiscard]] auto heldScale() const -> qreal;
  [[nodiscard]] auto heldX() const -> qreal;
  [[nodiscard]] auto heldY() const -> qreal;
  [[nodiscard]] auto heldCaptionOpacity() const -> qreal;
  [[nodiscard]] auto captionFadeDuration() const -> int { return caption_fade_duration_; }
  void               setCaptionFadeDuration(int value);

  /// Tile index (display position) whose tile holds the point of the layer; -1 in a gap.
  [[nodiscard]] Q_INVOKABLE int          indexAt(qreal x, qreal y) const;
  /// Tile index whose tile is nearest to the point of the layer; -1 without tiles.
  [[nodiscard]] Q_INVOKABLE int          nearestIndex(qreal x, qreal y) const;
  /// Grouped view: the offsets k in [0, @p count) whose occurrence @p first + k shows a QML mark
  /// (an edit mark, a stack control, or an element id of @p markedElementIds), for a zoom level
  /// that makes a cell only for those.
  [[nodiscard]] Q_INVOKABLE QVariantList markedOffsets(int first, int count,
                                                       const QVariantMap& markedElementIds) const;
  /// Rectangle of the tile of @p index in layer coordinates (the layout rectangle, without a
  /// running transition); a null rectangle when the tile has no rectangle.
  [[nodiscard]] Q_INVOKABLE QRectF       tileRect(int index) const;
  /// Rectangle of the photo of @p index as the tile draws it, in layer coordinates (the painted
  /// photo of a fitted photo); a null rectangle when the tile draws no photo.
  [[nodiscard]] Q_INVOKABLE QRectF       photoRect(int index) const;
  /// Max edge of the thumbnail whose pixels the tile of @p index draws; 0 when it draws none.
  [[nodiscard]] Q_INVOKABLE int          shownTier(int index) const;
  /// Tile indexes whose tiles are in the view, in order.
  [[nodiscard]] Q_INVOKABLE QVariantList shownIndices() const;
  /// Tile indexes in the view whose tiles wait for their photo: they draw the loading mark or an
  /// empty well, not a photo, the missing-source mark, or the error mark.
  [[nodiscard]] Q_INVOKABLE QVariantList waitingIndices() const;
  /// Max edge of the pin that the layer holds for @p elementId; 0 when it holds none.
  [[nodiscard]] Q_INVOKABLE int          pinnedTier(uint elementId) const;
  /// LibraryModule::thumbnailPinGeneration when the pin of @p elementId was made; -1 for none.
  [[nodiscard]] Q_INVOKABLE int          pinnedGeneration(uint elementId) const;
  /// Element ids that the layer pins.
  [[nodiscard]] Q_INVOKABLE QVariantList pinnedElementIds() const;
  /// Rectangle of the tile of @p index as it is drawn now, with a running transition; a null
  /// rectangle when the tile has no rectangle.
  [[nodiscard]] Q_INVOKABLE QRectF       drawnRect(int index) const;
  /// What the tile of @p index draws: `{elementId, itemLoaded, photo, tier, loading, missing,
  /// error, deleteMark, selected}` (the photo, booleans, and the max edge of the drawn photo).
  /// `itemLoaded` is false while the photo page of the tile is not read: the tile shows the
  /// loading mark.
  [[nodiscard]] Q_INVOKABLE QVariantMap  tileState(int index) const;

  /// Grouped view: photo row @p row shows the occurrences [@p firstOccurrence,
  /// firstOccurrence + @p count). A count of 0 removes the row.
  Q_INVOKABLE void                   setSectionRow(QQuickItem* row, int firstOccurrence, int count);
  Q_INVOKABLE void                   removeSectionRow(QQuickItem* row);

  /// Record the drawn rectangle of each tile in the view (see the class description).
  Q_INVOKABLE void                   captureTiles();
  /// Recorded rectangle of the tile of the occurrence key @p key in layer coordinates; undefined
  /// when no tile of the key was recorded.
  [[nodiscard]] Q_INVOKABLE QVariant capturedRect(const QString& key) const;
  /// The recorded tiles in index order: `{key, elementId, index, x, y, width, height}`.
  [[nodiscard]] Q_INVOKABLE QVariantList recordedTiles() const;
  /// Move the tiles from the recorded rectangles: @p zoom true for a zoom step, false for an
  /// in-place change. Returns false when the change shows without a transition.
  Q_INVOKABLE bool                       startTransition(bool zoom);
  /// End a running transition: every tile at its new rectangle.
  Q_INVOKABLE void                       finishTransition();
  /// Zoom: keep the drawn tiles of this moment as held layers, before the layout changes. A
  /// first step of a run holds the captions with their opacity @p captionOpacity.
  Q_INVOKABLE void                       captureZoom(qreal captionOpacity);
  /**
   * @brief Zoom the held layers and the tiles of the new layout about a focus point.
   *
   * @param focusX, focusY The focus point in layer coordinates.
   * @param scale The size of a tile of the new layout over its size in the layout of
   *        captureZoom (the cell width or the row height ratio).
   * @return False when the new layout shows at once (no duration, no held tile).
   */
  Q_INVOKABLE bool                       startZoom(qreal focusX, qreal focusY, qreal scale);

 signals:
  void libraryChanged();
  void layoutChanged();
  void geometryChanged();
  void pinsChanged();
  void stateChanged();
  void styleChanged();
  void loadingPhaseChanged();
  void hasLoadingTilesChanged();
  void transitionChanged();
  void transitionProgressChanged();
  void heldLayerChanged();
  /// The tiles in the view changed their photos or their pixels.
  void tilesChanged();

 protected:
  auto updatePaintNode(QSGNode* old_node, UpdatePaintNodeData* data) -> QSGNode* override;
  void geometryChange(const QRectF& new_geometry, const QRectF& old_geometry) override;
  void releaseResources() override;
  void itemChange(ItemChange change, const ItemChangeData& value) override;

 public:
  /// The look values that the material reads.
  struct Style {
    bool   card_mode         = true;
    bool   fit_photo         = true;
    bool   compact_marks     = false;
    bool   loading_animated  = true;
    qreal  well_inset        = 8.0;
    qreal  text_height       = 0.0;
    qreal  text_gap          = 0.0;
    qreal  min_well_height   = 1.0;
    qreal  photo_inset       = 0.0;
    qreal  card_radius       = 0.0;
    qreal  well_radius       = 0.0;
    qreal  well_border_width = 0.0;
    qreal  photo_radius      = 0.0;
    qreal  missing_icon_size = 24.0;
    qreal  loading_phase     = 0.0;
    QColor card_color{};
    QColor card_hover_color{};
    QColor well_color{};
    QColor well_border_color{};
    QColor outline_color{};
    QColor focus_color{};
    QColor badge_color{};
    QColor badge_border_color{};
    QColor icon_color{};
    QColor muted_icon_color{};
    QColor danger_color{};
    QColor danger_tint_color{};
    QColor mark_tile_color{};
    QColor mark_wave_color{};
  };

  /// One tile: its index, its rectangle in layer coordinates, whether it is in the view, and
  /// whether it is in the prefetch rows only (not drawn).
  struct Tile {
    int    index = -1;
    QRectF rect{};
    bool   in_view  = false;
    bool   prefetch = false;
  };

  /// The display pixels of one photo that the layer draws.
  struct ShownPixels {
    uint32_t tier     = 0;
    quint64  revision = 0;
    QSize    size{};
  };

 private:
  /// A pin that the layer holds.
  struct HeldPin {
    image_id_t               image_id   = 0;
    uint32_t                 max_edge   = 0;
    int                      generation = -1;
    ThumbnailRequestPriority priority   = ThumbnailRequestPriority::kVisible;
  };
  /// A photo that the tiles of the pinned rows want pinned, in the order of its request.
  struct WantedPin {
    sl_element_id_t          element  = 0;
    image_id_t               image_id = 0;
    ThumbnailRequestPriority priority = ThumbnailRequestPriority::kVisible;
  };
  /// A tile moving from its recorded rectangle: the offset and the scale of its new rectangle at
  /// the start (a move transition).
  struct TileMove {
    qreal dx      = 0.0;
    qreal dy      = 0.0;
    qreal scale_x = 1.0;
    qreal scale_y = 1.0;
    qreal opacity = 1.0;
  };
  /// A recorded tile without a new rectangle in the view.
  struct LeavingTile {
    sl_element_id_t element = 0;
    QRectF          from{};
    QRectF          to{};
  };
  struct RecordedTile {
    int             index   = -1;
    sl_element_id_t element = 0;
    QRectF          rect{};
    bool            on_screen = false;
  };
  /// Uniform scale and offset of a zoom layer: x' = scale * x + dx, y' = scale * y + dy.
  struct ZoomTransform {
    qreal scale = 1.0;
    qreal dx    = 0.0;
    qreal dy    = 0.0;

    /// The transform that scales by @p k about @p focus.
    [[nodiscard]] static auto About(const QPointF& focus, qreal k) -> ZoomTransform {
      return {k, focus.x() * (1.0 - k), focus.y() * (1.0 - k)};
    }
    [[nodiscard]] auto Map(const QRectF& rect) const -> QRectF {
      return {rect.x() * scale + dx, rect.y() * scale + dy, rect.width() * scale,
              rect.height() * scale};
    }
    /// This transform after @p first.
    [[nodiscard]] auto After(const ZoomTransform& first) const -> ZoomTransform {
      return {scale * first.scale, scale * first.dx + dx, scale * first.dy + dy};
    }
  };
  /// A tile of a held layer: its photo, its drawn rectangle, and its well and photo frame in the
  /// tile coordinates of its own size (the look of the layout it was drawn with).
  struct HeldTile {
    sl_element_id_t element = 0;
    QRectF          drawn{};
    QSizeF          size{};
    QRectF          well{};
    QRectF          frame{};
  };
  struct HeldLayer {
    std::vector<HeldTile> tiles;
    qreal                 opacity = 1.0;
  };
  /// The focus point and the scale of a running zoom step.
  struct ZoomStep {
    QPointF focus{};
    qreal   scale = 1.0;
  };
  struct SectionRow {
    QPointer<QQuickItem> item;
    int                  first = 0;
    int                  count = 0;
  };
  struct PixelRequest {
    uint32_t tier     = 0;
    quint64  revision = 0;
  };

  [[nodiscard]] auto Library() const -> LibraryModule*;
  /// The tiles of the view, and with @p with_prefetch the tiles of the prefetch rows. A zoom to
  /// larger tiles adds the rows that the smaller new layout shows at its start (in_view false).
  [[nodiscard]] auto CollectTiles(bool with_prefetch) const -> std::vector<Tile>;
  /// Prefetch rows above and below the view for the scroll direction.
  [[nodiscard]] auto PrefetchRowsAbove() const -> int;
  [[nodiscard]] auto PrefetchRowsBelow() const -> int;
  /// The order of the pin of @p tile: 0 in the view, 1 ahead of it, 2 behind it.
  [[nodiscard]] auto PinRank(const Tile& tile) const -> int;
  [[nodiscard]] auto TileOf(int index) const -> std::optional<Tile>;
  [[nodiscard]] auto ElementAt(int index) const -> sl_element_id_t;
  [[nodiscard]] auto OccurrenceKeyAt(int index) const -> QString;
  /// Well and photo frame of a tile of size @p size, in tile coordinates.
  [[nodiscard]] auto WellRect(const QSizeF& size) const -> QRectF;
  [[nodiscard]] auto PhotoFrame(const QSizeF& size) const -> QRectF;
  /// Painted photo of pixels of @p pixel_size in @p frame (fit or fill), and the part of the
  /// pixels that it shows (normalized).
  void               PaintedPhoto(const QRectF& frame, const QSize& pixel_size, QRectF* painted,
                                  QRectF* source) const;

  void               ScheduleRefresh();
  /// Pins, pixel reads, and the drop of unused pixels for the tiles of the pinned rows.
  void               Refresh();
  /// Release the pins that @p wanted does not hold; with @p add_pins, pin @p wanted in its order
  /// and give each held pin its priority.
  void               SyncPins(const std::vector<WantedPin>& wanted, bool add_pins);
  void               ReleaseAllPins();
  void               RequestPixels(sl_element_id_t element, uint32_t tier, quint64 revision);
  void OnPixelsReady(sl_element_id_t element, uint32_t tier, quint64 revision, QImage image);
  void DropPixels(sl_element_id_t element);
  void SetHasLoadingTiles(bool value);
  void ConnectLibrary();
  void EndTransition();
  /// Progress of the running transition in time, in [0, 1]; 1 without a transition.
  [[nodiscard]] auto Progress() const -> qreal;
  [[nodiscard]] auto ProgressEase() const -> qreal;
  /// Zoom: the transform and the opacity of the tiles of the layout, and the transform and the
  /// opacity factor of the held layers, at this moment (identity and 1 without a zoom).
  [[nodiscard]] auto LiveZoom() const -> ZoomTransform;
  [[nodiscard]] auto LiveZoomOpacity() const -> qreal;
  [[nodiscard]] auto HeldZoom() const -> ZoomTransform;
  [[nodiscard]] auto HeldZoomOpacity() const -> qreal;
  /// Zoom: the transform of the caption layer since its captureZoom.
  [[nodiscard]] auto CaptionTransform() const -> ZoomTransform;
  /// Drawn rectangle and opacity of a tile of the layout, with a running transition.
  [[nodiscard]] auto DrawnRectOf(const Tile& tile) const -> std::pair<QRectF, qreal>;
  void               ClearZoom();
  template <typename T>
  void                                              SetStyleValue(T& field, const T& value);

  QPointer<QObject>                                 library_;
  std::vector<QMetaObject::Connection>              library_connections_;
  QPointer<LibraryGridLayoutModel>                  layout_;
  std::vector<QMetaObject::Connection>              layout_connections_;
  bool                                              section_rows_   = false;
  qreal                                             content_x_      = 0.0;
  qreal                                             content_y_      = 0.0;
  qreal                                             cell_width_     = 0.0;
  qreal                                             cell_height_    = 0.0;
  qreal                                             cell_margin_    = 0.0;
  int                                               pin_max_edge_   = 256;
  bool                                              pins_suspended_       = false;
  int                                               prefetch_rows_ahead_  = 2;
  int                                               prefetch_rows_behind_ = 1;
  /// Direction of the last scroll: 1 down (contentY grows), -1 up.
  int                                               scroll_direction_     = 1;
  bool                                              scroll_dragging_      = false;
  /// Runs from the last move of the view during a scroll bar drag (kDragRestMs).
  QTimer                                            drag_rest_timer_;
  int                                               hovered_index_  = -1;
  int                                               focused_index_  = -1;
  Style                                             style_{};
  bool                                              has_loading_tiles_ = false;
  std::vector<SectionRow>                           section_rows_list_;

  bool                                              refresh_pending_ = false;
  std::unordered_map<sl_element_id_t, HeldPin>      held_pins_;
  /// Pixels that the layer draws, and the pixels that wait for their upload.
  std::unordered_map<sl_element_id_t, ShownPixels>  shown_;
  std::unordered_map<sl_element_id_t, QImage>       pending_uploads_;
  std::vector<sl_element_id_t>                      pending_drops_;
  std::unordered_map<sl_element_id_t, PixelRequest> pixel_requests_;
  /// Photos of the pinned rows and of a running transition: their pixels stay.
  std::unordered_set<sl_element_id_t>               tracked_;
  /// Workers of the pixel reads; the destructor waits for them.
  QThreadPool                                       pixel_pool_;

  // Transition.
  std::unordered_map<QString, RecordedTile>         recorded_;
  std::optional<ClassicGridLayout>                  recorded_grid_;
  qreal                                             recorded_content_y_ = 0.0;
  qreal                                             recorded_content_x_ = 0.0;
  std::unordered_map<int, TileMove>                 moves_by_index_;
  std::vector<LeavingTile>                          leaving_;
  QVariantAnimation                                 transition_;
  int                                               transition_duration_     = 280;
  int                                               change_transition_limit_ = 48;

  // Zoom (#1551).
  std::vector<HeldLayer>                            held_layers_;
  std::optional<ZoomStep>                           zoom_;
  /// Scale of the tiles of the layout at captureZoom, for the scale of the next step.
  qreal                                             captured_live_scale_ = 1.0;
  /// The caption layer: held since the first step of a run, its transform before the running
  /// step, and the opacity of its captions at the start of the running step.
  bool                                              held_captions_       = false;
  ZoomTransform                                     caption_base_{};
  qreal                                             caption_opacity_       = 0.0;
  int                                               caption_fade_duration_ = 90;
};

/// Register LibraryTileLayer as `Alcedo.Main 1.0 LibraryTileLayer`.
void RegisterLibraryTileLayerQmlType();

}  // namespace alcedo::ui
