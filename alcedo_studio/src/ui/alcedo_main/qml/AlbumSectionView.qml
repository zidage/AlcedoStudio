import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Alcedo.Main 1.0

// Grouped Library photo area. One vertical ListView over LibraryModule.sectionModel: each
// logical row is a full-width group header or one line of at most `columnCount` photo cells.
// Rows are recycled (reuseItems); selection, collapse state, and loaded photos live in their
// owners, never in a recycled item. Header and photo-row heights are fixed
// (librarySectionHeaderHeight and the zoom-derived photo row height), so scroll positions
// follow AlbumSectionModel.RowOffset exactly. The view emits the same selection, focus,
// context-menu, and zoom signals as ThumbnailGridView, so LibraryWorkspace handles both alike.
//
// One LibraryTileLayer (#1550) draws the card and the photo of every cell and owns the thumbnail
// pins of the cells; each photo row registers its occurrences with it. A cell (PhotoCell) holds
// the caption, the stars, the color label dots, the edit mark, and the stack control; the hit
// area of its row takes the pointer input. A zoom level without text (14 columns) makes a cell
// only for an occurrence with a QML mark (an edit mark, a stack control, a source-changed mark).
//
// Folder section (issue #1009): the child folders of the shown folder (folderSectionRows) stand
// in a LibraryFolderSection above the first group, outside every group. The list scrolls from
// -topInset (its topMargin), so the section scrolls with the groups and the row offsets stay as
// they are.
Item {
    id: root
    property var sourceChangedEntries: ({})
    objectName: "albumSectionView"
    clip: true

    // The library selection (LibrarySelection). A delegate asks it for its own photo.
    readonly property var selection: appModules.library.selection
    property var exportQueueById: ({})
    property int zoomLevel: 4

    // Rows of FolderController.folders for the child folders of the shown folder, in the order
    // of the Collections tree; empty hides the section.
    property var folderSectionRows: []
    // Height of the folder section above the first row (the topMargin of the list).
    readonly property real topInset: folderSection.visible ? folderSection.height : 0
    property real _appliedTopInset: 0
    // A list at the top shows the whole new section; elsewhere the position is clamped.
    onTopInsetChanged: {
        const atTop = list.contentY <= -_appliedTopInset + 0.5
        _appliedTopInset = topInset
        if (atTop) {
            list.contentY = -topInset
        } else {
            list.contentY = Math.max(-topInset, Math.min(root.maxListContentY(), list.contentY))
        }
    }

    function maxListContentY() {
        return Math.max(-root.topInset,
                        sections.ContentHeight(headerHeight, photoRowHeight) - list.height)
    }

    readonly property var library: appModules.library
    readonly property var sections: library.sectionModel
    readonly property var photos: library.thumbnailModel

    // Same zoom ladder and thumbnail tiers as ThumbnailGridView.
    readonly property var zoomColumns: [2, 3, 4, 5, 6, 8, 11, 14]
    readonly property var zoomResolutionEdges: [2048, 1024, 1024, 512, 512, 256, 256, 256]
    // Zoom level of the shown rows. applyZoomTransition sets it after the shown cells are
    // recorded, so every size below changes together with the rows.
    property int layoutZoomLevel: 4
    property bool zoomReady: false
    property bool zoomTransitioning: false
    // Focus point of the next zoom step in list viewport coordinates; -1 is the view centre.
    property real zoomFocusX: -1
    property real zoomFocusY: -1
    // Ctrl+wheel angle not yet used for a zoom step (a touchpad sends small steps).
    property real zoomWheelAngle: 0
    readonly property int zoomIndex: Math.max(0, Math.min(zoomColumns.length - 1, layoutZoomLevel))
    readonly property int visualColumns: zoomColumns[zoomIndex]
    readonly property int desiredMaxEdge: zoomResolutionEdges[zoomIndex]
    readonly property int cardInset: visualColumns >= 11 ? 4 : (visualColumns >= 8 ? 6 : 8)
    readonly property int cellGap: visualColumns >= 11 ? 4 : (visualColumns >= 8 ? 6 : 12)
    // 2 to 6 columns: the file-name line and the date line with the star control. 8 and 11
    // columns: one line with the file name, the edit mark, and the filled stars.
    readonly property bool compactText: visualColumns >= 8
    readonly property bool starsInteractive: visualColumns <= 6
    readonly property int textAreaHeight: visualColumns >= 14 ? 0 : (compactText ? 18 : 36)
    readonly property int cellWidth: Math.max(72, Math.floor(list.width / visualColumns))
    readonly property int columnCount: Math.max(1, Math.floor(list.width / cellWidth))
    readonly property int photoRowHeight: Math.max(64, Math.round(
        (cellWidth - cardInset * 2) * 2 / 3 + textAreaHeight + cardInset * 2 + cellGap))
    readonly property int headerHeight: appTheme.librarySectionHeaderHeight
    // A zoom level without text makes a cell only for an occurrence with a QML mark.
    readonly property bool markedCellsOnly: visualColumns >= 14
    // Occurrence under the pointer, or -1: the tile layer draws its hover fill.
    property int hoveredOccurrence: -1
    readonly property alias tileLayer: tileLayer

    // Keyboard focus and range anchor are occurrence positions in the section stream.
    property int focusOccurrence: -1
    property int anchorOccurrence: -1
    property int photoRevision: 0
    property real pendingSelectRequest: 0
    property bool pendingSelectAdditive: false
    // Scroll anchor that waits for the final column count (see restoreScrollAnchor), and the
    // anchor of the current position, kept while the rows match this view's geometry.
    property var pendingScrollAnchor: null
    property var currentScrollAnchor: null
    // In-place change of the shown result (an import or a delete): the headers and cells of the
    // created rows before the change, read on libraryChangeAboutToApply.
    property var changeCapture: null
    property bool changeApplying: false
    // When more photos and headers than this appear or disappear in the view, the change is
    // shown without animation; the scroll anchor stays.
    readonly property int changeAnimationLimit: 48
    readonly property int changeAnimationDuration: 260

    signal imageSelectionChanged(int elementId, int imageId, string fileName, bool isHdr,
                                 bool selected)
    signal replaceSelection(var items)
    signal imageFocused(var item, int index)
    signal contextMenuRequested(var item, real sceneX, real sceneY)
    signal zoomChanged(int zoomLevel)
    // A star click on the cell of @p item (2 to 6 columns): rate that photo only.
    signal ratingRequested(var item, int rating)
    // A click on the tile of child folder @p folderId (ui id of FolderController).
    signal folderActivated(int folderId)

    activeFocusOnTab: true
    Accessible.role: Accessible.List
    Accessible.name: qsTr("Grouped photos")

    // A new column count rebuilds the rows (a model reset puts the list at the top), so the
    // row at the top of the view is kept through the change.
    onColumnCountChanged: {
        if (zoomTransitioning) {
            return
        }
        const anchor = pendingScrollAnchor || currentScrollAnchor
        pendingScrollAnchor = anchor
        sections.SetColumnCount(columnCount)
        Qt.callLater(root.applyPendingScrollAnchor)
    }
    Component.onCompleted: {
        _appliedTopInset = topInset
        layoutZoomLevel = Math.max(0, Math.min(zoomColumns.length - 1, zoomLevel))
        zoomReady = true
        sections.SetColumnCount(columnCount)
    }
    onZoomLevelChanged: {
        const target = Math.max(0, Math.min(zoomColumns.length - 1, zoomLevel))
        if (!zoomReady) {
            layoutZoomLevel = target
            return
        }
        const focusX = zoomFocusX >= 0 ? zoomFocusX : list.width * 0.5
        const focusY = zoomFocusY >= 0 ? zoomFocusY : list.height * 0.5
        zoomFocusX = -1
        zoomFocusY = -1
        if (target !== layoutZoomLevel) {
            root.applyZoomTransition(target, focusX, focusY)
        }
    }

    // ── Zoom ──
    // A new zoom level rebuilds the rows in one synchronous step. Before the change each
    // created header and cell records its drawn rectangle; after the new rows and the new scroll
    // position are set, each cell animates from that rectangle to its new one (position and
    // size), and the cell nearest the focus point keeps that point at the same height on the
    // screen. A step during an animation starts from the drawn rectangles of that moment.
    function applyZoomTransition(target, focusX, focusY) {
        if (!root.layoutReady() || list.count <= 0) {
            layoutZoomLevel = target
            return
        }
        const focusOccurrence = tileLayer.nearestIndex(focusX, focusY)
        const focusRect = focusOccurrence >= 0 ? tileLayer.drawnRect(focusOccurrence) : null
        const fraction = focusRect && focusRect.height > 0
                         ? Math.max(0, Math.min(1, (focusY - focusRect.y) / focusRect.height)) : 0
        const fallbackAnchor = scrollAnchor()
        const before = changeEntries()
        const byKey = {}
        for (let i = 0; i < before.length; ++i) {
            const entry = before[i]
            byKey[entry.key] = entry
            entry.onScreen = entry.y + entry.h > 0 && entry.y < list.height
        }

        // The tile layer records the drawn cards of this moment; a running transition ends there.
        tileLayer.captureTiles()
        finishChangeAnimations()
        zoomTransitioning = true
        layoutZoomLevel = target
        sections.SetColumnCount(columnCount)
        list.forceLayout()
        let anchored = false
        if (focusOccurrence >= 0) {
            const row = sections.RowForOccurrence(focusOccurrence)
            if (row >= 0) {
                list.positionViewAtIndex(row, ListView.Beginning)
                list.forceLayout()
                const item = list.itemAtIndex(row)
                if (item) {
                    const maxY = list.originY + Math.max(-root.topInset,
                                                         list.contentHeight - list.height)
                    list.contentY = Math.max(list.originY - root.topInset, Math.min(maxY,
                        item.y + fraction * photoRowHeight - focusY))
                    list.forceLayout()
                    anchored = true
                }
            }
        }
        if (!anchored) {
            applyScrollAnchor(fallbackAnchor)
            list.forceLayout()
        }
        zoomTransitioning = false
        trackScrollAnchor()
        visibleRowsTimer.restart()
        tileLayer.startTransition(true)

        const after = changeEntries()
        const shown = {}
        for (let j = 0; j < after.length; ++j) {
            const entry = after[j]
            shown[entry.key] = true
            const old = byKey[entry.key] || recordedCellEntry(entry.key)
            const onScreen = entry.y + entry.h > 0 && entry.y < list.height
            if (old) {
                if (onScreen || old.onScreen) {
                    entry.target.startFlip(old.x - entry.x, old.y - entry.y, 1,
                                           entry.header ? 1 : old.w / Math.max(1, entry.w),
                                           entry.header ? 1 : old.h / Math.max(1, entry.h))
                }
            } else if (onScreen) {
                entry.target.startFlip(0, 0, 0)
            }
        }
        // Headers that leave the view fade out; the tile layer moves the photos that leave.
        for (let k = 0; k < before.length; ++k) {
            const entry = before[k]
            if (entry.header && entry.onScreen && !shown[entry.key]) {
                changeGhostComponent.createObject(ghostLayer, {
                    x: entry.x, y: entry.y, width: entry.w, height: entry.h, title: entry.text
                })
            }
        }
    }

    function photoFor(fileId, revision) {
        if (fileId <= 0) {
            return null
        }
        const row = photos.rowByElementId(fileId)
        return row >= 0 ? photos.getItemAt(row) : null
    }

    function selectionItem(photo) {
        if (!photo || !photo.elementId) {
            return null
        }
        return {
            elementId: Number(photo.elementId),
            fileId: Number(photo.fileId || photo.elementId),
            imageId: Number(photo.imageId),
            folderId: Number(photo.folderId || 0),
            scopeType: photo.scopeType ? String(photo.scopeType) : "",
            fileName: photo.fileName ? photo.fileName : qsTr("(unnamed)"),
            rating: Number(photo.rating),
            isHdr: photo.isHdr === true
        }
    }

    // Add only the accepted identity to an existing photo target; unloaded cells stay null.
    function occurrenceItem(photo, key) {
        const item = selectionItem(photo)
        if (item) item.occurrenceKey = key
        return item
    }

    function isSelected(elementId) {
        // Reading revision makes a binding that calls this read again after each change.
        return selection.revision >= 0 && selection.IsSelected(Number(elementId))
    }

    function groupTitleText(title, unknown) {
        const field = library.groupField
        if (unknown) {
            if (field === "label") {
                return qsTr("Unlabelled")
            }
            return field === "edited" ? qsTr("Unedited") : qsTr("Unknown")
        }
        if (field === "rating") {
            return Number(title) === 0 ? qsTr("Unrated") : qsTr("%n star(s)", "", Number(title))
        }
        if (field === "label") {
            const normalized = String(title).trim().toLowerCase()
            return normalized.length > 0
                   ? normalized.charAt(0).toUpperCase() + normalized.slice(1) : String(title)
        }
        return String(title)
    }

    // ── Scroll anchor ──
    // The scroll position as the photo at the top of the view: the first occurrence of the top
    // row (the group's first occurrence for a header) and the pixel offset into that row. It
    // survives a new column count, a collapsed group above, and the teardown of this view.
    function layoutReady() {
        return list.width > 0 && list.height > 0 && sections.columnCount === root.columnCount
    }

    function scrollAnchor() {
        if (pendingScrollAnchor) {
            return pendingScrollAnchor
        }
        if (!root.layoutReady()) {
            return currentScrollAnchor
        }
        const row = sections.RowAtOffset(list.contentY, headerHeight, photoRowHeight)
        if (row < 0) {
            return null
        }
        const info = sections.RowInfo(row)
        return {
            groupField: library.groupField,
            occurrence: Number(info.firstOccurrence),
            header: info.kind === 0,
            offset: list.contentY - sections.RowOffset(row, headerHeight, photoRowHeight)
        }
    }

    function applyScrollAnchor(anchor) {
        if (!anchor || anchor.groupField !== library.groupField) {
            return
        }
        const row = anchor.header
                    ? sections.GroupHeaderRow(sections.GroupForOccurrence(anchor.occurrence))
                    : sections.RowForOccurrence(anchor.occurrence)
        if (row < 0) {
            return
        }
        const rowHeight = sections.RowInfo(row).kind === 0 ? headerHeight : photoRowHeight
        // A negative offset is a position in the folder section above the first row.
        const target = sections.RowOffset(row, headerHeight, photoRowHeight)
                     + Math.min(Math.max(-root.topInset, Number(anchor.offset)), rowHeight - 1)
        list.contentY = Math.max(-root.topInset, Math.min(root.maxListContentY(), target))
    }

    // Restore a scroll anchor that this view (or an earlier instance of it) returned. It is
    // applied once the list has its size and the model has this view's column count.
    function restoreScrollAnchor(anchor) {
        pendingScrollAnchor = anchor || null
        applyPendingScrollAnchor()
    }

    function trackScrollAnchor() {
        if (!pendingScrollAnchor && root.layoutReady() && list.count > 0) {
            currentScrollAnchor = scrollAnchor()
        }
    }

    function applyPendingScrollAnchor() {
        if (!pendingScrollAnchor || !root.layoutReady() || list.count <= 0) {
            return
        }
        const anchor = pendingScrollAnchor
        pendingScrollAnchor = null
        applyScrollAnchor(anchor)
    }

    // Cross-workspace reveal: the library finds the photo's occurrence on the query worker and
    // the view scrolls just enough to show it (focusPositionReady).
    function scrollToElementAtTop(elementId) {
        if (Number(elementId) <= 0) {
            return false
        }
        library.RequestFocusPosition(Number(elementId))
        return true
    }

    function scrollToRow(row) {
        if (row < 0) {
            return
        }
        const top = sections.RowOffset(row, headerHeight, photoRowHeight)
        const bottom = top + (sections.RowInfo(row).kind === 0 ? headerHeight : photoRowHeight)
        if (top < list.contentY) {
            list.contentY = top
        } else if (bottom > list.contentY + list.height) {
            list.contentY = Math.max(-root.topInset, bottom - list.height)
        }
    }

    // ── In-place change (import or delete) ──
    // The view keeps the first visible photo (or header) at its position on the screen: before
    // the change it records each created header and cell with its viewport position; after the
    // change it puts the row of the first recorded item that still exists at the same height,
    // from the real delegate position (ListView keeps the rows it shows in place when rows
    // above them change, so the row offsets of the model geometry can differ from contentY).
    // Then each item that moved slides from its old place, a new item fades in, and a removed
    // item fades out.
    function groupKeyText(title, unknown) {
        return unknown ? "u" : "t:" + title
    }

    function createdRows() {
        const rows = []
        const children = list.contentItem.children
        for (let i = 0; i < children.length; ++i) {
            const child = children[i]
            if (child && child.rowKind !== undefined && child.inUse && child.visible) {
                rows.push(child)
            }
        }
        rows.sort(function(a, b) { return a.y - b.y })
        return rows
    }

    // Headers and cells of the created rows in visual order, with viewport positions.
    function changeEntries() {
        const entries = []
        const rows = createdRows()
        for (let r = 0; r < rows.length; ++r) {
            const row = rows[r]
            const rowTop = row.y - list.contentY
            const groupKey = groupKeyText(row.groupTitle, row.groupUnknown)
            if (row.rowKind === 0) {
                entries.push({ key: "h|" + groupKey, header: true, target: row,
                               title: row.groupTitle, unknown: row.groupUnknown, fileId: 0,
                               occurrence: -1, x: 0, y: rowTop, w: row.width, h: row.height,
                               rowTop: rowTop,
                               text: root.groupTitleText(row.groupTitle, row.groupUnknown) })
                continue
            }
            for (let c = 0; c < row.cellCount(); ++c) {
                const cell = row.cellAt(c)
                if (!cell || cell.fileId <= 0) {
                    continue
                }
                // Drawn rectangle: mapToItem includes the running flip (scale and offset).
                const p = cell.mapToItem(list, 0, 0)
                entries.push({ key: cell.occurrenceKey, header: false,
                               target: cell, title: row.groupTitle, unknown: row.groupUnknown,
                               fileId: cell.fileId, occurrenceKey: cell.occurrenceKey,
                               occurrence: cell.occurrence, x: p.x, y: p.y,
                               disclosureFocused: cell.stackDisclosureControl.controlFocused,
                               w: cell.width * cell.flipScaleX, h: cell.height * cell.flipScaleY,
                               rowTop: rowTop, text: "" })
            }
        }
        return entries
    }

    // The cell rectangle of the card that the tile layer recorded for @p key, as a change entry;
    // null when the layer recorded no card for it.
    function recordedCellEntry(key) {
        const card = key ? tileLayer.capturedRect(key) : undefined
        if (card === undefined) {
            return null
        }
        const margin = cellGap / 2
        const entry = { x: card.x - margin, y: card.y - margin, w: card.width + cellGap,
                        h: card.height + cellGap }
        entry.onScreen = entry.y + entry.h > 0 && entry.y < list.height
        return entry
    }

    function finishChangeAnimations() {
        const rows = createdRows()
        for (let r = 0; r < rows.length; ++r) {
            rows[r].finishFlips()
        }
        for (let g = ghostLayer.children.length - 1; g >= 0; --g) {
            ghostLayer.children[g].destroy()
        }
        tileLayer.finishTransition()
    }

    function captureChange() {
        changeCapture = null
        changeApplying = true
        if (list.width <= 0 || list.height <= 0 || list.count <= 0) {
            return
        }
        finishChangeAnimations()
        tileLayer.captureTiles()
        const entries = changeEntries()
        const byKey = {}
        for (let i = 0; i < entries.length; ++i) {
            byKey[entries[i].key] = entries[i]
        }
        // The photos without a cell (a zoom level without text): their cards as the tile layer
        // recorded them.
        const margin = cellGap / 2
        const tiles = tileLayer.recordedTiles()
        for (let t = 0; t < tiles.length; ++t) {
            const tile = tiles[t]
            if (byKey[tile.key]) {
                continue
            }
            const entry = { key: tile.key, header: false, target: null, title: "",
                            unknown: false, fileId: tile.elementId, occurrenceKey: tile.key,
                            occurrence: tile.index, x: tile.x - margin, y: tile.y - margin,
                            w: tile.width + cellGap, h: tile.height + cellGap,
                            disclosureFocused: false, rowTop: tile.y - margin, text: "" }
            entries.push(entry)
            byKey[entry.key] = entry
        }
        entries.sort(function(a, b) { return a.y !== b.y ? a.y - b.y : a.x - b.x })
        let focusEntry = null
        let rangeEntry = null
        for (let i = 0; i < entries.length; ++i) {
            const entry = entries[i]
            entry.onScreen = entry.y + entry.h > 0 && entry.y < list.height
            if (!entry.header && entry.occurrence === focusOccurrence) {
                focusEntry = entry
            }
            if (!entry.header && entry.occurrence === anchorOccurrence) {
                rangeEntry = entry
            }
        }
        changeCapture = { entries: entries, byKey: byKey, focus: focusEntry, range: rangeEntry,
            focusedDisclosureKey: (entries.find(function(entry) { return entry.disclosureFocused }) || {}).key || "" }
    }

    // Row that shows a recorded entry after the change; -1 when its photo or group left.
    function rowOfEntry(entry) {
        if (entry.header) {
            const group = sections.GroupIndexForTitle(entry.title, entry.unknown)
            return group >= 0 ? sections.GroupHeaderRow(group) : -1
        }
        const occurrence = occurrenceOfEntry(entry)
        return occurrence >= 0 ? sections.RowForOccurrence(occurrence) : -1
    }

    function occurrenceOfEntry(entry) {
        if (!entry) {
            return -1
        }
        const occurrence = entry.occurrenceKey ? library.displayModel.rowByKey(entry.occurrenceKey) : -1
        if (occurrence >= 0 || entry.title === "" && !entry.unknown) {
            return occurrence
        }
        const group = sections.GroupIndexForTitle(entry.title, entry.unknown)
        return group >= 0 ? Number(sections.LoadedOccurrenceOf(entry.fileId, group)) : -1
    }

    function keepChangeAnchor(entries) {
        for (let i = 0; i < entries.length; ++i) {
            const entry = entries[i]
            if (entry.y + entry.h <= 0) {
                continue
            }
            const row = rowOfEntry(entry)
            if (row < 0) {
                continue
            }
            let item = list.itemAtIndex(row)
            if (!item) {
                list.positionViewAtIndex(row, ListView.Beginning)
                list.forceLayout()
                item = list.itemAtIndex(row)
            }
            if (!item) {
                return
            }
            const maxY = list.originY + Math.max(-root.topInset, list.contentHeight - list.height)
            list.contentY = Math.max(list.originY - root.topInset,
                                     Math.min(maxY, item.y - entry.rowTop))
            list.forceLayout()
            return
        }
    }

    function applyChange() {
        const capture = changeCapture
        changeCapture = null
        changeApplying = false
        photoRevision++
        if (!capture) {
            visibleRowsTimer.restart()
            return
        }
        list.forceLayout()
        keepChangeAnchor(capture.entries)
        focusOccurrence = occurrenceOfEntry(capture.focus)
        anchorOccurrence = occurrenceOfEntry(capture.range)
        visibleRowsTimer.restart()

        const after = changeEntries()
        for (let f = 0; f < after.length; ++f) {
            const entry = after[f]
            if (!entry.header && entry.key === capture.focusedDisclosureKey)
                entry.target.stackDisclosureControl.focusControl()
        }
        // The tile layer moves the photos; too many appearing and leaving photos show the change
        // at once.
        if (!tileLayer.startTransition(false)) {
            return
        }
        const shown = {}
        for (let i = 0; i < after.length; ++i) {
            const entry = after[i]
            shown[entry.key] = true
            const before = capture.byKey[entry.key]
            const onScreen = entry.y + entry.h > 0 && entry.y < list.height
            if (before) {
                const dx = before.x - entry.x
                const dy = before.y - entry.y
                if ((onScreen || before.onScreen) && (Math.abs(dx) > 0.5 || Math.abs(dy) > 0.5)) {
                    entry.target.startFlip(dx, dy, 1)
                }
            } else if (onScreen) {
                entry.target.startFlip(0, 0, 0)
            }
        }
        for (let j = 0; j < capture.entries.length; ++j) {
            const entry = capture.entries[j]
            if (entry.header && entry.onScreen && !shown[entry.key]) {
                changeGhostComponent.createObject(ghostLayer, {
                    x: entry.x, y: entry.y, width: entry.w, height: entry.h, title: entry.text
                })
            }
        }
    }

    // The rows at the top and the bottom edge of the viewport. After a jump, ListView places the
    // rows from an estimated row height, so the rows on the screen are read from the delegates;
    // the model geometry is used only where no delegate is created yet.
    function requestVisibleRows() {
        if (list.count <= 0 || list.height <= 0) {
            return
        }
        let first = list.indexAt(1, list.contentY)
        let last = list.indexAt(1, list.contentY + list.height - 1)
        if (first < 0) {
            first = sections.RowAtOffset(list.contentY, headerHeight, photoRowHeight)
        }
        if (last < 0) {
            last = first >= 0 && list.itemAtIndex(first)
                   ? list.count - 1
                   : sections.RowAtOffset(list.contentY + list.height, headerHeight,
                                          photoRowHeight)
        }
        library.RequestSectionRows(Math.max(0, first), Math.max(first, last))
    }

    // ── Focus movement over photo cells (headers are skipped) ──
    function photoRowAfter(row, step) {
        for (let next = row + step; next >= 0 && next < list.count; next += step) {
            if (sections.RowInfo(next).kind === 1) {
                return next
            }
        }
        return -1
    }

    function moveFocus(key) {
        if (sections.occurrenceCount <= 0) {
            return -1
        }
        if (focusOccurrence < 0) {
            const firstRow = photoRowAfter(-1, 1)
            return firstRow >= 0 ? sections.RowInfo(firstRow).firstOccurrence : -1
        }
        const row = sections.RowForOccurrence(focusOccurrence)
        const info = sections.RowInfo(row)
        if (info.kind !== 1) {
            return focusOccurrence
        }
        const column = focusOccurrence - info.firstOccurrence
        if (key === Qt.Key_Right) {
            if (column + 1 < info.occurrenceCount) {
                return focusOccurrence + 1
            }
            const nextRow = photoRowAfter(row, 1)
            return nextRow >= 0 ? sections.RowInfo(nextRow).firstOccurrence : focusOccurrence
        }
        if (key === Qt.Key_Left) {
            if (column > 0) {
                return focusOccurrence - 1
            }
            const prevRow = photoRowAfter(row, -1)
            if (prevRow < 0) {
                return focusOccurrence
            }
            const prev = sections.RowInfo(prevRow)
            return prev.firstOccurrence + prev.occurrenceCount - 1
        }
        const targetRow = photoRowAfter(row, key === Qt.Key_Down ? 1 : -1)
        if (targetRow < 0) {
            return focusOccurrence
        }
        const target = sections.RowInfo(targetRow)
        return target.firstOccurrence + Math.min(column, target.occurrenceCount - 1)
    }

    function focusAt(occurrence, extend) {
        if (occurrence < 0) {
            return
        }
        focusOccurrence = occurrence
        scrollToRow(sections.RowForOccurrence(occurrence))
        const photo = photoFor(sections.FileIdAt(occurrence), photoRevision)
        const item = selectionItem(photo)
        if (extend && anchorOccurrence >= 0) {
            selectRange(anchorOccurrence, occurrence, false)
        } else if (item) {
            anchorOccurrence = occurrence
            root.replaceSelection([item])
        }
        if (item) {
            root.imageFocused(item, photos.rowByElementId(item.elementId))
        }
    }

    // Shift selection: the visible expanded order between two occurrences, read as ids on
    // the worker so unloaded photos are included without their thumbnails.
    function selectRange(fromOccurrence, toOccurrence, additive) {
        const ranges = sections.VisibleOccurrenceRanges(fromOccurrence, toOccurrence)
        pendingSelectAdditive = additive
        pendingSelectRequest = library.RequestOrderedFileIds(ranges)
    }

    function selectAll() {
        pendingSelectRequest = 0
        library.SelectAllInCurrentView()
    }

    Connections {
        target: root.library
        function onOrderedFileIdsReady(requestId, items) {
            if (requestId !== root.pendingSelectRequest) {
                return
            }
            root.pendingSelectRequest = 0
            if (root.pendingSelectAdditive) {
                root.selection.AddItems(items)
            } else {
                root.replaceSelection(items)
            }
        }
        function onFocusPositionReady(fileId, occurrence, sectionRow) {
            if (occurrence >= 0 && sectionRow >= 0) {
                root.focusOccurrence = occurrence
                root.scrollToRow(sectionRow)
            }
        }
        function onLibraryChangeAboutToApply() { if (!root.changeCapture) root.captureChange() }
        function onLibraryChangeApplied() { root.applyChange() }
    }

    Connections {
        target: library.displayModel
        function onModelAboutToBeReset() { if (!root.changeCapture) root.captureChange() }
        function onModelReset() { root.photoRevision++; Qt.callLater(root.applyChange) }
        function onDataChanged() { root.photoRevision++ }
    }

    // During an in-place change the photo rows change in runs; the cells read the photos once,
    // when the change is complete (applyChange).
    Connections {
        target: root.photos
        function onModelReset() { root.photoRevision++ }
        function onRowsInserted() {
            if (!root.changeApplying) {
                root.photoRevision++
            }
        }
        function onRowsRemoved() {
            if (!root.changeApplying) {
                root.photoRevision++
            }
        }
        function onDataChanged() { root.photoRevision++ }
    }

    Keys.onPressed: function(event) {
        if (event.key === Qt.Key_A && (event.modifiers & Qt.ControlModifier)) {
            root.selectAll()
            event.accepted = true
            return
        }
        if (event.key === Qt.Key_Left || event.key === Qt.Key_Right
                || event.key === Qt.Key_Up || event.key === Qt.Key_Down) {
            root.focusAt(root.moveFocus(event.key), (event.modifiers & Qt.ShiftModifier) !== 0)
            event.accepted = true
            return
        }
        if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                && root.focusOccurrence >= 0) {
            const item = root.selectionItem(
                root.photoFor(root.sections.FileIdAt(root.focusOccurrence), root.photoRevision))
            if (item) {
                appModules.workspaceRouter.openEditor(item.elementId, item.imageId)
            }
            event.accepted = true
        }
    }

    // Text action with the shared hover, focus, and accessible behavior.
    component TextAction: Item {
        id: textAction
        property string text: ""
        property string accessibleText: text
        signal activated()

        implicitWidth: actionLabel.implicitWidth + appTheme.spaceSm * 2
        implicitHeight: appTheme.inspectorHeaderActionSize
        activeFocusOnTab: true
        Accessible.role: Accessible.Button
        Accessible.name: accessibleText
        Accessible.onPressAction: textAction.activated()
        Keys.onPressed: function(event) {
            if (event.key === Qt.Key_Space || event.key === Qt.Key_Return
                    || event.key === Qt.Key_Enter) {
                textAction.activated()
                event.accepted = true
            }
        }

        Rectangle {
            anchors.fill: parent
            radius: appTheme.badgeRadius
            color: actionHit.containsMouse ? appTheme.buttonHoveredFillColor : "transparent"
            border.width: textAction.activeFocus ? 1 : 0
            border.color: appTheme.textMutedColor
        }
        Text {
            id: actionLabel
            anchors.centerIn: parent
            text: textAction.text
            color: actionHit.containsMouse ? appTheme.textColor : appTheme.textMutedColor
            font.family: appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeCaption
            font.weight: appTheme.fontWeightStrong
        }
        MouseArea {
            id: actionHit
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: textAction.activated()
        }
    }

    // The occurrences of row @p first .. first + count - 1 that get a cell at a zoom level that
    // makes cells only for marked occurrences.
    function markedOffsetsOf(first, count) {
        const revision = root.photoRevision + library.displayModel.pageRevision
        return tileLayer.markedOffsets(first, count, root.sourceChangedEntries)
    }

    // The caption, the edit mark, the stack control, and the source-changed mark of one photo
    // occurrence. The tile layer draws its card and its photo; the hit area of its row takes the
    // pointer input.
    component PhotoCell: Item {
        id: cell
        objectName: "albumSectionPhotoCell"
        property int occurrence: -1
        property int fileId: 0
        property string groupTitle: ""
        property bool groupUnknown: false
        // The stack values change only with the pages, not with a thumbnail of the photo.
        readonly property var stackItem: { const revision = library.displayModel.pageRevision; return library.displayModel.getStackAt(occurrence) }
        readonly property string occurrenceKey: stackItem.occurrenceKey || ""
        readonly property alias stackDisclosureControl: stackDisclosure
        readonly property var photo: root.photoFor(fileId, root.photoRevision)
        readonly property int imageId: photo ? Number(photo.imageId) : 0
        readonly property bool selected: fileId > 0 && root.isSelected(fileId)
        readonly property bool focused: root.activeFocus && root.focusOccurrence === occurrence
        readonly property int rating: photo ? Number(photo.rating) : 0
        readonly property bool edited: photo ? photo.isEdited === true : false
        readonly property int colorLabels: photo ? Number(photo.colorLabels) : 0
        readonly property bool deleteMark: photo ? photo.deleteMark === true : false
        readonly property real aspectRatio: photo ? Number(photo.aspectRatio || 0) : 0
        readonly property bool hovered: root.hoveredOccurrence === occurrence
                                        || cellStars.pointerInside
        // In-place change and zoom: offset from the new cell to the old one, and the old size as
        // a scale of the new size from the top-left corner.
        property real flipX: 0
        property real flipY: 0
        property real flipScaleX: 1
        property real flipScaleY: 1

        width: root.cellWidth
        height: root.photoRowHeight
        transform: [
            Scale { xScale: cell.flipScaleX; yScale: cell.flipScaleY },
            Translate { x: cell.flipX; y: cell.flipY }
        ]

        function startFlip(dx, dy, fromOpacity, fromScaleX, fromScaleY) {
            flipAnimation.stop()
            flipX = dx
            flipY = dy
            flipScaleX = fromScaleX === undefined ? 1 : fromScaleX
            flipScaleY = fromScaleY === undefined ? 1 : fromScaleY
            opacity = fromOpacity
            flipAnimation.restart()
        }
        function finishFlip() {
            flipAnimation.stop()
            flipX = 0
            flipY = 0
            flipScaleX = 1
            flipScaleY = 1
            opacity = 1
        }
        ParallelAnimation {
            id: flipAnimation
            NumberAnimation {
                target: cell; property: "flipX"; to: 0
                duration: root.changeAnimationDuration; easing.type: Easing.OutCubic
            }
            NumberAnimation {
                target: cell; property: "flipY"; to: 0
                duration: root.changeAnimationDuration; easing.type: Easing.OutCubic
            }
            NumberAnimation {
                target: cell; property: "flipScaleX"; to: 1
                duration: root.changeAnimationDuration; easing.type: Easing.OutCubic
            }
            NumberAnimation {
                target: cell; property: "flipScaleY"; to: 1
                duration: root.changeAnimationDuration; easing.type: Easing.OutCubic
            }
            NumberAnimation {
                target: cell; property: "opacity"; to: 1
                duration: root.changeAnimationDuration; easing.type: Easing.OutCubic
            }
        }
        Accessible.role: Accessible.ListItem
        Accessible.name: {
            if (!photo) {
                return qsTr("Loading photo")
            }
            const parts = [photo.fileName,
                           rating > 0 ? qsTr("%n star(s)", "", rating) : qsTr("Unrated")]
            if (edited) {
                parts.push(qsTr("Edited"))
            }
            if (colorLabels !== 0) {
                parts.push(cellLabelDots.Accessible.name)
            }
            if (deleteMark) {
                parts.push(qsTranslate("ThumbnailDeleteMark", "Marked for deletion"))
            }
            return parts.join(", ")
        }
        Accessible.selected: selected

        // The card, as the tile layer draws it.
        Item {
            anchors.fill: parent
            anchors.margins: root.cellGap / 2

            Item {
                id: thumbWell
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: root.cardInset
                height: Math.max(32, parent.height - root.textAreaHeight - root.cardInset * 2)

                // The photo frame, 2 px inside the well; the painted size is the photo fitted
                // into it.
                Item {
                    id: photoFrame
                    anchors.fill: parent
                    anchors.margins: 2
                    readonly property bool wider: cell.aspectRatio > 0 && width > 0 && height > 0
                                                  && width / height > cell.aspectRatio
                    readonly property real paintedWidth: cell.aspectRatio > 0 && wider
                                                         ? height * cell.aspectRatio : width
                    readonly property real paintedHeight: cell.aspectRatio > 0 && !wider
                                                          ? width / cell.aspectRatio : height
                }

                SourceChangedThumbnailIcon {
                    anchors.top: parent.top
                    anchors.left: parent.left
                    anchors.margins: appTheme.spaceXs
                    visible: root.sourceChangedEntries[String(cell.fileId >>> 0)] === true
                }
                // Edit mark: a chip on the top-right corner of the photo.
                ThumbnailEditMark {
                    image: photoFrame
                    compact: root.compactText
                    edited: cell.edited
                    editedAt: cell.photo ? cell.photo.editedAt : undefined
                    versionName: cell.photo && cell.photo.editVersionName
                                 ? String(cell.photo.editVersionName) : ""
                }
            }

            Item {
                id: captionArea
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.margins: root.cardInset
                height: root.textAreaHeight
                visible: root.textAreaHeight > 0

                // File-name line: the name and (8 and 11 columns) the filled stars. The file
                // name elides first.
                Item {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    height: 18

                    Label {
                        id: cellName
                        objectName: "albumSectionName"
                        anchors.left: parent.left
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.min(implicitWidth, Math.max(0, parent.width
                                        - (nameTrailing.width > 0
                                           ? nameTrailing.width + nameTrailing.anchors.leftMargin
                                           : 0)))
                        text: cell.photo ? cell.photo.fileName : ""
                        color: cell.deleteMark ? appTheme.textMutedColor : appTheme.textColor
                        font.family: appTheme.dataFontFamily
                        font.pixelSize: appTheme.fontSizeCaption
                        elide: Text.ElideRight
                    }

                    Row {
                        id: nameTrailing
                        anchors.left: cellName.right
                        anchors.leftMargin: cellLabelDots.visible ? cellLabelDots.leadingGap : 4
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 3

                        ThumbnailColorLabelDots {
                            id: cellLabelDots
                            objectName: "albumSectionLabelDots"
                            anchors.verticalCenter: parent.verticalCenter
                            labels: cell.colorLabels
                            compact: root.compactText
                            ringColor: cell.hovered ? appTheme.hoverColor
                                                    : appTheme.cardSurfaceColor
                        }

                        ThumbnailStarRating {
                            objectName: "albumSectionCompactStars"
                            anchors.verticalCenter: parent.verticalCenter
                            visible: root.compactText && cell.rating > 0
                            photoId: cell.fileId
                            rating: cell.rating
                            interactive: false
                        }
                    }
                }

                // Date line (2 to 6 columns): the capture date and the star control.
                Item {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 18
                    visible: !root.compactText

                    Label {
                        anchors.left: parent.left
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.max(0, cellStars.x - 4)
                        text: cell.photo && cell.photo.captureDate
                              ? String(cell.photo.captureDate) : ""
                        color: appTheme.textMutedColor
                        font.family: appTheme.dataFontFamily
                        font.pixelSize: appTheme.fontSizeCaption
                        elide: Text.ElideRight
                    }

                    ThumbnailStarRating {
                        id: cellStars
                        objectName: "albumSectionStars"
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        photoId: cell.fileId
                        rating: cell.rating
                        interactive: root.starsInteractive
                        handlesPointer: true
                        cardHovered: cell.hovered
                        pixelSize: appTheme.fontSizeBody
                        onRatingRequested: function(rating) {
                            const item = root.occurrenceItem(cell.photo, cell.occurrenceKey)
                            if (item) {
                                root.ratingRequested(item, rating)
                            }
                        }
                    }
                }
            }
        }

        PhotoStackDisclosure {
            id: stackDisclosure
            x: root.cardInset
            y: root.cardInset
            z: 4
            occurrenceKey: cell.occurrenceKey
            matchingCount: Number(cell.stackItem.fragmentMatchCount || 0)
            matchingPosition: Number(cell.stackItem.fragmentPosition || 1)
            filtered: library.hasActiveFilter
            queryCount: Number(cell.stackItem.queryMatchCount || 0)
            totalCount: Number(cell.stackItem.stackTotal || 0)
            expanded: cell.stackItem.stackExpanded === true
            temporaryCover: cell.stackItem.temporaryCover === true
            availableWidth: cell.width - root.cardInset * 2
            compact: root.visualColumns >= 8 || availableWidth < fullTextWidth
            interactive: !library.queryUpdating
            onToggled: { root.captureChange(); library.ToggleStack(occurrenceKey) }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: appTheme.inspectorHeaderActionSize + appTheme.spaceSm
            spacing: appTheme.spaceXs

            Item { Layout.fillWidth: true }
            TextAction {
                objectName: "albumSectionExpandAll"
                text: qsTr("Expand all")
                accessibleText: qsTr("Expand all groups")
                onActivated: root.sections.ExpandAll()
            }
            TextAction {
                objectName: "albumSectionCollapseAll"
                text: qsTr("Collapse all")
                accessibleText: qsTr("Collapse all groups")
                onActivated: root.sections.CollapseAll()
            }
        }

        ListView {
            id: list
            objectName: "albumSectionList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: root.sections
            reuseItems: true
            cacheBuffer: Math.max(0, height)
            boundsBehavior: Flickable.StopAtBounds
            // Room for the folder section above the first row; the rows keep their offsets.
            topMargin: root.topInset
            ScrollBar.vertical: AlcedoScrollBar { id: listScrollBar }

            // The cards and the photos of every cell, below the rows (#1550). A child declared in
            // a ListView stays on the view: the layer covers the viewport.
            LibraryPhotoTileLayer {
                id: tileLayer
                objectName: "albumSectionTileLayer"
                z: -1
                anchors.fill: parent
                sectionRows: true
                contentY: list.contentY
                cellWidth: root.cellWidth
                cellHeight: root.photoRowHeight
                cellMargin: root.cellGap / 2
                pinMaxEdge: root.desiredMaxEdge
                // A drag of the scroll bar pins the photos where it rests, not the rows that it
                // passes.
                scrollDragging: listScrollBar.pressed
                hoveredIndex: root.hoveredOccurrence
                focusedIndex: root.activeFocus ? root.focusOccurrence : -1
                transitionDuration: appTheme.reduceMotion ? 0 : root.changeAnimationDuration
                changeTransitionLimit: root.changeAnimationLimit
                cardMode: true
                fitPhoto: true
                wellInset: root.cardInset
                textHeight: root.textAreaHeight
                textGap: 0
                minWellHeight: 32
                photoInset: 2
                cardRadius: appTheme.panelRadius
                wellRadius: appTheme.badgeRadius
                wellBorderWidth: 0
                photoRadius: 0
                compactMarks: root.compactText
                missingIconSize: root.visualColumns >= 11 ? 18 : 24
            }

            // In the content of the list, above the first row: it scrolls with the rows. The
            // tiles take their own presses; a wheel over the section scrolls the list.
            LibraryFolderSection {
                id: folderSection
                // A child declared in a ListView stays on the view; the content item scrolls.
                parent: list.contentItem
                z: 2
                y: -height
                width: list.width
                folders: root.folderSectionRows
                photoCellWidth: root.cellWidth
                compact: root.compactText
                cellPadding: root.cardInset
                onFolderActivated: function(folderId) { root.folderActivated(folderId) }
            }

            onContentYChanged: {
                visibleRowsTimer.restart()
                root.trackScrollAnchor()
            }
            onHeightChanged: {
                visibleRowsTimer.restart()
                Qt.callLater(root.applyPendingScrollAnchor)
            }
            onCountChanged: {
                visibleRowsTimer.restart()
                Qt.callLater(root.applyPendingScrollAnchor)
            }

            delegate: Item {
                id: rowItem
                required property int index
                required property int rowKind
                required property int groupIndex
                required property string groupTitle
                required property bool groupUnknown
                required property var photoCount
                required property bool collapsed
                required property var firstOccurrence
                required property var occurrenceCount
                required property var fileIds
                property bool inUse: true
                // A zoom level without text: the offsets of the occurrences that get a cell.
                readonly property var markedOffsets: root.markedCellsOnly && rowKind === 1
                                                     ? root.markedOffsetsOf(Number(firstOccurrence),
                                                                            Number(occurrenceCount))
                                                     : []
                // In-place change of a header row (photo rows move their cells instead).
                property real flipX: 0
                property real flipY: 0

                width: ListView.view ? ListView.view.width : 0
                height: rowKind === 0 ? root.headerHeight : root.photoRowHeight
                transform: Translate { x: rowItem.flipX; y: rowItem.flipY }

                ListView.onPooled: {
                    inUse = false
                    finishFlips()
                }
                ListView.onReused: inUse = true

                // The tile layer draws the cells of the photo rows in use.
                function registerTiles() {
                    if (!tileLayer) {
                        return
                    }
                    if (rowKind === 1 && inUse) {
                        tileLayer.setSectionRow(rowItem, Number(firstOccurrence),
                                                Number(occurrenceCount))
                    } else {
                        tileLayer.removeSectionRow(rowItem)
                    }
                }
                onRowKindChanged: registerTiles()
                onFirstOccurrenceChanged: registerTiles()
                onOccurrenceCountChanged: registerTiles()
                onInUseChanged: registerTiles()
                Component.onCompleted: registerTiles()
                Component.onDestruction: {
                    if (tileLayer) {
                        tileLayer.removeSectionRow(rowItem)
                    }
                }

                function cellCount() {
                    return rowKind === 1 ? cellRepeater.count : 0
                }
                function cellAt(column) {
                    return cellRepeater.itemAt(column)
                }
                function startFlip(dx, dy, fromOpacity) {
                    headerFlipAnimation.stop()
                    flipX = dx
                    flipY = dy
                    opacity = fromOpacity
                    headerFlipAnimation.restart()
                }
                function finishFlips() {
                    headerFlipAnimation.stop()
                    flipX = 0
                    flipY = 0
                    opacity = 1
                    for (let c = 0; c < cellRepeater.count; ++c) {
                        const cell = cellRepeater.itemAt(c)
                        if (cell) {
                            cell.finishFlip()
                        }
                    }
                }
                ParallelAnimation {
                    id: headerFlipAnimation
                    NumberAnimation {
                        target: rowItem; property: "flipX"; to: 0
                        duration: root.changeAnimationDuration; easing.type: Easing.OutCubic
                    }
                    NumberAnimation {
                        target: rowItem; property: "flipY"; to: 0
                        duration: root.changeAnimationDuration; easing.type: Easing.OutCubic
                    }
                    NumberAnimation {
                        target: rowItem; property: "opacity"; to: 1
                        duration: root.changeAnimationDuration; easing.type: Easing.OutCubic
                    }
                }

                // Header: separate title, count, and disclosure roles.
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: appTheme.spaceSm
                    anchors.rightMargin: appTheme.spaceSm
                    visible: rowItem.rowKind === 0
                    spacing: appTheme.spaceSm

                    Item {
                        id: disclosure
                        Layout.preferredWidth: appTheme.inspectorHeaderActionSize
                        Layout.preferredHeight: appTheme.inspectorHeaderActionSize
                        activeFocusOnTab: rowItem.rowKind === 0
                        Accessible.role: Accessible.Button
                        Accessible.name: rowItem.collapsed
                                         ? qsTr("Expand %1").arg(headerTitle.fullText)
                                         : qsTr("Collapse %1").arg(headerTitle.fullText)
                        Accessible.onPressAction: toggle()
                        function toggle() {
                            root.sections.SetGroupCollapsed(rowItem.groupIndex, !rowItem.collapsed)
                        }
                        Keys.onPressed: function(event) {
                            if (event.key === Qt.Key_Space || event.key === Qt.Key_Return
                                    || event.key === Qt.Key_Enter) {
                                disclosure.toggle()
                                event.accepted = true
                            }
                        }
                        Rectangle {
                            anchors.fill: parent
                            radius: appTheme.badgeRadius
                            color: disclosureHit.containsMouse ? appTheme.buttonHoveredFillColor
                                                               : "transparent"
                            border.width: disclosure.activeFocus ? 1 : 0
                            border.color: appTheme.textMutedColor
                        }
                        Text {
                            anchors.centerIn: parent
                            text: rowItem.collapsed ? "▸" : "▾"
                            color: appTheme.textMutedColor
                            font.pixelSize: appTheme.fontSizeBody
                        }
                        MouseArea {
                            id: disclosureHit
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: disclosure.toggle()
                        }
                    }

                    Label {
                        id: headerTitle
                        readonly property string fullText:
                            root.groupTitleText(rowItem.groupTitle, rowItem.groupUnknown)
                        Layout.fillWidth: true
                        text: fullText
                        elide: Text.ElideRight
                        maximumLineCount: 1
                        color: appTheme.textColor
                        font.family: appTheme.uiFontFamily
                        font.pixelSize: appTheme.fontSizeTitle
                        font.weight: appTheme.fontWeightStrong
                        Accessible.role: Accessible.Heading
                        Accessible.name: fullText
                    }

                    Label {
                        text: qsTr("%n photo(s)", "", Number(rowItem.photoCount))
                        color: appTheme.textMutedColor
                        font.family: appTheme.dataFontFamily
                        font.pixelSize: appTheme.fontSizeCaption
                    }
                }

                // Photo row: the pointer input of its cells, and at most columnCount cells.
                MouseArea {
                    id: rowHit
                    anchors.fill: parent
                    visible: rowItem.rowKind === 1
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    cursorShape: occurrenceAt(mouseX) >= 0 ? Qt.PointingHandCursor
                                                           : Qt.ArrowCursor

                    // Occurrence of the cell under @p x, or -1.
                    function occurrenceAt(x) {
                        const column = Math.floor(x / root.cellWidth)
                        return column >= 0 && column < Number(rowItem.occurrenceCount)
                               ? Number(rowItem.firstOccurrence) + column : -1
                    }
                    function fileIdAt(occurrence) {
                        const column = occurrence - Number(rowItem.firstOccurrence)
                        return rowItem.fileIds && column >= 0 && column < rowItem.fileIds.length
                               ? Number(rowItem.fileIds[column]) : 0
                    }
                    // Selection item of the occurrence under @p x; null for a photo that is not
                    // loaded.
                    function itemAt(x) {
                        const occurrence = occurrenceAt(x)
                        if (occurrence < 0) {
                            return null
                        }
                        const photo = root.photoFor(fileIdAt(occurrence), root.photoRevision)
                        const stack = library.displayModel.getStackAt(occurrence)
                        return root.occurrenceItem(photo, stack.occurrenceKey || "")
                    }

                    onPositionChanged: function(mouse) {
                        root.hoveredOccurrence = occurrenceAt(mouse.x)
                    }
                    onExited: {
                        const first = Number(rowItem.firstOccurrence)
                        if (root.hoveredOccurrence >= first
                                && root.hoveredOccurrence < first + Number(rowItem.occurrenceCount)) {
                            root.hoveredOccurrence = -1
                        }
                    }
                    onPressed: function(mouse) {
                        root.forceActiveFocus()
                        const item = itemAt(mouse.x)
                        if (!item) {
                            return
                        }
                        if (mouse.button === Qt.RightButton) {
                            root.imageFocused(item, root.photos.rowByElementId(item.elementId))
                            const scenePoint = rowHit.mapToItem(null, mouse.x, mouse.y)
                            root.contextMenuRequested(item, scenePoint.x, scenePoint.y)
                        }
                    }
                    onClicked: function(mouse) {
                        if (mouse.button !== Qt.LeftButton) {
                            return
                        }
                        const occurrence = occurrenceAt(mouse.x)
                        const item = itemAt(mouse.x)
                        if (!item) {
                            return
                        }
                        root.focusOccurrence = occurrence
                        root.imageFocused(item, root.photos.rowByElementId(item.elementId))
                        if (ShortcutRegistry.modifierMatches("library.extendSelection",
                                                             mouse.modifiers)
                                && root.anchorOccurrence >= 0) {
                            root.selectRange(root.anchorOccurrence, occurrence,
                                             ShortcutRegistry.modifierMatches(
                                                 "library.toggleSelection", mouse.modifiers))
                        } else if (ShortcutRegistry.modifierMatches("library.toggleSelection",
                                                                    mouse.modifiers)) {
                            root.imageSelectionChanged(item.elementId, item.imageId,
                                                       item.fileName, item.isHdr === true,
                                                       !root.isSelected(item.elementId))
                            root.anchorOccurrence = occurrence
                        } else {
                            root.replaceSelection([item])
                            root.anchorOccurrence = occurrence
                        }
                    }
                    onDoubleClicked: function(mouse) {
                        const item = itemAt(mouse.x)
                        if (item && mouse.button === Qt.LeftButton) {
                            appModules.workspaceRouter.openEditor(item.elementId, item.imageId)
                        }
                    }
                    onWheel: function(wheel) {
                        // A zoom step needs one wheel notch (120); a touchpad sends smaller
                        // steps, which add up. The cell under the pointer keeps its place. Wheel
                        // forward shows fewer, larger photos (a lower zoom level), as in the
                        // editor viewport.
                        if (wheel.modifiers & Qt.ControlModifier) {
                            const angle = wheel.angleDelta.y
                            if (angle !== 0 && (root.zoomWheelAngle > 0) !== (angle > 0)) {
                                root.zoomWheelAngle = 0
                            }
                            root.zoomWheelAngle += angle
                            let level = root.zoomLevel
                            while (Math.abs(root.zoomWheelAngle) >= 120) {
                                const notch = root.zoomWheelAngle > 0 ? 1 : -1
                                root.zoomWheelAngle -= notch * 120
                                level = Math.max(0, Math.min(root.zoomColumns.length - 1,
                                                             level - notch))
                            }
                            if (level !== root.zoomLevel) {
                                const p = rowHit.mapToItem(list, wheel.x, wheel.y)
                                root.zoomFocusX = p.x
                                root.zoomFocusY = p.y
                                root.zoomChanged(level)
                            }
                            wheel.accepted = true
                            return
                        }
                        wheel.accepted = false
                    }
                }

                Item {
                    visible: rowItem.rowKind === 1
                    Repeater {
                        id: cellRepeater
                        model: rowItem.rowKind !== 1 ? 0
                               : (root.markedCellsOnly ? rowItem.markedOffsets
                                                       : Number(rowItem.occurrenceCount))
                        delegate: PhotoCell {
                            required property var modelData
                            // Column of the cell in the row (the offset of its occurrence).
                            readonly property int column: Number(modelData)
                            x: column * root.cellWidth
                            occurrence: Number(rowItem.firstOccurrence) + column
                            fileId: rowItem.fileIds && column < rowItem.fileIds.length
                                    ? Number(rowItem.fileIds[column]) : 0
                            groupTitle: rowItem.groupTitle
                            groupUnknown: rowItem.groupUnknown
                        }
                    }
                }
            }
        }
    }

    // Removed headers of an in-place change or a zoom fade out here, over the list, at their old
    // viewport positions; the tile layer fades out the removed photos.
    Item {
        id: ghostLayer
        objectName: "albumSectionChangeGhosts"
        // The column layout fills the view, so the list position is a view position.
        x: list.x
        y: list.y
        width: list.width
        height: list.height
        clip: true
        z: 2
    }

    Component {
        id: changeGhostComponent
        Item {
            id: ghost
            property string title: ""
            Label {
                anchors.left: parent.left
                anchors.leftMargin: appTheme.spaceSm * 2 + appTheme.inspectorHeaderActionSize
                anchors.verticalCenter: parent.verticalCenter
                text: ghost.title
                color: appTheme.textColor
                font.family: appTheme.uiFontFamily
                font.pixelSize: appTheme.fontSizeTitle
                font.weight: appTheme.fontWeightStrong
            }
            NumberAnimation on opacity {
                from: 1
                to: 0
                duration: root.changeAnimationDuration
                easing.type: Easing.OutCubic
                onFinished: ghost.destroy()
            }
        }
    }

    Timer {
        id: visibleRowsTimer
        interval: 0
        repeat: false
        onTriggered: root.requestVisibleRows()
    }
}
