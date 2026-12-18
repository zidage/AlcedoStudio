import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts
import Alcedo.Main 1.0

// Flat (ungrouped) Library photo area. Two layouts show the photos of
// LibraryModule.displayModel; LibraryViewPreferences.gridLayout selects one:
//
// - "classic": 3:2 cards in fixed cells with a column count per zoom level (ClassicThumbnailCard).
// - "justified": rows of one photo height that fill the view width (JustifiedThumbnailTile). The
//   tile width follows the aspect ratio of the photo.
//
// One LibraryGridLayoutModel lays out both layouts and gives the delegate slots of the rows in
// the view. One LibraryTileLayer (#1550) draws the photo of every tile and owns the thumbnail
// pins of the tiles; the delegates hold the captions, the stars, the color label dots, the edit
// mark, and the stack control. A zoom level without text (14 columns) makes a delegate only for
// a photo with a QML mark (an edit mark, a stack control, a source-changed mark).
//
// Both layouts use one input overlay (selection, rubber band, stars, context menu, wheel), one
// scroll bar, and the same geometry functions (layoutRect, cardIndexAt, delegateForIndex, ...).
//
// Folder section (issue #1009): the child folders of the shown folder (folderSectionRows) stand
// in a LibraryFolderSection above the first row. Its height is topInset: the view scrolls from
// -topInset, so the section scrolls with the photos, and the layout coordinates of the photos
// stay as they are.
//
// Zoom (#1551): a new zoom level is applied in one synchronous step (applyZoomTransition). The
// tile under the pointer (Ctrl+wheel) or at the view centre keeps its point at the same height
// on the screen. The tile layer keeps the drawn tiles of that moment and zooms them about the
// focus point while they fade out; the tiles of the new layout zoom from the same point into
// place and fade in (LibraryTileLayer captureZoom and startZoom). One animation of the tile layer
// drives it. The delegates keep their slots and the look of the level before the step
// (LibraryGridLayoutModel.holdSlots, captionZoomLevel): they move with the held tiles and fade
// out, and when the step ends they take the new layout and fade in. A zoom step during an
// animation starts from what is drawn at that moment. The thumbnails of the new tier are
// requested when the animation ends.
Item {
    id: root
    property var sourceChangedEntries: ({})
    objectName: "thumbnailGridView"
    clip: true
    readonly property color cardBg: appTheme.cardSurfaceColor
    readonly property color cardBgHover: appTheme.hoverColor
    readonly property color cardMuted: appTheme.textMutedColor
    readonly property color cardText: appTheme.textColor
    // Surface behind the justified tiles (the Library browser panel); the ring of the color
    // label dots in their caption.
    readonly property color justifiedCanvasColor: appTheme.glassPanelColor
    readonly property color cardDanger: appTheme.dangerColor
    readonly property color cardDangerTint: appTheme.dangerTintColor
    readonly property int dataFontWeight: 500
    readonly property real dataLetterSpacing: -0.2

    // The library selection (LibrarySelection). A delegate asks it for its own photo.
    readonly property var occurrences: appModules.library.displayModel
    readonly property var selection: appModules.library.selection
    property var exportQueueById: ({})

    // ── Folder section ──
    // Rows of FolderController.folders for the child folders of the shown folder, in the order
    // of the Collections tree; empty hides the section.
    property var folderSectionRows: []
    // Height of the folder section above the first row: the scroll range starts this much above
    // the first row.
    readonly property real topInset: folderSection.visible ? folderSection.height : 0
    property real _appliedTopInset: 0

    // ── Layout ──
    // "classic" or "justified" (LibraryViewPreferences.gridLayout).
    property string layoutMode: appModules.libraryView ? appModules.libraryView.gridLayout
                                                       : "classic"
    // The layout that the view shows; it follows layoutMode in onLayoutModeChanged, which
    // keeps the first shown photo at the top.
    property bool _layoutJustified: false
    readonly property bool justified: _layoutJustified
    // The scrolled view of the photos: contentX, contentY, originY, and contentHeight.
    readonly property Item view: scroller
    readonly property Item inputOverlay: overlay
    readonly property alias tileLayer: tileLayer
    readonly property alias layoutModel: layoutModel

    // ── Zoom control ──
    // zoomLevel maps to column counts: 2, 3, 4, 5, 6, 8, 11, 14
    readonly property var zoomColumns: [2, 3, 4, 5, 6, 8, 11, 14]
    // resolution tiers per zoom level (max edge px): 2048, 1024, 1024, 512, 512, 256, 256, 256
    readonly property var zoomResolutionEdges: [2048, 1024, 1024, 512, 512, 256, 256, 256]
    // Target photo height of a justified row per zoom level.
    readonly property var justifiedRowHeights: [480, 360, 280, 220, 180, 140, 104, 80]
    readonly property int zoomLevelCount: zoomColumns.length
    property int zoomLevel: 4  // default: 6 columns
    property bool zoomAdjusting: false
    property bool _zoomReady: false
    property int committedZoomLevel: Math.max(0, Math.min(zoomLevelCount - 1, zoomLevel))
    // True during a zoom step: the tile layer changes no pin until the step settles.
    property bool thumbnailBindingSuspended: false
    property real pendingSelectRequest: 0
    property bool pendingSelectAdditive: false
    property int selectionAnchorIndex: -1
    // Zoom level of the shown layout and of the tile layer. applyZoomTransition sets it after
    // the drawn tiles are kept, so the layout sizes change together with the layout.
    property int _layoutZoomLevel: 4
    // Zoom level of the delegates (the captions, the marks, and their look). It follows
    // _layoutZoomLevel when a zoom step ends, so a step changes no delegate while it animates.
    property int captionZoomLevel: 4

    readonly property int columns: zoomColumns[Math.min(_layoutZoomLevel, zoomLevelCount - 1)]
    readonly property int desiredMaxEdge: zoomResolutionEdges[Math.min(committedZoomLevel, zoomLevelCount - 1)]
    // ── Look of the delegates (captionZoomLevel) ──
    readonly property int captionColumns: zoomColumns[Math.min(captionZoomLevel,
                                                               zoomLevelCount - 1)]
    readonly property bool compactText: captionColumns >= 8
    readonly property bool hideMetadata: captionColumns >= 8
    readonly property bool hideAllText: captionColumns >= 14
    // 2 to 6 columns: the card stars are a control. At 8 and 11 columns a star is too small to
    // hit, so the stars are display only and a click on them selects the card.
    readonly property bool starsInteractive: captionColumns <= 6
    readonly property int cardInset: cardInsetForColumns(captionColumns)
    readonly property int delegateGap: delegateGapForColumns(captionColumns)
    readonly property int textAreaHeight: textAreaHeightForColumns(captionColumns)
    readonly property int titleFontSize: captionColumns >= 11 ? 9 : (captionColumns >= 8 ? 10 : 12)
    readonly property int metadataFontSize: captionColumns >= 8 ? 8 : 10
    // File name line below a justified tile.
    readonly property real tileCaptionHeight: justifiedCaptionHeightForColumns(captionColumns)
    readonly property bool justifiedDetailsEnabled: !hideAllText
    // ── Justified layout (_layoutZoomLevel) ──
    // The target photo height, the file name line below the photo, and the gap between tiles
    // and rows.
    readonly property real justifiedRowHeight: justifiedRowHeights[Math.min(_layoutZoomLevel,
                                                                            zoomLevelCount - 1)]
    readonly property real justifiedCaptionHeight: justifiedCaptionHeightForColumns(columns)
    readonly property real justifiedSpacing: cardInsetForColumns(columns)
    // Pointer targets of the input overlay, read by the delegates.
    readonly property int hoveredCardIndex: overlay.hoveredIndex
    readonly property int hoveredCardStar: overlay.hoveredStar
    readonly property int hoveredEditMarkIndex: overlay.hoveredEditMarkIndex

    property bool _zoomLayoutAnimating: false
    // The pins of the new tier wait for the end of the zoom animation.
    property bool _resumeAfterZoom: false
    // Scroll position of the delegates while their slots are held (the position of the first
    // step of a run).
    property real _heldContentX: 0
    property real _heldContentY: 0
    readonly property bool _captionsHeld: layoutModel.slotsHeld
    // Opacity of the delegates: the held captions follow the tile layer; after a zoom step the
    // delegates of the new layout fade in (captionFadeIn).
    property real _captionFadeIn: 1
    readonly property real captionOpacity: _captionsHeld ? tileLayer.heldCaptionOpacity
                                                         : (_zoomLayoutAnimating ? 0 : _captionFadeIn)
    readonly property int captionFadeInDuration: appTheme.reduceMotion ? 0 : 150
    // Focus point of the next zoom step in viewport coordinates; -1 is the view centre.
    property real _zoomFocusX: -1
    property real _zoomFocusY: -1
    // Ctrl+wheel angle not yet used for a zoom step (a touchpad sends small steps).
    property real _zoomWheelAngle: 0
    property int _layoutRequestId: 0
    property int _pendingLayoutRequestId: 0
    readonly property int zoomSettleDelay: 90
    readonly property int thumbnailResumeDelay: 150
    readonly property int delegateReflowDuration: appTheme.reduceMotion ? 0 : 280
    // In-place change of the shown photos (an import or a delete): the tiles before the change,
    // recorded on libraryChangeAboutToApply. While a change animates, the tiles slide from their
    // old viewport positions.
    property var _changeCapture: null
    property bool _changeLayoutAnimating: false
    // True while the view width follows the collections sidebar fold. The relayout waits for the
    // final size.
    property bool geometryAnimating: false
    // When more tiles than this appear or disappear in the view, the change is shown without
    // animation; the scroll anchor stays.
    readonly property int changeAnimationLimit: 48

    signal imageSelectionChanged(int elementId, int imageId, string fileName, bool isHdr,
                                 bool selected)
    signal replaceSelection(var items)
    // A star click on the card of @p item (2 to 6 columns): rate that photo only.
    signal ratingRequested(var item, int rating)
    signal imageFocused(var item, int index)
    signal contextMenuRequested(var item, real sceneX, real sceneY)
    signal zoomChanged(int zoomLevel)
    // Ctrl+wheel asks the owner for a zoom level, so an owner binding of zoomLevel stays. The
    // view sets zoomLevel itself only when the owner did not.
    signal zoomLevelRequested(int zoomLevel)
    // A click on the tile of child folder @p folderId (ui id of FolderController).
    signal folderActivated(int folderId)

    function semanticTagTitle(rawTag) {
        const normalized = rawTag === undefined || rawTag === null
                ? ""
                : String(rawTag).trim().replace(/\s+/g, " ").toLowerCase()
        if (normalized.length === 0) {
            return ""
        }

        const displayNames = {
            "black and white": qsTr("Black & White"),
            "food and drink": qsTr("Food & Drink")
        }
        if (displayNames[normalized]) {
            return displayNames[normalized]
        }

        const smallWords = {
            "and": true,
            "of": true,
            "or": true
        }
        const words = normalized.split(" ")
        for (let i = 0; i < words.length; ++i) {
            const word = words[i]
            if (word.length === 0) {
                continue
            }
            if (i > 0 && smallWords[word]) {
                continue
            }
            words[i] = word.charAt(0).toUpperCase() + word.slice(1)
        }
        return words.join(" ")
    }

    function semanticTagsDisplayText(rawTags) {
        const text = rawTags === undefined || rawTags === null ? "" : String(rawTags).trim()
        if (text.length === 0) {
            return ""
        }

        const parts = []
        const seen = ({})
        const rawParts = text.split(",")
        for (let i = 0; i < rawParts.length; ++i) {
            const title = semanticTagTitle(rawParts[i])
            const key = title.toLowerCase()
            if (title.length === 0 || seen[key]) {
                continue
            }
            seen[key] = true
            parts.push(title)
        }
        if (parts.length === 0) {
            return ""
        }

        return parts.slice(0, 3).join(" / ")
    }

    Component.onCompleted: {
        _appliedTopInset = topInset
        committedZoomLevel = root.clampedZoomLevel(zoomLevel)
        _layoutZoomLevel = committedZoomLevel
        captionZoomLevel = committedZoomLevel
        _layoutJustified = layoutMode === "justified"
        _zoomReady = true
        root.applyGeometry()
        root.relayoutAndClamp()
    }

    onZoomLevelChanged: {
        const clamped = root.clampedZoomLevel(zoomLevel)
        if (!_zoomReady) {
            committedZoomLevel = clamped
            _layoutZoomLevel = clamped
            captionZoomLevel = clamped
            return
        }
        root.zoomChanged(clamped)
        const focusX = _zoomFocusX >= 0 ? _zoomFocusX : scroller.width * 0.5
        const focusY = _zoomFocusY >= 0 ? _zoomFocusY : scroller.height * 0.5
        _zoomFocusX = -1
        _zoomFocusY = -1
        if (clamped === _layoutZoomLevel) {
            return
        }
        root.beginThumbnailBindingSuspension()
        root.applyZoomTransition(clamped, focusX, focusY)
        if (zoomAdjusting) {
            zoomCommitTimer.stop()
            return
        }
        zoomCommitTimer.restart()
    }
    onZoomAdjustingChanged: {
        if (!_zoomReady || zoomAdjusting || !thumbnailBindingSuspended) {
            return
        }
        root.finishZoomCommit()
    }
    onLayoutModeChanged: root.applyLayoutMode()
    // A view at the top shows the whole new section; elsewhere the position is clamped.
    onTopInsetChanged: {
        const atTop = scroller.contentY <= -_appliedTopInset + 0.5
        _appliedTopInset = topInset
        if (atTop) {
            scroller.contentY = -topInset
        } else {
            root.clampContentY()
        }
    }
    onWidthChanged: root.applyGeometry()
    onHeightChanged: root.clampContentY()
    // The fold ends: one relayout for the final size, at once. A relayout queued by the last frame
    // is cancelled.
    onGeometryAnimatingChanged: {
        if (geometryAnimating) {
            return
        }
        relayoutAndClampTimer.stop()
        root.applyGeometry()
        root.clampContentY()
    }

    function modelCount() {
        return root.occurrences.count
    }

    function modelTotalCount() {
        return Math.max(modelCount(), root.occurrences.totalCount)
    }

    function clampedZoomLevel(nextZoomLevel) {
        return Math.max(0, Math.min(zoomLevelCount - 1, nextZoomLevel))
    }

    function visualColumnsForZoomLevel(level) {
        return zoomColumns[root.clampedZoomLevel(level)]
    }

    function cardInsetForColumns(columnCount) {
        return columnCount >= 11 ? 4 : (columnCount >= 8 ? 6 : 8)
    }

    function delegateGapForColumns(columnCount) {
        return columnCount >= 11 ? 4 : (columnCount >= 8 ? 6 : 12)
    }

    // Caption height of a classic card: the file name, camera, and date lines (2 to 6 columns),
    // one line (8 and 11 columns), or none (14 columns).
    function textAreaHeightForColumns(columnCount) {
        if (columnCount >= 14) {
            return 0
        }
        return columnCount >= 8 ? 18 : 50
    }

    // File name line below a justified tile: none at 14 columns.
    function justifiedCaptionHeightForColumns(columnCount) {
        return columnCount >= 14 ? 0 : (columnCount >= 8 ? 16 : 22)
    }

    // Classic cell geometry of a zoom level for the current view width.
    function metricsForZoomLevel(level) {
        const visualCols = root.visualColumnsForZoomLevel(level)
        const inset = root.cardInsetForColumns(visualCols)
        const gap = root.delegateGapForColumns(visualCols)
        const textHeight = root.textAreaHeightForColumns(visualCols)
        const cellW = Math.max(72, Math.floor(root.width / visualCols))
        const cellH = Math.max(64, Math.round((cellW - inset * 2) * 2 / 3
                                              + textHeight
                                              + inset * 2
                                              + gap))
        return {
            visualCols: visualCols,
            cols: Math.max(1, Math.floor(root.width / cellW)),
            cellW: cellW,
            cellH: cellH,
            delegateGap: gap
        }
    }
    readonly property var classicMetrics: metricsForZoomLevel(_layoutZoomLevel)

    function beginThumbnailBindingSuspension() {
        resumeThumbnailBindingTimer.stop()
        _resumeAfterZoom = false
        thumbnailBindingSuspended = true
    }

    // ── Geometry of the shown layout ──
    // Layout coordinates: x from the left of the content, y from the top of the first row.

    // Rectangle of the tile of photo @p index in layout coordinates, or null when the layout has
    // no tile for it (a justified photo that is not loaded).
    function layoutRect(index) {
        if (index < 0) {
            return null
        }
        const r = layoutModel.tileRect(index)
        return r.width > 0 ? { x: r.x, y: r.y, w: r.width, h: r.height } : null
    }

    function layoutReady() {
        if (scroller.width <= 0 || scroller.height <= 0) {
            return false
        }
        return layoutModel.layoutRowCount > 0
    }

    // Photo whose tile holds the viewport point; -1 in a gap.
    function cardIndexAt(viewX, viewY) {
        return layoutModel.indexAt(viewX + scroller.contentX, viewY + scroller.contentY)
    }

    // Photo whose tile is nearest to the viewport point; -1 without photos.
    function nearestCardIndexAt(viewX, viewY) {
        return layoutModel.nearestIndex(viewX + scroller.contentX, viewY + scroller.contentY)
    }

    // The delegate of photo @p index; null for a photo without a delegate.
    function delegateForIndex(index) {
        if (index < 0) {
            return null
        }
        const slot = layoutModel.slotOfIndex(index)
        return slot >= 0 && slot < repeater.count ? repeater.itemAt(slot) : null
    }

    // The created photo delegates of the shown layout (not the empty slots).
    function photoDelegates() {
        const cards = []
        for (let i = 0; i < repeater.count; ++i) {
            const card = repeater.itemAt(i)
            if (card && card.photoIndex >= 0) {
                cards.push(card)
            }
        }
        return cards
    }

    function rowPitch() {
        return _layoutJustified ? justifiedRowHeight + justifiedCaptionHeight + justifiedSpacing
                                : layoutModel.cellHeight
    }

    function rowTopOfIndex(index) {
        return layoutModel.rowTopOfIndex(index)
    }

    // Exposed for library view-state restore across workspace Loader teardown.
    readonly property real contentX: scroller.contentX
    readonly property real contentY: scroller.contentY
    function restoreContentY(y) {
        if (y === undefined || y === null) {
            return
        }
        scroller.contentY = clampYForHeight(layoutContentHeight(), Number(y))
    }

    // Put the requested image at the first visible Library row. The content height is
    // estimated from the complete model count, so this stays correct while thumbnail pages are
    // still being appended. A justified photo that is not loaded yet loads its page first;
    // the caller asks again when the page arrives.
    function scrollToIndexAtTop(index) {
        const total = root.modelTotalCount()
        if (total <= 0 || scroller.width <= 0 || scroller.height <= 0) {
            return false
        }
        const clampedIndex = Math.max(0, Math.min(total - 1, Number(index)))
        if (_layoutJustified) {
            if (clampedIndex >= root.modelCount()) {
                appModules.library.LoadThumbnailsThroughIndex(clampedIndex)
                return false
            }
        } else if (layoutModel.cellHeight <= 0) {
            return false
        }
        const targetY = root.rowTopOfIndex(clampedIndex)
        scroller.contentY = root.clampYForHeight(root.layoutContentHeight(), targetY)
        root.maybeLoadMoreThumbnails()
        return true
    }

    function scrollToElementAtTop(elementId) {
        if (!appModules.library || !root.occurrences) {
            return false
        }
        const index = root.occurrences.rowByElementId(Number(elementId))
        return index >= 0 ? root.scrollToIndexAtTop(index) : false
    }

    function finishZoomCommit() {
        if (!_zoomReady) {
            return
        }
        committedZoomLevel = root.clampedZoomLevel(zoomLevel)
        root.clampContentY()
        resumeThumbnailBindingTimer.restart()
    }

    // The zoom settled: the tile layer changes the pins of all its tiles in one pass. During the
    // zoom animation the tiles keep the tier they show; the pins change when it ends.
    function resumeThumbnailBindings() {
        if (_zoomLayoutAnimating) {
            _resumeAfterZoom = true
            return
        }
        _resumeAfterZoom = false
        thumbnailBindingSuspended = false
        root.clampContentY()
        loadMoreThumbnailTimer.restart()
    }

    function effectiveColumnCount() {
        return _layoutJustified ? 1 : layoutModel.classicColumnCount
    }

    function estimatedContentHeight() {
        return layoutModel.contentHeight
    }

    function loadedContentHeight() {
        return layoutModel.loadedHeight
    }

    function layoutContentHeight() {
        return estimatedContentHeight()
    }

    function maxContentY() {
        return maxContentYForHeight(layoutContentHeight(), scroller.originY)
    }

    // The scroll range runs from originY - topInset (the top of the folder section) to the
    // end of the rows.
    function maxContentYForHeight(contentHeight, originY) {
        return originY + Math.max(-root.topInset, contentHeight - scroller.height)
    }

    function clampYForHeight(contentHeight, contentY, originY) {
        const origin = originY === undefined ? scroller.originY : originY
        return Math.max(origin - root.topInset,
                        Math.min(maxContentYForHeight(contentHeight, origin), contentY))
    }

    // True while a part of the folder section is in the view.
    function folderSectionShown() {
        return root.topInset > 0 && scroller.contentY < scroller.originY - 0.5
    }

    function clampContentY() {
        scroller.contentY = clampYForHeight(layoutContentHeight(), scroller.contentY)
    }

    function scrollBy(deltaY) {
        scroller.contentY = clampYForHeight(layoutContentHeight(), scroller.contentY + deltaY)
    }

    function relayoutAndClamp() {
        _pendingLayoutRequestId = ++_layoutRequestId
        relayoutAndClampTimer.restart()
    }

    function finishRelayoutAndClamp() {
        if (_pendingLayoutRequestId !== _layoutRequestId) {
            return
        }
        root.clampContentY()
    }

    // Lay out the shown layout for the current width and zoom level, and the other layout for
    // the same values. The photo @p anchorIndex keeps the point at @p anchorFraction of its
    // height at viewport height @p anchorY. Returns the new content position of the shown layout.
    function applyLayoutGeometry(anchorIndex, anchorFraction, anchorY) {
        const m = root.classicMetrics
        if (_layoutJustified) {
            layoutModel.setClassicGeometry(root.width, m.cellW, m.cellH, m.delegateGap)
            return layoutModel.setGeometryAnchored(
                root.width, root.justifiedRowHeight, root.justifiedSpacing,
                root.justifiedCaptionHeight, anchorIndex, anchorFraction, anchorY)
        }
        layoutModel.setGeometry(root.width, root.justifiedRowHeight, root.justifiedSpacing,
                                root.justifiedCaptionHeight)
        return layoutModel.setClassicGeometryAnchored(root.width, m.cellW, m.cellH, m.delegateGap,
                                                      anchorIndex, anchorFraction, anchorY)
    }

    // The layout for the current width and zoom level. The photo at the top of the view keeps
    // its place; a shown folder section keeps its position.
    function applyGeometry() {
        if (!_zoomReady) {
            return
        }
        const sectionY = root.folderSectionShown() ? scroller.contentY : null
        const anchor = root.layoutReady() ? root.nearestCardIndexAt(0, 0) : -1
        let fraction = 0
        if (anchor >= 0) {
            const r = layoutModel.tileRect(anchor)
            fraction = r.height > 0 ? (scroller.contentY - r.y) / r.height : 0
        }
        scroller.contentY = root.applyLayoutGeometry(anchor, fraction, 0)
        if (sectionY !== null) {
            scroller.contentY = root.clampYForHeight(root.layoutContentHeight(), sectionY)
        }
    }

    // Show the layout that layoutMode names. The first shown photo stays at the top.
    function applyLayoutMode() {
        const wantJustified = layoutMode === "justified"
        if (!_zoomReady) {
            _layoutJustified = wantJustified
            return
        }
        if (wantJustified === _layoutJustified) {
            return
        }
        // A shown folder section stays at the same place; otherwise the first shown photo does.
        const sectionOffset = root.folderSectionShown() ? scroller.contentY : null
        const topIndex = root.layoutReady() ? root.nearestCardIndexAt(0, 0) : -1
        root.finishActiveZoomLayoutAnimations()
        root.finishChangeAnimations()
        overlay.hoveredIndex = -1
        _layoutJustified = wantJustified
        root.applyLayoutGeometry(-1, 0, 0)
        if (sectionOffset !== null) {
            scroller.contentY = root.clampYForHeight(root.layoutContentHeight(), sectionOffset)
        } else if (topIndex >= 0) {
            root.scrollToIndexAtTop(topIndex)
        } else {
            root.clampContentY()
        }
    }

    function setZoomLevelAt(nextZoomLevel, focusViewportY, focusViewportX) {
        const clamped = root.clampedZoomLevel(nextZoomLevel)
        if (clamped === zoomLevel) {
            return
        }
        _zoomFocusY = focusViewportY === undefined ? -1 : Math.max(0, focusViewportY)
        _zoomFocusX = focusViewportX === undefined ? -1 : Math.max(0, focusViewportX)
        root.zoomLevelRequested(clamped)
        if (zoomLevel !== clamped) {
            zoomLevel = clamped
        }
    }

    // Size of one step of the shown layout: the cell width or the row height. A zoom scales the
    // drawn tiles by the ratio of the new size to the old one.
    function zoomPitch() {
        return _layoutJustified ? root.justifiedRowHeight : layoutModel.cellWidth
    }

    // Apply zoom level @p target. The tile nearest the viewport point (@p focusX, @p focusY)
    // keeps the point at the same fraction of its height under @p focusY.
    function applyZoomTransition(target, focusX, focusY) {
        if (target === _layoutZoomLevel) {
            return
        }
        if (!root.layoutReady()) {
            _layoutZoomLevel = target
            captionZoomLevel = target
            root.applyGeometry()
            root.relayoutAndClamp()
            return
        }
        const fy = Math.max(0, Math.min(scroller.height, focusY))
        const fx = Math.max(0, Math.min(scroller.width, focusX))
        const focusIndex = root.nearestCardIndexAt(fx, fy)
        let fraction = 0.5
        if (focusIndex >= 0) {
            const r = tileLayer.drawnRect(focusIndex)
            if (r.height > 0) {
                fraction = Math.max(0, Math.min(1, (fy - r.y) / r.height))
            }
        }
        const oldPitch = root.zoomPitch()
        if (_changeLayoutAnimating) {
            root.finishChangeAnimations()
        }

        // The drawn tiles of this moment become the held layers. The delegates keep the slots
        // and the scroll position of the first step of a run.
        captionFadeIn.stop()
        tileLayer.captureZoom(root.captionOpacity)
        if (!layoutModel.slotsHeld) {
            _heldContentX = scroller.contentX
            _heldContentY = scroller.contentY
            layoutModel.holdSlots()
        }
        _zoomLayoutAnimating = true
        _layoutZoomLevel = target
        ++_layoutRequestId
        scroller.contentY = root.applyLayoutGeometry(focusIndex, fraction, fy)
        const scale = oldPitch > 0 ? root.zoomPitch() / oldPitch : 1
        if (tileLayer.startZoom(fx, fy, scale)) {
            zoomLayoutAnimDoneTimer.restart()
        } else {
            root.finishActiveZoomLayoutAnimations()
        }
    }

    // End the zoom animation: the delegates take the new level and layout and fade in, and the
    // pins of the new tier change when the zoom has settled.
    function finishActiveZoomLayoutAnimations() {
        zoomLayoutAnimDoneTimer.stop()
        if (!_zoomLayoutAnimating && !layoutModel.slotsHeld
                && captionZoomLevel === _layoutZoomLevel) {
            return
        }
        _zoomLayoutAnimating = false
        tileLayer.finishTransition()
        captionZoomLevel = _layoutZoomLevel
        // The delegates of the new layout come over several frames (slotFillTimer).
        layoutModel.releaseSlots(root.slotFillBudget)
        if (root.captionFadeInDuration > 0) {
            captionFadeIn.restart()
        } else {
            _captionFadeIn = 1
        }
        if (_resumeAfterZoom) {
            root.resumeThumbnailBindings()
        }
        root.relayoutAndClamp()
    }

    // ── Scroll bar ──
    // The view takes no flick input, so the scroll bar is not attached to it: its size and
    // position come from the height of all photos of the result (layoutContentHeight). A drag
    // moves contentY there and loads the pages up to the rows that it shows.
    function scrollFraction() {
        const height = root.layoutContentHeight() + root.topInset
        return height > 0 ? (scroller.contentY - scroller.originY + root.topInset) / height : 0
    }

    function scrollToFraction(fraction) {
        const height = root.layoutContentHeight()
        if (height <= 0 || !root.layoutReady()) {
            return
        }
        scroller.contentY = root.clampYForHeight(
            height, scroller.originY - root.topInset + fraction * (height + root.topInset))
        let lastIndex = layoutModel.indexAtY(scroller.contentY + scroller.height + root.rowPitch())
                + root.effectiveColumnCount() - 1
        lastIndex = Math.min(root.modelTotalCount() - 1, lastIndex)
        if (lastIndex >= root.modelCount()) {
            appModules.library.LoadThumbnailsThroughIndex(lastIndex)
        }
    }

    function maybeLoadMoreThumbnails() {
        if (thumbnailBindingSuspended || root.rowPitch() <= 0) {
            return
        }
        const first = layoutModel.indexAtY(Math.max(0, scroller.contentY))
        // The pages load one page ahead of the last photo of the view (#1552): the tile layer
        // pins the photos of the rows ahead of the view, a photo of a page that is not loaded
        // has nothing to pin, and a page read takes about a second, in which a fast wheel scroll
        // at 14 columns passes about half a page.
        const lastShown = layoutModel.indexAtY(scroller.contentY + scroller.height)
                + root.effectiveColumnCount() - 1
        const last = Math.min(root.modelTotalCount() - 1,
                              lastShown + Math.max(0, appModules.library.pageSize))
        // Stack display reads the pages of the range; the photo list appends its pages up to
        // the last photo of the range.
        appModules.library.RequestDisplayRange(first, last + 1)
        if (last >= root.modelCount()) {
            appModules.library.LoadThumbnailsThroughIndex(last)
        }
    }

    // A position read (RequestFocusPosition) loaded the page of the file; in the flat view the
    // occurrence is the grid index.
    Connections {
        target: appModules.library
        function onOrderedFileIdsReady(requestId, items) {
            if (requestId !== root.pendingSelectRequest) return
            root.pendingSelectRequest = 0
            if (root.pendingSelectAdditive) root.selection.AddItems(items)
            else root.replaceSelection(items)
        }
        function onFocusPositionReady(fileId, occurrence, sectionRow) {
            if (occurrence >= 0) {
                root.scrollToIndexAtTop(occurrence)
            }
        }
        function onLibraryChangeAboutToApply() { if (!root._changeCapture) root.captureChange() }
        function onLibraryChangeApplied() { root.applyChange() }
    }

    Connections {
        target: root.occurrences
        // A result that replaces the shown one shows from its first photo (#841): only a reset
        // of the same result keeps the first shown photo.
        function onModelAboutToBeReset() {
            if (!root._changeCapture && !appModules.library.queryReplacing) root.captureChange()
        }
        function onModelReset() {
            Qt.callLater(root.applyChange)
            Qt.callLater(root.maybeLoadMoreThumbnails)
        }
        // PagesChanged: QML reaches the PascalCase signal through its property.
        function onPageRevisionChanged() {
            root.relayoutAndClamp()
            loadMoreThumbnailTimer.restart()
        }
    }

    // ── In-place change (import or delete) ──
    // The first visible tile keeps its position on the screen: before the change the tile layer
    // records each tile with its viewport position; after the change the row of the first
    // recorded tile that is still shown is put at the same height. Then each tile that moved
    // slides from its old place, a new tile fades in, and a removed tile fades out.
    function finishChangeAnimations() {
        changeLayoutAnimDoneTimer.stop()
        const animating = _changeLayoutAnimating
        _changeLayoutAnimating = false
        const cards = root.photoDelegates()
        for (let i = 0; i < cards.length; i++) {
            cards[i].finishChangeMove()
        }
        if (animating) {
            tileLayer.finishTransition()
        }
    }

    function captureChange() {
        _changeCapture = null
        if (!root.layoutReady()) {
            return
        }
        finishChangeAnimations()
        root.finishActiveZoomLayoutAnimations()
        _changeLayoutAnimating = true
        tileLayer.captureTiles()
        let focusedDisclosureKey = ""
        const cards = root.photoDelegates()
        for (let i = 0; i < cards.length; ++i) {
            if (cards[i].stackDisclosure && cards[i].stackDisclosure.controlFocused) {
                focusedDisclosureKey = cards[i].occurrenceKey
            }
        }
        const anchorRow = root.occurrences.getItemAt(selectionAnchorIndex)
        _changeCapture = { tiles: tileLayer.recordedTiles(),
                           focusedDisclosureKey: focusedDisclosureKey,
                           selectionAnchorId: anchorRow && anchorRow.elementId
                                              ? Number(anchorRow.elementId) : 0 }
    }

    function keepChangeAnchor(tiles) {
        const model = root.occurrences
        for (let i = 0; i < tiles.length; ++i) {
            const tile = tiles[i]
            if (tile.y + tile.height <= 0) {
                continue
            }
            let index = tile.key.length > 0 ? model.rowByKey(tile.key) : -1
            if (index < 0) index = model.rowByElementId(tile.elementId)
            if (index < 0) {
                continue
            }
            const rect = root.layoutRect(index)
            if (!rect) {
                continue
            }
            scroller.contentY = root.clampYForHeight(root.layoutContentHeight(), rect.y - tile.y)
            return
        }
    }

    function applyChange() {
        const capture = _changeCapture
        _changeCapture = null
        if (!capture) {
            _changeLayoutAnimating = false
            return
        }
        keepChangeAnchor(capture.tiles)
        if (capture.selectionAnchorId > 0) {
            selectionAnchorIndex = root.loadedIndexForElement(capture.selectionAnchorId)
        }

        const cards = root.photoDelegates()
        for (let f = 0; f < cards.length; ++f) {
            if (capture.focusedDisclosureKey.length > 0
                    && capture.focusedDisclosureKey === cards[f].occurrenceKey
                    && cards[f].stackDisclosure) {
                cards[f].stackDisclosure.focusControl()
            }
        }
        if (!tileLayer.startTransition(false)) {
            _changeLayoutAnimating = false
            return
        }
        for (let i = 0; i < cards.length; ++i) {
            const card = cards[i]
            const x = card.x - scroller.contentX
            const y = card.y - scroller.contentY
            const onScreen = y + card.height > 0 && y < scroller.height
            const before = tileLayer.capturedRect(card.occurrenceKey)
            if (before !== undefined) {
                const dx = before.x - x
                const dy = before.y - y
                const beforeOnScreen = before.y + before.height > 0 && before.y < scroller.height
                if ((onScreen || beforeOnScreen) && (Math.abs(dx) > 0.5 || Math.abs(dy) > 0.5)) {
                    card.startChangeMove(dx, dy, false)
                }
            } else if (onScreen) {
                card.startChangeMove(0, 0, true)
            }
        }
        changeLayoutAnimDoneTimer.restart()
    }

    Connections {
        target: appModules.library.thumbnailModel
        function onLoadingChanged() {
            if (!appModules.library.thumbnailModel.loading) {
                loadMoreThumbnailTimer.restart()
            }
        }
    }

    Timer {
        id: relayoutAndClampTimer
        interval: 0
        repeat: false
        onTriggered: root.finishRelayoutAndClamp()
    }

    Timer {
        id: zoomCommitTimer
        interval: root.zoomSettleDelay
        repeat: false
        onTriggered: root.finishZoomCommit()
    }

    Timer {
        id: resumeThumbnailBindingTimer
        interval: root.thumbnailResumeDelay
        repeat: false
        onTriggered: root.resumeThumbnailBindings()
    }

    Timer {
        id: loadMoreThumbnailTimer
        interval: 0
        repeat: false
        onTriggered: root.maybeLoadMoreThumbnails()
    }

    // The end of a zoom or change animation comes from the tile layer (onTransitionChanged);
    // these timers end it when the animation driver does not run (a hidden window).
    Timer {
        id: zoomLayoutAnimDoneTimer
        interval: root.delegateReflowDuration + 50
        repeat: false
        onTriggered: root.finishActiveZoomLayoutAnimations()
    }

    Timer {
        id: changeLayoutAnimDoneTimer
        interval: root.delegateReflowDuration + 50
        repeat: false
        onTriggered: root.finishChangeAnimations()
    }

    function keyForElement(elementId) {
        return String(Number(elementId))
    }

    function isImageSelected(elementId) {
        // Reading revision makes a binding that calls this read again after each change.
        return selection.revision >= 0 && selection.IsSelected(Number(elementId))
    }

    function isImageQueued(elementId) {
        return Object.prototype.hasOwnProperty.call(
            exportQueueById, keyForElement(elementId))
    }

    function hasMultiSelectModifier(modifiers) {
        return ShortcutRegistry.modifierMatches("library.extendSelection", modifiers)
               || ShortcutRegistry.modifierMatches("library.toggleSelection", modifiers)
    }

    function selectionItemForIndex(index) {
        const row = root.occurrences.getItemAt(index)
        if (!row || !row.elementId) {
            return null
        }
        const elementId = Number(row.elementId)
        if (elementId <= 0) {
            return null
        }

        return {
            elementId: elementId,
            fileId: Number(row.fileId || row.elementId),
            occurrenceKey: String(row.occurrenceKey || ""),
            imageId: Number(row.imageId),
            folderId: Number(row.folderId || 0),
            scopeType: row.scopeType ? String(row.scopeType) : "",
            fileName: row.fileName ? row.fileName : qsTr("(unnamed)"),
            rating: Number(row.rating),
            isHdr: row.isHdr === true
        }
    }

    function selectionItemsForRange(firstIndex, lastIndex) {
        const rows = root.occurrences.getItemsInRange(firstIndex, lastIndex)
        const items = []
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            if (!row || !row.elementId) {
                continue
            }
            const elementId = Number(row.elementId)
            if (elementId <= 0) {
                continue
            }
            items.push({
                elementId: elementId,
                fileId: Number(row.fileId || row.elementId),
                occurrenceKey: String(row.occurrenceKey || ""),
                imageId: Number(row.imageId),
                folderId: Number(row.folderId || 0),
                scopeType: row.scopeType ? String(row.scopeType) : "",
                fileName: row.fileName ? row.fileName : qsTr("(unnamed)"),
                rating: Number(row.rating),
                isHdr: row.isHdr === true
            })
        }
        return items
    }

    function loadedIndexForElement(elementId) {
        return root.occurrences.rowByElementId(Number(elementId))
    }

    function updateSelectionAnchor(index) {
        if (index >= 0) {
            selectionAnchorIndex = index
        }
    }

    function selectRangeToIndex(index, additive) {
        if (index < 0) {
            return
        }
        const anchor = selectionAnchorIndex >= 0 ? selectionAnchorIndex : index
        pendingSelectAdditive = additive
        pendingSelectRequest = appModules.library.RequestOrderedFileIds(
            [{begin: Math.min(anchor, index), end: Math.max(anchor, index) + 1}])
        updateSelectionAnchor(index)
    }

    // ── Layout ──
    LibraryGridLayoutModel {
        id: layoutModel
        objectName: "thumbnailGridView_layoutModel"
        source: root.occurrences
        classic: !root._layoutJustified
        viewportY: scroller.contentY
        viewportHeight: scroller.height
        // A level without text makes a delegate only for a photo with a QML mark.
        markedPhotosOnly: root.hideAllText
        markedElementIds: root.sourceChangedEntries
        // The tile count stays while a scroll moves the window, so the window asks for pages.
        onWindowChanged: loadMoreThumbnailTimer.restart()
        // A result that shrinks moves the end of the content above the view.
        onTilesChanged: {
            if (!root._zoomLayoutAnimating) {
                root.relayoutAndClamp()
            }
        }
        // Another result shows from the top.
        onViewportReset: scroller.contentY = -root.topInset
    }

    // After a zoom step the photos of the window get their delegates slotFillBudget at a time,
    // nearest the middle of the view first: one delegate costs about 1 ms to make.
    readonly property int slotFillBudget: 8
    Timer {
        id: slotFillTimer
        interval: 16
        repeat: true
        running: layoutModel.slotsPending && !layoutModel.slotsHeld
        onTriggered: layoutModel.fillSlots(root.slotFillBudget)
    }

    // The delegates of a zoom step fade in at the new layout.
    NumberAnimation {
        id: captionFadeIn
        target: root
        property: "_captionFadeIn"
        from: 0
        to: 1
        duration: root.captionFadeInDuration
        easing.type: Easing.OutCubic
    }

    // The photos of every tile, below the delegates.
    LibraryPhotoTileLayer {
        id: tileLayer
        objectName: "thumbnailGridView_tileLayer"
        z: 0
        anchors.fill: parent
        layout: layoutModel
        contentX: scroller.contentX
        contentY: scroller.contentY
        pinMaxEdge: root.desiredMaxEdge
        pinsSuspended: root.thumbnailBindingSuspended
        // A drag of the scroll bar pins the photos where it rests, not the rows that it passes.
        scrollDragging: gridScrollBar.pressed
        hoveredIndex: overlay.hoveredIndex
        transitionDuration: root.delegateReflowDuration
        changeTransitionLimit: root.changeAnimationLimit
        onTransitionChanged: {
            if (transitionRunning) {
                return
            }
            if (root._zoomLayoutAnimating) {
                root.finishActiveZoomLayoutAnimations()
            }
            if (root._changeLayoutAnimating) {
                root.finishChangeAnimations()
            }
        }
        // The look of the shown layout. Classic: a card with a fitted photo in its well.
        // Justified: the photo fills the top of the tile above its caption.
        cardMode: !root._layoutJustified
        fitPhoto: !root._layoutJustified
        wellInset: root._layoutJustified ? 0 : root.cardInsetForColumns(root.columns)
        textHeight: root._layoutJustified ? root.justifiedCaptionHeight
                                          : root.textAreaHeightForColumns(root.columns)
        textGap: root._layoutJustified ? 0 : 4
        minWellHeight: root._layoutJustified ? 1 : 48
        photoInset: root._layoutJustified ? 0 : 2
        cardRadius: root.columns >= 11 ? 6 : appTheme.panelRadius
        wellRadius: root._layoutJustified ? (root.columns >= 11 ? 4 : 6)
                                          : (root.columns >= 11 ? 5 : 10)
        wellBorderWidth: root._layoutJustified ? 0 : (root.columns >= 11 ? 1 : 2)
        photoRadius: root._layoutJustified ? (root.columns >= 11 ? 4 : 6)
                                           : (root.columns >= 11 ? 4 : 8)
        compactMarks: root.columns >= 8
        missingIconSize: root.columns >= 11 ? 18 : 24
    }

    // A plain item with the scroll properties of a Flickable, not a Flickable: the view takes no
    // flick input, and a Flickable moves contentY back into its bounds by itself when the content
    // height changes, after the zoom transition has set the anchored position.
    Item {
        id: scroller
        objectName: root._layoutJustified ? "thumbnailGridView_justified"
                                          : "thumbnailGridView_grid"
        z: 1
        anchors.fill: parent
        clip: true
        property real contentX: 0
        property real contentY: 0
        readonly property real originY: 0
        readonly property real contentHeight: layoutModel.contentHeight
        // Classic cell pitch.
        readonly property real cellWidth: layoutModel.cellWidth
        readonly property real cellHeight: layoutModel.cellHeight
        onContentYChanged: root.maybeLoadMoreThumbnails()

        // The delegates. While their slots are held (a zoom step), they stay at the scroll
        // position of the first step and take the transform of the held tiles of the tile layer.
        Item {
            id: content
            readonly property bool held: root._captionsHeld
            x: held ? 0 : -scroller.contentX
            y: held ? 0 : -scroller.contentY
            width: scroller.width
            height: scroller.contentHeight
            opacity: root.captionOpacity
            transform: [
                Translate {
                    x: content.held ? -root._heldContentX : 0
                    y: content.held ? -root._heldContentY : 0
                },
                Scale {
                    xScale: content.held ? tileLayer.heldScale : 1
                    yScale: content.held ? tileLayer.heldScale : 1
                },
                Translate {
                    x: content.held ? tileLayer.heldX : 0
                    y: content.held ? tileLayer.heldY : 0
                }
            ]

            Repeater {
                id: repeater
                model: layoutModel
                delegate: root._layoutJustified ? justifiedTileComponent : classicCardComponent
                onCountChanged: loadMoreThumbnailTimer.restart()
            }
        }
    }

    Component {
        id: classicCardComponent
        ClassicThumbnailCard {
            view: root
        }
    }

    Component {
        id: justifiedTileComponent
        JustifiedThumbnailTile {
            view: root
        }
    }

    // ── Interaction overlay ──
    MouseArea {
        id: overlay
        objectName: "thumbnailGridView_inputOverlay"
        z: 20
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        preventStealing: true

        property int hoveredIndex: -1
        // Star (1 to 5) under the pointer on the hovered card, or 0 (2 to 6 columns only).
        property int hoveredStar: 0
        // Card index whose edit mark is under the pointer, or -1.
        property int hoveredEditMarkIndex: -1
        // Star and card under the left press; a release on the same star rates the photo.
        property int pressedDisclosure: -1
        property int pressedStar: 0
        property int pressedStarIndex: -1
        property point dragStart: Qt.point(0, 0)
        property point dragCurrent: Qt.point(0, 0)
        // Scroll position at the press, measured from the first row, so that a band keeps its
        // rows when the content moves.
        property real dragStartContentY: 0
        property bool isDragging: false
        property bool dragAdditive: false

        cursorShape: hoveredIndex >= 0 ? Qt.PointingHandCursor : Qt.ArrowCursor

        function gridIndexAt(viewX, viewY) {
            return root.cardIndexAt(viewX, viewY)
        }

        function disclosureAt(idx, viewX, viewY) {
            const card = root.delegateForIndex(idx)
            const control = card ? card.stackDisclosure : null
            if (!control || !control.visible) return false
            const p = overlay.mapToItem(control, viewX, viewY)
            return p.x >= 0 && p.y >= 0 && p.x < control.width && p.y < control.height
        }

        function starAt(idx, viewX, viewY) {
            if (idx < 0 || !root.starsInteractive) {
                return 0
            }
            const card = root.delegateForIndex(idx)
            return card ? card.starAtOverlay(viewX, viewY) : 0
        }

        function updatePointerTargets(viewX, viewY) {
            hoveredIndex = gridIndexAt(viewX, viewY)
            hoveredStar = starAt(hoveredIndex, viewX, viewY)
            const card = hoveredIndex >= 0 ? root.delegateForIndex(hoveredIndex) : null
            hoveredEditMarkIndex = card && card.editMarkAtOverlay(viewX, viewY) ? hoveredIndex : -1
        }

        function hasSelectionModifier(modifiers) {
            return ShortcutRegistry.modifierMatches("library.extendSelection", modifiers)
                    || ShortcutRegistry.modifierMatches("library.toggleSelection", modifiers)
        }

        // Band edges in layout coordinates: 0 is the top of the first row.
        function layoutContentY() {
            return scroller.contentY - scroller.originY
        }

        function dragStartContentTop() {
            return dragStart.y + dragStartContentY
        }

        function dragCurrentContentTop() {
            return dragCurrent.y + layoutContentY()
        }

        function rubberBandViewportY() {
            return Math.min(dragStartContentTop(), dragCurrentContentTop()) - layoutContentY()
        }

        function rubberBandViewportHeight() {
            return Math.abs(dragCurrentContentTop() - dragStartContentTop())
        }

        function applyRubberBandSelection() {
            const bandItems = collectRubberBandItems()
            if (dragAdditive) {
                // The selection from before the drag plus the photos in the band.
                root.selection.SetRangeItems(bandItems)
            } else {
                root.replaceSelection(bandItems)
            }
        }

        function beginRubberBandDrag(modifiers) {
            if (isDragging) {
                return
            }
            isDragging = true
            dragAdditive = root.hasMultiSelectModifier(modifiers)
            root.selection.EndRange()
            applyRubberBandSelection()
        }

        // The loaded photos whose tiles the band covers. A classic band over photos that are not
        // loaded loads their pages; the band selects them when they arrive.
        function collectRubberBandItems() {
            const bLeft = Math.max(0, Math.min(dragStart.x, dragCurrent.x))
            const bRight = Math.min(scroller.width, Math.max(dragStart.x, dragCurrent.x))
            const bTop = Math.max(0, Math.min(dragStartContentTop(), dragCurrentContentTop()))
            const bBottom = Math.max(dragStartContentTop(), dragCurrentContentTop())
            if (bRight < bLeft || bBottom < 0) {
                return []
            }
            const indices = layoutModel.indicesInRect(bLeft + scroller.contentX, bTop,
                                                      Math.max(0, bRight - bLeft),
                                                      Math.max(0, bBottom - bTop))
            if (indices.length === 0) {
                return []
            }
            const lastIndex = indices[indices.length - 1]
            if (!root._layoutJustified && lastIndex >= root.modelCount()) {
                appModules.library.LoadThumbnailsThroughIndex(lastIndex)
            }
            const items = []
            for (let i = 0; i < indices.length; ++i) {
                const item = root.selectionItemForIndex(indices[i])
                if (item) {
                    items.push(item)
                }
            }
            return items
        }

        onPositionChanged: function(mouse) {
            if (pressedDisclosure < 0 && pressed && (pressedButtons & Qt.LeftButton)) {
                const dx = mouse.x - dragStart.x
                const dy = mouse.y - dragStart.y
                if (!isDragging && (dx * dx + dy * dy) > 64) {
                    beginRubberBandDrag(mouse.modifiers)
                }
                if (isDragging) {
                    dragCurrent = Qt.point(mouse.x, mouse.y)
                    applyRubberBandSelection()
                }
            }
            updatePointerTargets(mouse.x, mouse.y)
        }

        onPressed: function(mouse) {
            if (mouse.button === Qt.RightButton) {
                const idx = gridIndexAt(mouse.x, mouse.y)
                if (idx >= 0) {
                    const item = root.selectionItemForIndex(idx)
                    if (item) {
                        root.imageFocused(item, idx)
                        const scenePoint = overlay.mapToItem(null, mouse.x, mouse.y)
                        root.contextMenuRequested(item, scenePoint.x, scenePoint.y)
                    }
                }
                return
            }
            const disclosureIndex = gridIndexAt(mouse.x, mouse.y)
            pressedDisclosure = disclosureAt(disclosureIndex, mouse.x, mouse.y) ? disclosureIndex : -1
            if (pressedDisclosure >= 0) { mouse.accepted = true; return }
            dragStart = Qt.point(mouse.x, mouse.y)
            dragCurrent = Qt.point(mouse.x, mouse.y)
            dragStartContentY = layoutContentY()
            isDragging = false
            dragAdditive = false
            pressedStarIndex = gridIndexAt(mouse.x, mouse.y)
            pressedStar = hasSelectionModifier(mouse.modifiers)
                    ? 0 : starAt(pressedStarIndex, mouse.x, mouse.y)
            mouse.accepted = true
        }

        onReleased: function(mouse) {
            if (pressedDisclosure >= 0) {
                const idx = pressedDisclosure
                pressedDisclosure = -1
                if (disclosureAt(idx, mouse.x, mouse.y)) {
                    const card = root.delegateForIndex(idx)
                    if (card) card.stackDisclosure.activate()
                }
                return
            }
            if (mouse.button !== Qt.LeftButton) {
                isDragging = false
                return
            }
            if (!isDragging && pressedStar > 0) {
                // A click on a card star rates that photo only; the selection stays.
                const idx = gridIndexAt(mouse.x, mouse.y)
                const star = starAt(idx, mouse.x, mouse.y)
                const card = idx >= 0 ? root.delegateForIndex(idx) : null
                const item = idx >= 0 ? root.selectionItemForIndex(idx) : null
                if (idx === pressedStarIndex && star === pressedStar && card && item) {
                    root.ratingRequested(item, card.ratingForStar(star))
                }
                pressedStar = 0
                pressedStarIndex = -1
                isDragging = false
                return
            }
            pressedStar = 0
            pressedStarIndex = -1
            if (!isDragging) {
                const idx = gridIndexAt(mouse.x, mouse.y)
                if (idx >= 0) {
                    const item = root.selectionItemForIndex(idx)
                    if (item) {
                        root.imageFocused(item, idx)
                        if (ShortcutRegistry.modifierMatches("library.extendSelection",
                                                             mouse.modifiers)) {
                            root.selectRangeToIndex(
                                idx, ShortcutRegistry.modifierMatches("library.toggleSelection",
                                                                      mouse.modifiers))
                        } else if (ShortcutRegistry.modifierMatches("library.toggleSelection",
                                                                    mouse.modifiers)) {
                            const next = !root.isImageSelected(item.elementId)
                            root.imageSelectionChanged(item.elementId, item.imageId, item.fileName,
                                                       item.isHdr === true, next)
                            root.updateSelectionAnchor(idx)
                        } else {
                            root.replaceSelection([item])
                            root.updateSelectionAnchor(idx)
                        }
                    }
                } else {
                    root.replaceSelection([])
                    root.selectionAnchorIndex = -1
                }
            }
            isDragging = false
        }

        onDoubleClicked: function(mouse) {
            if (mouse.button !== Qt.LeftButton) return
            const idx = gridIndexAt(mouse.x, mouse.y)
            // Two quick star clicks rate twice; they do not open the editor.
            if (disclosureAt(idx, mouse.x, mouse.y) || starAt(idx, mouse.x, mouse.y) > 0) {
                return
            }
            if (idx >= 0) {
                const item = root.selectionItemForIndex(idx)
                if (item) {
                    root.imageFocused(item, idx)
                    appModules.workspaceRouter.openEditor(item.elementId, item.imageId)
                }
            }
        }

        onExited: {
            hoveredIndex = -1
            hoveredStar = 0
            hoveredEditMarkIndex = -1
        }

        onWheel: function(wheel) {
            // Ctrl+Scroll → zoom, otherwise → scroll. A zoom step needs one wheel notch
            // (120); a touchpad sends smaller steps, which add up. Wheel forward shows fewer,
            // larger photos (a lower zoom level), as wheel forward zooms in the editor viewport.
            if (wheel.modifiers & Qt.ControlModifier) {
                const angle = wheel.angleDelta.y
                if (angle !== 0 && (root._zoomWheelAngle > 0) !== (angle > 0)) {
                    root._zoomWheelAngle = 0
                }
                root._zoomWheelAngle += angle
                while (Math.abs(root._zoomWheelAngle) >= 120) {
                    const notch = root._zoomWheelAngle > 0 ? 1 : -1
                    root._zoomWheelAngle -= notch * 120
                    root.setZoomLevelAt(root.zoomLevel - notch, wheel.y, wheel.x)
                }
                updatePointerTargets(wheel.x, wheel.y)
                wheel.accepted = true
                return
            }

            const wheelDelta = wheel.pixelDelta.y !== 0 ? wheel.pixelDelta.y : wheel.angleDelta.y
            root.scrollBy(-wheelDelta)
            root.maybeLoadMoreThumbnails()
            if (isDragging) {
                applyRubberBandSelection()
            }
            updatePointerTargets(wheel.x, wheel.y)
            wheel.accepted = true
        }

        // A child of the overlay: the bar takes its own presses and drags, and a wheel over it
        // reaches the overlay, which scrolls the view.
        AlcedoScrollBar {
            id: gridScrollBar
            objectName: "thumbnailGridView_scrollBar"
            z: 1
            anchors.top: parent.top
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            orientation: Qt.Vertical
            policy: ScrollBar.AsNeeded
            size: {
                const height = root.layoutContentHeight() + root.topInset
                return height > scroller.height ? scroller.height / height : 1
            }
            // Shown while it is hovered or dragged, and for a short time after a scroll.
            active: hovered || pressed || scrollActivityTimer.running
            onPositionChanged: {
                if (pressed) {
                    root.scrollToFraction(position)
                }
            }
            Binding on position {
                when: !gridScrollBar.pressed
                value: root.scrollFraction()
                restoreMode: Binding.RestoreNone
            }
        }

        Timer {
            id: scrollActivityTimer
            interval: 800
            repeat: false
        }
        Connections {
            target: scroller
            function onContentYChanged() { scrollActivityTimer.restart() }
        }
    }

    // ── Folder section ──
    // In viewport coordinates above the input overlay: the tiles take their own presses and
    // hover, and a wheel over the section reaches the overlay, which scrolls the view. The scroll
    // bar keeps its column.
    Item {
        id: folderSectionViewport
        objectName: "thumbnailGridView_folderSectionViewport"
        z: 25
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: Math.max(0, root.width - gridScrollBar.width)
        clip: true

        LibraryFolderSection {
            id: folderSection
            width: folderSectionViewport.width
            y: scroller.originY - root.topInset - scroller.contentY
            folders: root.folderSectionRows
            photoCellWidth: root.classicMetrics.cellW
            compact: root.columns >= 8
            cellPadding: root.cardInsetForColumns(root.columns)
            onFolderActivated: function(folderId) { root.folderActivated(folderId) }
        }
    }

    // ── Rubber band visual ──
    Rectangle {
        id: rubberBand
        z: 30
        visible: overlay.isDragging
        x: Math.min(overlay.dragStart.x, overlay.dragCurrent.x)
        y: overlay.rubberBandViewportY()
        width: Math.abs(overlay.dragCurrent.x - overlay.dragStart.x)
        height: overlay.rubberBandViewportHeight()
        color: Qt.rgba(appTheme.toneMist.r, appTheme.toneMist.g, appTheme.toneMist.b, 0.08)
        border.width: 1
        border.color: Qt.rgba(appTheme.toneMist.r, appTheme.toneMist.g, appTheme.toneMist.b, 0.50)
        radius: 2
    }
}
