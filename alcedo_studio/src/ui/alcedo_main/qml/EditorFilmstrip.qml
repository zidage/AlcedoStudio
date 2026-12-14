import QtQuick
import "PhotoFlags.js" as PhotoFlags
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import Alcedo.Main 1.0

// Bottom filmstrip dock for EditorWorkspace.
// Phase 7C: the editor filmstrip reuses the library thumbnail model and the
// shared Library selection. A tile has two independent states: editing (the
// image that the editor shows) and selected (the image is in the Library
// selection). Opening an image from the strip also makes it the selection.
// The open image always has one filmstrip position: its tile in the list, or, when the
// current Library list does not hold it (a collection, filter, or search change while it is
// open), a separate slot before the list. The slot ends when the editor opens another image.
// Motion / surface tokens: DESIGN.md.
Item {
    id: root
    objectName: "editorFilmstrip"

    property var theme: null
    property var host: null
    property var editorSession: null
    // InteractionPolicyController is the authoritative save-checkpoint admission rule.
    property var interactionPolicy: null
    // The library selection (LibrarySelection). A delegate asks it for its own photo.
    readonly property var selection: appModules.library.selection
    property bool collapsed: editorSession ? editorSession.filmstripCollapsed : false
    // Minimum scale = current default dock proportion; live max = 50% of window.
    readonly property real minExpandedHeight: 168
    readonly property real hostWindowHeight: {
        const win = Window.window
        return win && win.height > 0 ? Number(win.height) : 0
    }
    readonly property real maxExpandedHeight: hostWindowHeight > 0
            ? Math.max(minExpandedHeight, hostWindowHeight * 0.5)
            : 4096
    // Drag uses a local override so QSettings is not written on every pixel.
    property real _dragExpandedHeight: -1
    readonly property real expandedHeight: {
        if (_dragExpandedHeight > 0)
            return _dragExpandedHeight
        const persisted = editorSession ? Number(editorSession.filmstripExpandedHeight) : minExpandedHeight
        return root.clampExpandedHeight(persisted)
    }
    readonly property var libraryModule: (typeof appModules !== "undefined" && appModules)
                                         ? appModules.library : null
    readonly property var thumbnailModel: libraryModule ? libraryModule.thumbnailModel : null
    readonly property var workspaceRouter: (typeof appModules !== "undefined" && appModules)
                                           ? appModules.workspaceRouter : null
    readonly property int selectedElementId: editorSession ? Number(editorSession.elementId) : 0
    readonly property int selectedIndex: {
        const _rev = root._listRevision
        return thumbnailModel && selectedElementId > 0
                ? thumbnailModel.rowByElementId(selectedElementId) : -1
    }
    // The open image when the current Library list does not hold it
    // (ImageActionsController.editorOutsideListImage, read through the host), or null. The
    // list check publishes it; the slot shows only while the list has no row for the image.
    readonly property var outsideListImage: {
        const outside = host && host.editorOutsideListImage ? host.editorOutsideListImage : null
        if (!outside || selectedIndex >= 0 || Number(outside.elementId) !== selectedElementId) {
            return null
        }
        return outside
    }
    readonly property bool showsOutsideListImage: outsideListImage !== null
    readonly property string openImageFileName: editorSession
                                                && editorSession.imageFileName !== undefined
                                                ? String(editorSession.imageFileName || "") : ""
    readonly property int currentIndex: selectedIndex >= 0 ? selectedIndex + 1 : 0
    readonly property int totalCount: thumbnailModel ? Number(thumbnailModel.count) : 0
    property string currentFileName: ""
    readonly property bool saving: editorSession
                                    && (String(editorSession.sessionState) === "Saving"
                                        || String(editorSession.sessionState) === "Switching")
    readonly property bool renderBusy: editorSession ? Boolean(editorSession.renderBusy) : false
    // Fixed decode edge — resize only scales card geometry; never re-requests thumbs.
    readonly property int filmstripThumbnailMaxEdge: 512
    property int focusIndex: selectedIndex >= 0 ? selectedIndex : 0
    property int selectionAnchorIndex: -1
    property bool _listHadFocus: false
    property bool _restoringScroll: false
    property int _pendingRevealIndex: -1
    // Keyboard target whose delegate row is not in the ListView yet; revealed
    // with ListView.Contain once the row arrives.
    property int _pendingContainIndex: -1
    property bool _heightResizing: false
    property bool _rebindingModel: false
    property int _listRevision: 0
    readonly property bool selectionEnabled: editorSession
                                             ? Boolean(editorSession.actions.canSelectImage)
                                             : (interactionPolicy
                                                ? Boolean(interactionPolicy.canSelectEditorImage)
                                                : true)
    readonly property string selectionDisabledReason: editorSession
                                                     ? ""
                                                     : (interactionPolicy
                                                        ? String(interactionPolicy.selectEditorImageReason || "")
                                                        : "")
    property bool hasImage: editorSession ? editorSession.hasImage : false
    readonly property int openImageId: editorSession ? Number(editorSession.imageId || 0) : 0
    // Rating of the open photo for the stars of the header (#1321): the list row of the photo,
    // or the stored rating of a photo that the list does not hold (refreshOpenRating).
    property int openRating: 0
    // elementId:imageId of the stored rating in openRating, or "" when it comes from a list row.
    property string _storedRatingKey: ""
    // Whether the user may rate the open photo now, and the reason when not. Reading
    // canChangeStateAsUser runs the binding again on every PolicyChanged, which also covers the
    // per-photo check.
    readonly property var openRatingPolicy: {
        const policy = (typeof appModules !== "undefined" && appModules)
                ? appModules.interactionPolicy : null
        if (!policy || !hasImage || selectedElementId <= 0 || openImageId <= 0) {
            return { allowed: false, reason: "" }
        }
        if (!policy.canChangeStateAsUser) {
            return { allowed: false, reason: String(policy.changeStateAsUserReason || "") }
        }
        const result = policy.EvaluateEditImageRating(selectedElementId)
        return {
            allowed: !result || result.allowed !== false,
            reason: result && result.reason ? String(result.reason) : ""
        }
    }

    readonly property real handleHeight: Math.max(28, handleRow.implicitHeight
                                                  + appTheme.spaceXs)
    // dockExpandProgress drives the downward fold (0 collapsed -> 1 expanded).
    // collapsed flips immediately (persisted session state); only the visual
    // height animates so the handle stays stationary and state assertions hold.
    // foldManualDrive + driveFoldProgress() pin intermediate geometry for tests.
    property real dockExpandProgress: 0
    property bool foldManualDrive: false
    property bool _motionArmed: false
    property int _foldDuration: appTheme.motionFoldOpenMs
    readonly property real dockHeight: handleHeight
                                       + (expandedHeight - handleHeight) * dockExpandProgress
    readonly property color colText: appTheme.textColor
    readonly property color colMuted: appTheme.textMutedColor
    readonly property color colHover: appTheme.buttonHoveredFillColor
    readonly property color colCardSurface: appTheme.cardSurfaceColor
    readonly property color colCardBorder: appTheme.cardBorderColor
    readonly property int panelRadius: appTheme.panelRadius
    readonly property real contentX: filmstripListView ? filmstripListView.contentX : 0

    function clampExpandedHeight(value) {
        const lo = minExpandedHeight
        const hi = Math.max(lo, maxExpandedHeight)
        return Math.max(lo, Math.min(hi, Number(value)))
    }

    function setExpandedHeightLive(value) {
        _dragExpandedHeight = root.clampExpandedHeight(value)
    }

    function commitExpandedHeight() {
        const value = root.clampExpandedHeight(
            _dragExpandedHeight > 0 ? _dragExpandedHeight : expandedHeight)
        _dragExpandedHeight = -1
        if (editorSession && editorSession.filmstripExpandedHeight !== undefined) {
            editorSession.filmstripExpandedHeight = value
        }
    }

    function storeFilmstripScroll() {
        if (_restoringScroll || !filmstripListView) {
            return
        }
        const value = Math.max(0, filmstripListView.contentX)
        if (host && host.contentX !== undefined) {
            host.contentX = value
        }
        if (editorSession && editorSession.filmstripScrollPosition !== undefined) {
            editorSession.filmstripScrollPosition = value
        }
    }

    function savedFilmstripScroll() {
        if (host && host.contentX !== undefined) {
            return Number(host.contentX || 0)
        }
        return editorSession && editorSession.filmstripScrollPosition !== undefined
                ? Number(editorSession.filmstripScrollPosition || 0)
                : 0
    }

    function refreshCurrentFileName() {
        let name = ""
        if (showsOutsideListImage) {
            name = openImageFileName
        } else if (thumbnailModel && selectedIndex >= 0 && thumbnailModel.getItemAt) {
            const row = thumbnailModel.getItemAt(selectedIndex)
            if (row && row.fileName) {
                name = String(row.fileName)
            }
        }
        currentFileName = name
        refreshOpenRating(false)
    }

    // Reads the rating of the open photo from its list row. A photo without a row reads its
    // stored rating once per photo, and again when @p rereadStored is set (after a rating write).
    function refreshOpenRating(rereadStored) {
        if (thumbnailModel && selectedIndex >= 0 && thumbnailModel.getItemAt) {
            const row = thumbnailModel.getItemAt(selectedIndex)
            if (row && Number(row.elementId) === selectedElementId) {
                _storedRatingKey = ""
                openRating = Math.max(0, Math.min(5, Number(row.rating || 0)))
                return
            }
        }
        const images = (typeof appModules !== "undefined" && appModules) ? appModules.images : null
        if (!hasImage || selectedElementId <= 0 || openImageId <= 0 || !images) {
            _storedRatingKey = ""
            openRating = 0
            return
        }
        const key = selectedElementId + ":" + openImageId
        if (key === _storedRatingKey && !rereadStored) {
            return
        }
        _storedRatingKey = key
        const stored = images.GetImageRating(selectedElementId, openImageId)
        openRating = stored && stored.success === true
                ? Math.max(0, Math.min(5, Number(stored.rating || 0)))
                : 0
    }

    // A click on the header stars; the editor rating shortcuts take the same path in Main.
    function rateOpenImage(rating) {
        if (host && host.requestSetOpenEditorImageRating) {
            host.requestSetOpenEditorImageRating(rating)
        }
    }

    function restoreFilmstripScroll() {
        if (!filmstripListView) {
            return
        }

        if (_pendingRevealIndex >= 0) {
            if (_pendingRevealIndex >= filmstripListView.count) {
                return
            }
            _restoringScroll = true
            filmstripListView.positionViewAtIndex(_pendingRevealIndex, ListView.Beginning)
            _restoringScroll = false
            _pendingRevealIndex = -1
            root.storeFilmstripScroll()
            return
        }

        if (_pendingContainIndex >= 0) {
            if (_pendingContainIndex >= filmstripListView.count) {
                return
            }
            const index = _pendingContainIndex
            _pendingContainIndex = -1
            root.revealIndexIfHidden(index)
            return
        }

        const maxX = Math.max(0, filmstripListView.contentWidth - filmstripListView.width)
        const savedX = Math.max(0, root.savedFilmstripScroll())
        _restoringScroll = true
        filmstripListView.contentX = Math.min(savedX, maxX)
        _restoringScroll = false
    }

    function scheduleScrollRestore() {
        scrollRestoreTimer.restart()
    }

    function bumpListRevision() {
        _listRevision += 1
    }

    function rebindThumbnailModel() {
        if (_rebindingModel || !filmstripListView) {
            return
        }
        _rebindingModel = true
        filmstripListView.model = null
        filmstripListView.model = root.thumbnailModel
        _rebindingModel = false
        root.bumpListRevision()
    }

    function clearPersistedFilmstripScroll() {
        if (host && host.contentX !== undefined) {
            host.contentX = 0
        }
        if (editorSession && editorSession.filmstripScrollPosition !== undefined) {
            editorSession.filmstripScrollPosition = 0
        }
    }

    function maybeLoadMoreThumbnails() {
        if (!libraryModule || !thumbnailModel || !filmstripListView
                || _rebindingModel || _restoringScroll) {
            return
        }
        if (!thumbnailModel.hasMore || thumbnailModel.loading) {
            return
        }
        const threshold = Math.max(filmstripListView.width * 0.5, 240)
        const maxX = Math.max(0, filmstripListView.contentWidth - filmstripListView.width)
        if (filmstripListView.contentX >= maxX - threshold) {
            libraryModule.LoadMoreThumbnails()
        }
    }

    function revealCurrentImageInStrip() {
        if (root.applyFilmstripScrollTarget()) {
            return
        }
        if (selectedIndex >= 0) {
            root.revealIndexAtBeginning(selectedIndex)
        }
    }

    function revealIndexAtBeginning(index) {
        const target = Number(index)
        if (target < 0 || target >= totalCount) {
            return
        }
        selectionAnchorIndex = target
        _pendingRevealIndex = target
        scheduleScrollRestore()
    }

    // Scrolls the strip by the smallest amount that shows the whole tile: a
    // visible tile keeps contentX, a tile past the right edge lands at the
    // right edge, and a tile before the left edge lands at the left edge.
    function revealIndexIfHidden(index) {
        const target = Number(index)
        if (!filmstripListView || target < 0 || target >= totalCount) {
            return
        }
        if (target >= filmstripListView.count) {
            _pendingContainIndex = target
            scheduleScrollRestore()
            return
        }
        _pendingContainIndex = -1
        filmstripListView.positionViewAtIndex(target, ListView.Contain)
        root.storeFilmstripScroll()
    }

    function applyFilmstripScrollTarget() {
        if (!host || !thumbnailModel || host.filmstripScrollTargetElementId === undefined) {
            return false
        }
        const elementId = Number(host.filmstripScrollTargetElementId || 0)
        if (elementId <= 0) {
            return false
        }

        let index = Number(host.filmstripScrollTargetIndex)
        if (index < 0 && thumbnailModel.rowByElementId) {
            index = thumbnailModel.rowByElementId(elementId)
        }
        if (index < 0 || index >= totalCount) {
            return false
        }

        root.revealIndexAtBeginning(index)
        if (host.clearFilmstripScrollTarget) {
            host.clearFilmstripScrollTarget(elementId)
        }
        return true
    }

    function notifyImageInteraction(item, index) {
        if (!item || !host) {
            return
        }
        if (host.setFocusedImage) {
            host.setFocusedImage(item)
        }
        if (host.requestLibraryScrollToElement) {
            host.requestLibraryScrollToElement(Number(item.elementId), index)
        }
    }

    function keyForElement(elementId) {
        return String(Number(elementId))
    }

    function isImageSelected(elementId) {
        // Reading revision makes a binding that calls this read again after each change.
        return selection.revision >= 0 && selection.IsSelected(Number(elementId))
    }

    function selectionItemForIndex(index) {
        if (!thumbnailModel || index < 0 || index >= totalCount) {
            return null
        }
        const row = thumbnailModel.getItemAt(index)
        if (!row || Number(row.elementId) <= 0 || Number(row.imageId) <= 0) {
            return null
        }
        return {
            elementId: Number(row.elementId),
            fileId: Number(row.fileId || row.elementId),
            imageId: Number(row.imageId),
            folderId: Number(row.folderId || 0),
            scopeType: row.scopeType ? String(row.scopeType) : "",
            fileName: row.fileName ? row.fileName : qsTr("(unnamed)"),
            rating: Number(row.rating || 0),
            isHdr: row.isHdr === true
        }
    }

    function selectionItemsForRange(firstIndex, lastIndex) {
        const first = Math.min(firstIndex, lastIndex)
        const last = Math.max(firstIndex, lastIndex)
        let rows = []
        if (thumbnailModel && thumbnailModel.getItemsInRange) {
            rows = thumbnailModel.getItemsInRange(first, last)
        } else {
            for (let index = first; index <= last; ++index) {
                const item = root.selectionItemForIndex(index)
                if (item) {
                    rows.push(item)
                }
            }
        }
        const items = []
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            if (!row || Number(row.elementId) <= 0 || Number(row.imageId) <= 0) {
                continue
            }
            items.push({
                elementId: Number(row.elementId),
                fileId: Number(row.fileId || row.elementId),
                imageId: Number(row.imageId),
                folderId: Number(row.folderId || 0),
                scopeType: row.scopeType ? String(row.scopeType) : "",
                fileName: row.fileName ? row.fileName : qsTr("(unnamed)"),
                rating: Number(row.rating || 0),
                isHdr: row.isHdr === true
            })
        }
        return items
    }

    function updateSelectionAnchor(index) {
        if (index >= 0) {
            selectionAnchorIndex = index
        }
    }

    function selectRangeToIndex(index, additive) {
        if (!selectionEnabled || index < 0) {
            return
        }
        const anchor = selectionAnchorIndex >= 0 ? selectionAnchorIndex : index
        if (libraryModule && libraryModule.LoadThumbnailsThroughIndex) {
            libraryModule.LoadThumbnailsThroughIndex(Math.max(anchor, index))
        }
        const rangeItems = root.selectionItemsForRange(anchor, index)
        if (additive) {
            root.selection.AddItems(rangeItems)
        } else {
            root.replaceSelection(rangeItems)
        }
        updateSelectionAnchor(index)
    }

    // reveal: keyboard moves pass true so the focused tile stays on screen. A
    // mouse click targets a tile the user already sees, so it keeps contentX.
    function handleIndexSelection(index, modifiers, activate, reveal) {
        if (!selectionEnabled || index < 0 || index >= totalCount) {
            return
        }
        const item = root.selectionItemForIndex(index)
        if (!item) {
            return
        }

        focusCurrentIndex(index)
        filmstripListView.forceActiveFocus()
        if (reveal === true) {
            root.revealIndexIfHidden(index)
        }
        const shift = (modifiers & Qt.ShiftModifier) !== 0
        const control = (modifiers & Qt.ControlModifier) !== 0
        if (shift) {
            root.selectRangeToIndex(index, control)
        } else if (control) {
            root.imageSelectionChanged(item.elementId, item.imageId, item.fileName,
                                       item.isHdr === true, !root.isImageSelected(item.elementId))
            root.updateSelectionAnchor(index)
        } else {
            root.replaceSelection([item])
            root.updateSelectionAnchor(index)
        }

        if (activate) {
            root.activateImage(index)
        } else {
            // Selection from this filmstrip never puts the tile at the
            // beginning; only keyboard moves scroll, and only by the reveal
            // above. Library-originated requests go through
            // applyFilmstripScrollTarget.
            root.notifyImageInteraction(item, index)
        }
    }

    function selectAllImages() {
        if (!selectionEnabled) {
            return
        }
        // The same backend Select All as the library (every photo of the query).
        if (host && host.selectAllCurrentAlbum) {
            host.selectAllCurrentAlbum()
        } else {
            appModules.library.SelectAllInCurrentView()
        }
        selectionAnchorIndex = 0
    }

    function restoreFocusAfterFold() {
        if (collapsed) {
            collapseHandle.forceActiveFocus()
        } else if (_listHadFocus) {
            filmstripListView.forceActiveFocus()
        }
    }

    function focusCurrentIndex(index) {
        if (totalCount <= 0) {
            focusIndex = -1
            return
        }
        focusIndex = Math.max(0, Math.min(totalCount - 1, index))
    }

    function moveFocus(delta, modifiers) {
        if (totalCount <= 0) {
            return
        }
        const nextIndex = Math.max(0, Math.min(totalCount - 1, focusIndex + delta))
        root.handleIndexSelection(nextIndex, modifiers || 0, false, true)
    }

    function nextPhotoForFlag(elementId) {
        const index = thumbnailModel ? thumbnailModel.rowByElementId(elementId) : -1
        const next = index >= 0 ? selectionItemForIndex(index + 1) : null
        return next ? next.elementId : 0
    }

    function nextPhotoFlagPosition(elementId) {
        const index = thumbnailModel ? thumbnailModel.rowByElementId(elementId) : -1
        return index >= 0 && !libraryModule.grouped && index + 1 < libraryModule.totalCount
                ? index + 1 : -1
    }

    function advanceAfterFlag(elementId, locatedPhoto) {
        const index = thumbnailModel ? thumbnailModel.rowByElementId(elementId) : -1
        if (index >= 0) {
            root.handleIndexSelection(index, Qt.NoModifier, true, true)
        } else if (locatedPhoto && root.selectionEnabled && root.workspaceRouter) {
            root.replaceSelection([locatedPhoto])
            root.workspaceRouter.openEditor(elementId, Number(locatedPhoto.imageId))
        }
    }

    function activateAdjacentImage(delta) {
        // Left/Right open the adjacent image and move the selection with it, so
        // the editing tile is also the only selected tile. Out-of-range indices
        // are inert.
        root.handleIndexSelection(focusIndex + delta, Qt.NoModifier, true, true)
    }

    function activateFocused() {
        activateImage(focusIndex)
    }

    function driveFoldProgress(value) {
        foldManualDrive = true
        dockExpandProgress = Math.max(0, Math.min(1, value))
    }

    function endFoldDrive() {
        foldManualDrive = false
        dockExpandProgress = collapsed ? 0 : 1
    }

    onCollapsedChanged: {
        if (collapsed) {
            _listHadFocus = filmstripListView ? filmstripListView.activeFocus : false
            // Drop any in-flight resize so collapse geometry stays at handle height.
            if (_heightResizing || _dragExpandedHeight > 0) {
                commitExpandedHeight()
                _heightResizing = false
            }
        }
        _foldDuration = collapsed ? appTheme.motionFoldCloseMs : appTheme.motionFoldOpenMs
        if (!foldManualDrive) {
            dockExpandProgress = collapsed ? 0 : 1
        }
        focusRestoreTimer.restart()
    }
    onMaxExpandedHeightChanged: {
        if (_heightResizing)
            return
        if (editorSession && editorSession.filmstripExpandedHeight !== undefined) {
            const clamped = root.clampExpandedHeight(editorSession.filmstripExpandedHeight)
            if (Math.abs(clamped - Number(editorSession.filmstripExpandedHeight)) > 0.5) {
                editorSession.filmstripExpandedHeight = clamped
            }
        }
    }
    onSelectedIndexChanged: {
        // Update focus/label only. Keyboard moves reveal their tile in
        // handleIndexSelection; Library-originated reveals go through
        // applyFilmstripScrollTarget.
        refreshCurrentFileName()
        if (selectedIndex >= 0) {
            focusIndex = selectedIndex
        }
    }
    onShowsOutsideListImageChanged: {
        refreshCurrentFileName()
        // Keyboard focus starts on the slot: Right moves to the first tile of the list.
        if (showsOutsideListImage) {
            focusIndex = -1
        }
    }
    onOpenImageFileNameChanged: refreshCurrentFileName()
    onOpenImageIdChanged: refreshOpenRating(false)
    onHasImageChanged: refreshOpenRating(false)
    onTotalCountChanged: {
        refreshCurrentFileName()
        if (totalCount <= 0) {
            focusIndex = -1
        } else if (focusIndex >= totalCount || (focusIndex < 0 && !showsOutsideListImage)) {
            focusIndex = showsOutsideListImage
                    ? -1
                    : Math.max(0, Math.min(totalCount - 1, selectedIndex))
        }
        if (!_rebindingModel) {
            applyFilmstripScrollTarget()
            scheduleScrollRestore()
        }
    }
    Component.onCompleted: {
        // Snap to the persisted collapse state on load (no open animation).
        dockExpandProgress = collapsed ? 0 : 1
        _motionArmed = true
        refreshCurrentFileName()
        // Prefer an explicit Library reveal target; otherwise the list restores
        // the saved contentX (no jump to selected as leftmost).
        applyFilmstripScrollTarget()
    }
    Behavior on dockExpandProgress {
        enabled: root._motionArmed && !root.foldManualDrive
        NumberAnimation {
            duration: appTheme.reduceMotion ? 0 : root._foldDuration
            easing.type: appTheme.motionEasing
        }
    }

    Timer {
        id: scrollRestoreTimer
        interval: 0
        repeat: false
        onTriggered: root.restoreFilmstripScroll()
    }

    Timer {
        id: focusRestoreTimer
        interval: 0
        repeat: false
        onTriggered: root.restoreFocusAfterFold()
    }

    Connections {
        target: root.host
        ignoreUnknownSignals: true
        function onFilmstripScrollRequestIdChanged() {
            root.applyFilmstripScrollTarget()
        }
        function onEditorImageRatingRevisionChanged() {
            root.refreshOpenRating(true)
        }
    }

    Connections {
        target: root.thumbnailModel
        ignoreUnknownSignals: true
        function onCountChanged() {
            root.bumpListRevision()
            root.refreshCurrentFileName()
            if (root._rebindingModel) {
                return
            }
            root.applyFilmstripScrollTarget()
            root.scheduleScrollRestore()
            root.maybeLoadMoreThumbnails()
        }
        function onDataChanged() { root.refreshCurrentFileName() }
        function onModelReset() {
            root.bumpListRevision()
            root.refreshCurrentFileName()
            root.clearPersistedFilmstripScroll()
            Qt.callLater(function() {
                root.rebindThumbnailModel()
                root.revealCurrentImageInStrip()
            })
        }
        function onHasMoreChanged() { root.maybeLoadMoreThumbnails() }
        function onLoadingChanged() {
            if (!root.thumbnailModel || !root.thumbnailModel.loading) {
                root.maybeLoadMoreThumbnails()
            }
        }
    }

    signal expandRequested()
    signal collapseRequested()
    signal toggleRequested()
    signal imageActivated(int index)
    signal imageSelectionChanged(int elementId, int imageId, string fileName, bool isHdr,
                                 bool selected)
    signal replaceSelection(var items)
    signal contextMenuRequested(var item, real sceneX, real sceneY)

    function activateImage(index) {
        if (!selectionEnabled || !thumbnailModel || index < 0 || index >= totalCount) {
            return
        }
        const row = thumbnailModel.getItemAt(index)
        if (!row || Number(row.elementId) <= 0 || Number(row.imageId) <= 0) {
            return
        }
        focusCurrentIndex(index)
        filmstripListView.forceActiveFocus()
        root.notifyImageInteraction(root.selectionItemForIndex(index), index)
        if (workspaceRouter && workspaceRouter.openEditor) {
            workspaceRouter.openEditor(Number(row.elementId), Number(row.imageId))
        }
        root.imageActivated(index)
    }

    // The filmstrip shares the Main-level image context menu with the Library
    // grid: this component only resolves the clicked row into a menu item and
    // forwards the request; all actions (rating, copy/paste, delete, albums,
    // Discard on the current image) are assembled and wired by Main.
    function contextMenuItemForIndex(index) {
        if (!thumbnailModel || index < 0 || index >= totalCount) {
            return null
        }
        const row = thumbnailModel.getItemAt(index)
        if (!row || !row.elementId || Number(row.elementId) <= 0 || Number(row.imageId) <= 0) {
            return null
        }
        return {
            elementId: Number(row.elementId),
            fileId: Number(row.fileId || row.elementId),
            imageId: Number(row.imageId),
            folderId: Number(row.folderId || 0),
            scopeType: row.scopeType ? String(row.scopeType) : "",
            fileName: row.fileName ? row.fileName : qsTr("(unnamed)"),
            rating: Number(row.rating),
            isHdr: row.isHdr === true
        }
    }

    function requestContextMenuForIndex(index, sceneX, sceneY) {
        const item = contextMenuItemForIndex(index)
        if (!item) {
            return
        }
        root.contextMenuRequested(item, sceneX, sceneY)
    }

    // Layout.preferredHeight binds to dockHeight so collapse releases vertical space
    // to the viewport without destroying the filmstrip identity or model later.
    implicitHeight: dockHeight
    focus: false
    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("Editor filmstrip")
    Accessible.description: collapsed
                            ? qsTr("Collapsed filmstrip handle")
                            : qsTr("Expanded filmstrip dock")

    function toggleCollapsed() {
        if (!editorSession) {
            return
        }
        editorSession.filmstripCollapsed = !editorSession.filmstripCollapsed
        if (editorSession.filmstripCollapsed) {
            collapseRequested()
        } else {
            expandRequested()
        }
        toggleRequested()
    }

    function focusHandle() {
        collapseHandle.forceActiveFocus()
    }

    Rectangle {
        id: filmstripShell
        objectName: "editorFilmstripShell"
        anchors.fill: parent
        // Stable panel silhouette — always all four corners at panelRadius.
        // Do not couple radius to window active/focus; that looked like a bug
        // (corners only visible while the app is unfocused).
        radius: root.panelRadius
        antialiasing: true
        color: root.colCardSurface
        border.width: 1
        border.color: root.colCardBorder
        clip: true

        // Persistent focusable handle — remains keyboard- and pointer-accessible
        // when the dock is collapsed so the released height returns to the viewport.
        // When expanded, vertical drag on this row resizes the dock; click still
        // toggles collapse (drag threshold separates the click from the drag).
        Item {
            id: collapseHandle
            objectName: "editorFilmstripHandle"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            height: root.handleHeight
            focus: true
            activeFocusOnTab: true
            Accessible.role: Accessible.Button
            Accessible.name: root.collapsed ? qsTr("Expand filmstrip") : qsTr("Collapse filmstrip")
            Accessible.description: root.currentFileName.length > 0
                                    ? qsTr("Editing %1").arg(root.currentFileName)
                                    : qsTr("No image selected")
            Accessible.onPressAction: root.toggleCollapsed()

            Keys.onPressed: function(event) {
                if (event.key === Qt.Key_Space || event.key === Qt.Key_Return
                        || event.key === Qt.Key_Enter) {
                    root.toggleCollapsed()
                    event.accepted = true
                } else if (event.key === Qt.Key_Up && root.collapsed) {
                    root.toggleCollapsed()
                    event.accepted = true
                } else if (event.key === Qt.Key_Down && !root.collapsed) {
                    root.toggleCollapsed()
                    event.accepted = true
                }
            }

            Rectangle {
                objectName: "editorFilmstripHandleFocusFill"
                anchors.fill: parent
                radius: root.panelRadius
                antialiasing: true
                color: handleMouse.containsMouse || collapseHandle.activeFocus
                       ? root.colHover
                       : "transparent"
            }

            RowLayout {
                id: handleRow
                // Above handleMouse, so the rating control takes its own clicks. The labels
                // take no pointer input; their clicks still reach handleMouse.
                z: 1
                anchors.fill: parent
                anchors.leftMargin: appTheme.spaceMd
                anchors.rightMargin: appTheme.spaceMd
                spacing: appTheme.spaceMd

                Canvas {
                    id: chevron
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 14
                    Layout.alignment: Qt.AlignVCenter
                    antialiasing: true
                    onPaint: {
                        const ctx = getContext("2d")
                        ctx.clearRect(0, 0, width, height)
                        ctx.strokeStyle = root.colMuted
                        ctx.lineWidth = 1.5
                        ctx.lineCap = "round"
                        ctx.lineJoin = "round"
                        ctx.beginPath()
                        if (root.collapsed) {
                            ctx.moveTo(3, 9)
                            ctx.lineTo(7, 5)
                            ctx.lineTo(11, 9)
                        } else {
                            ctx.moveTo(3, 5)
                            ctx.lineTo(7, 9)
                            ctx.lineTo(11, 5)
                        }
                        ctx.stroke()
                    }
                    Connections {
                        target: root
                        function onCollapsedChanged() { chevron.requestPaint() }
                    }
                }

                Label {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignVCenter
                    text: {
                        if (root.totalCount <= 0 && !root.showsOutsideListImage) {
                            return qsTr("No images in filmstrip")
                        }
                        return root.currentFileName.length > 0
                                ? root.currentFileName
                                : qsTr("Image %1").arg(Math.max(1, root.currentIndex))
                    }
                    color: root.colText
                    font.pixelSize: appTheme.fontSizeBody
                    font.weight: appTheme.fontWeightStrong
                    wrapMode: Text.Wrap
                }

                Label {
                    visible: !root.selectionEnabled
                             && root.selectionDisabledReason.length > 0
                    Layout.alignment: Qt.AlignVCenter
                    Layout.maximumWidth: 180
                    text: root.selectionDisabledReason
                    color: root.colMuted
                    font.pixelSize: appTheme.fontSizeCaption
                    wrapMode: Text.Wrap
                }

                // Rating of the open photo (#1321). A click on a star sets that rating; a click
                // on the star of the current rating clears it, as on a Library card. The five
                // stars always show, and they stay while the filmstrip is collapsed.
                Item {
                    id: openRatingControl
                    objectName: "editorFilmstripRating"
                    visible: root.hasImage && root.selectedElementId > 0 && root.openImageId > 0
                    Layout.alignment: Qt.AlignVCenter
                    implicitWidth: openRatingStars.implicitWidth + 2 * appTheme.spaceSm
                    implicitHeight: openRatingStars.implicitHeight + appTheme.spaceXs

                    readonly property bool allowed: root.openRatingPolicy.allowed === true
                    readonly property string toolTipText: {
                        if (!allowed) {
                            return String(root.openRatingPolicy.reason || "")
                        }
                        const star = openRatingStars.pointerStar
                        if (star <= 0) {
                            return ""
                        }
                        if (star === openRatingStars.clampedRating) {
                            return ShortcutRegistry.decorateTooltip(qsTr("Clear rating"),
                                                                    "editor.clearRating")
                        }
                        return ShortcutRegistry.decorateTooltip(qsTr("%n star(s)", "", star),
                                                                "editor.rate" + star)
                    }

                    onAllowedChanged: {
                        if (!allowed) {
                            openRatingStars.pointerStar = 0
                        }
                    }

                    // Takes the clicks next to the stars and on disabled stars, so they do not
                    // fold the filmstrip.
                    MouseArea {
                        anchors.fill: parent
                        acceptedButtons: Qt.AllButtons
                    }

                    Rectangle {
                        anchors.fill: parent
                        radius: appTheme.spaceSm
                        color: openRatingStars.pointerInside ? root.colHover : "transparent"
                    }

                    ThumbnailStarRating {
                        id: openRatingStars
                        objectName: "editorFilmstripRatingStars"
                        anchors.centerIn: parent
                        photoId: root.selectedElementId
                        rating: root.openRating
                        interactive: true
                        // Always hovered: the five stars show for an unrated photo as well.
                        cardHovered: true
                        handlesPointer: true
                        enabled: openRatingControl.allowed
                        opacity: openRatingControl.allowed ? 1 : 0.38
                        pixelSize: appTheme.fontSizeSection
                        onRatingRequested: rating => root.rateOpenImage(rating)
                    }

                    HoverHandler {
                        id: openRatingHover
                    }
                    ToolTip.visible: openRatingHover.hovered && toolTipText.length > 0
                    ToolTip.text: toolTipText
                }
            }

            MouseArea {
                id: handleMouse
                objectName: "editorFilmstripResizeHandle"
                anchors.fill: parent
                hoverEnabled: true
                preventStealing: true
                cursorShape: root.collapsed
                             ? Qt.PointingHandCursor
                             : (root._heightResizing ? Qt.SizeVerCursor : Qt.SizeVerCursor)
                property real pressGlobalY: 0
                property real pressExpandedHeight: 0
                readonly property real dragThreshold: 4

                onPressed: function(mouse) {
                    pressGlobalY = mapToGlobal(mouse.x, mouse.y).y
                    pressExpandedHeight = root.expandedHeight
                    root._heightResizing = false
                }
                onPositionChanged: function(mouse) {
                    if (!pressed || root.collapsed)
                        return
                    const globalY = mapToGlobal(mouse.x, mouse.y).y
                    const delta = pressGlobalY - globalY  // drag up ⇒ taller dock
                    if (!root._heightResizing && Math.abs(delta) >= dragThreshold) {
                        root._heightResizing = true
                    }
                    if (root._heightResizing) {
                        root.setExpandedHeightLive(pressExpandedHeight + delta)
                    }
                }
                onReleased: function(mouse) {
                    if (root._heightResizing) {
                        root.commitExpandedHeight()
                        root._heightResizing = false
                        return
                    }
                    root._heightResizing = false
                    root.toggleCollapsed()
                }
                onCanceled: function() {
                    if (root._heightResizing) {
                        root.commitExpandedHeight()
                    }
                    root._heightResizing = false
                }
            }
        }

        // The body is clipped during the fold. The ListView keeps its expanded
        // delegate geometry even at zero visible body height, so thumbnail pins
        // are released only when a delegate is genuinely destroyed.
        Item {
            id: filmstripBody
            objectName: "editorFilmstripBody"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: collapseHandle.bottom
            anchors.bottom: parent.bottom
            visible: root.dockExpandProgress > 0.001
            opacity: root.dockExpandProgress
            clip: true

            Label {
                anchors.centerIn: filmstripListView
                visible: root.totalCount <= 0
                text: qsTr("No images")
                color: root.colMuted
                font.pixelSize: appTheme.fontSizeBody
            }

            // The open image that the current list does not hold. It is the editing tile, so
            // it has the editing ring; it has no selection and no menu of its own.
            Item {
                id: outsideListSlot
                objectName: "editorFilmstripOutsideListSlot"
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.leftMargin: appTheme.spaceSm
                anchors.topMargin: appTheme.spaceXs
                visible: root.showsOutsideListImage
                width: visible ? Math.max(appTheme.spaceXl * 7, outsideListCard.implicitWidth) : 0
                height: filmstripListView.height
                Accessible.role: Accessible.ListItem
                Accessible.name: root.openImageFileName
                Accessible.description: {
                    const description = qsTr("Current image, not in this list")
                    const flag = PhotoFlags.label(photoFlag)
                    return flag.length > 0 ? description + ", " + flag : description
                }

                property int photoFlag: -1
                property int pinnedElementId: 0
                property int pinnedImageId: 0
                property string thumbUrl: ""
                property bool thumbLoading: false
                property bool thumbMissingSource: false
                property string thumbErrorText: ""

                // Read just the displayed photo flag through its owner.
                function readPhotoFlag() {
                    photoFlag = pinnedImageId > 0 && appModules.images
                                ? appModules.images.photoFlagForImage(pinnedImageId)
                                                  : -1
                }

                Connections {
                    target: appModules.images || null
                    function onImageMarksFinished(result) {
                        if (result.markedElementIds
                                && result.markedElementIds.indexOf(outsideListSlot.pinnedElementId) >= 0)
                            outsideListSlot.readPhotoFlag()
                    }
                }

                // The slot holds its own thumbnail pin: no list row pins this image.
                function bindThumbnail() {
                    const outside = root.outsideListImage
                    const elementId = outside ? Number(outside.elementId) : 0
                    const imageId = outside ? Number(outside.imageId) : 0
                    if (elementId === pinnedElementId && imageId === pinnedImageId) {
                        return
                    }
                    releaseThumbnail()
                    if (elementId <= 0 || imageId <= 0 || !root.libraryModule) {
                        return
                    }
                    pinnedElementId = elementId
                    pinnedImageId = imageId
                    readPhotoFlag()
                    thumbLoading = true
                    root.libraryModule.SetThumbnailVisible(elementId, imageId, true,
                                                           root.filmstripThumbnailMaxEdge)
                }

                function releaseThumbnail() {
                    if (pinnedElementId > 0 && pinnedImageId > 0 && root.libraryModule) {
                        root.libraryModule.SetThumbnailVisible(pinnedElementId, pinnedImageId,
                                                               false,
                                                               root.filmstripThumbnailMaxEdge)
                    }
                    pinnedElementId = 0
                    pinnedImageId = 0
                    photoFlag = -1
                    thumbUrl = ""
                    thumbLoading = false
                    thumbMissingSource = false
                    thumbErrorText = ""
                }

                Component.onCompleted: bindThumbnail()
                Component.onDestruction: releaseThumbnail()

                Connections {
                    target: root
                    function onOutsideListImageChanged() { outsideListSlot.bindThumbnail() }
                }

                Connections {
                    target: root.libraryModule
                    ignoreUnknownSignals: true
                    function onThumbnailUpdated(updatedElementId, updatedUrl, loading,
                                                missingSource, errorText) {
                        if (outsideListSlot.pinnedElementId <= 0
                                || Number(updatedElementId) !== outsideListSlot.pinnedElementId) {
                            return
                        }
                        outsideListSlot.thumbUrl = updatedUrl || ""
                        outsideListSlot.thumbLoading = Boolean(loading)
                        outsideListSlot.thumbMissingSource = Boolean(missingSource)
                        outsideListSlot.thumbErrorText = errorText || ""
                    }
                }

                EditorFilmstripThumbnailCard {
                    id: outsideListCard
                    anchors.fill: parent
                    fileName: root.openImageFileName
                    photoFlag: outsideListSlot.photoFlag
                    imageIndex: 0
                    liveThumbUrl: outsideListSlot.thumbUrl
                    liveThumbLoading: outsideListSlot.thumbLoading
                    thumbnailProblemState: outsideListSlot.thumbUrl.length === 0
                                           && !outsideListSlot.thumbLoading
                                           && (outsideListSlot.thumbMissingSource
                                               || outsideListSlot.thumbErrorText.length > 0)
                    thumbnailProblemText: outsideListSlot.thumbErrorText
                    thumbnailMissingSource: outsideListSlot.thumbMissingSource
                    editing: true
                    saving: root.saving
                    renderBusy: root.renderBusy
                    thumbnailMaxEdge: root.filmstripThumbnailMaxEdge
                }

                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.RightButton
                    onClicked: function(mouse) {
                        const point = mapToItem(null, mouse.x, mouse.y)
                        root.contextMenuRequested({
                            elementId: outsideListSlot.pinnedElementId,
                            imageId: outsideListSlot.pinnedImageId,
                            fileName: root.openImageFileName
                        }, point.x, point.y)
                    }
                }
            }

            // Separates the slot of the open image from the list.
            Rectangle {
                id: outsideListDivider
                objectName: "editorFilmstripOutsideListDivider"
                visible: root.showsOutsideListImage
                anchors.left: outsideListSlot.right
                anchors.leftMargin: visible ? appTheme.spaceSm : 0
                anchors.verticalCenter: outsideListSlot.verticalCenter
                width: visible ? 1 : 0
                height: Math.max(1, outsideListSlot.height - appTheme.spaceLg * 2)
                color: appTheme.dividerColor
            }

            ListView {
                id: filmstripListView
                objectName: "editorFilmstripListView"
                anchors.left: root.showsOutsideListImage ? outsideListDivider.right : parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: appTheme.spaceSm
                anchors.rightMargin: appTheme.spaceSm
                anchors.topMargin: appTheme.spaceXs
                height: Math.max(1, root.expandedHeight - root.handleHeight
                                    - appTheme.spaceSm - appTheme.spaceXs)
                orientation: ListView.Horizontal
                model: root.thumbnailModel
                spacing: appTheme.spaceSm
                clip: true
                cacheBuffer: 0
                boundsBehavior: Flickable.StopAtBounds
                interactive: true
                focus: true
                activeFocusOnTab: true
                keyNavigationEnabled: false

                onContentXChanged: {
                    root.storeFilmstripScroll()
                    root.maybeLoadMoreThumbnails()
                }
                onContentWidthChanged: {
                    root.scheduleScrollRestore()
                    root.maybeLoadMoreThumbnails()
                }
                onWidthChanged: root.scheduleScrollRestore()
                onCountChanged: {
                    root.scheduleScrollRestore()
                    root.maybeLoadMoreThumbnails()
                }

                WheelHandler {
                    id: filmstripWheelHandler
                    target: null
                    onWheel: function(wheel) {
                        const delta = wheel.pixelDelta.x !== 0 ? wheel.pixelDelta.x
                                : (wheel.angleDelta.x !== 0 ? wheel.angleDelta.x
                                   : (wheel.pixelDelta.y !== 0
                                      ? wheel.pixelDelta.y : wheel.angleDelta.y))
                        const maxX = Math.max(0, filmstripListView.contentWidth
                                                 - filmstripListView.width)
                        filmstripListView.contentX = Math.max(
                            0, Math.min(maxX, filmstripListView.contentX - delta))
                        root.storeFilmstripScroll()
                        wheel.accepted = true
                    }
                }

                Keys.onPressed: function(event) {
                    const commandId = ShortcutRegistry.commandIdForKey(
                        "editor.filmstrip", event.key, event.modifiers)
                    if (commandId === "filmstrip.selectAll") {
                        root.selectAllImages()
                        event.accepted = true
                    } else if (commandId === "filmstrip.previousImage") {
                        root.activateAdjacentImage(-1)
                        event.accepted = true
                    } else if (commandId === "filmstrip.nextImage") {
                        root.activateAdjacentImage(1)
                        event.accepted = true
                    } else if ((event.key === Qt.Key_Left || event.key === Qt.Key_Right)
                               && event.modifiers !== Qt.NoModifier) {
                        // Shift/Ctrl arrows keep the pre-registry range move;
                        // only the unmodified keys are registered commands.
                        root.moveFocus(event.key === Qt.Key_Left ? -1 : 1, event.modifiers)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Home) {
                        root.handleIndexSelection(0, event.modifiers, false, true)
                        event.accepted = true
                    } else if (event.key === Qt.Key_End) {
                        root.handleIndexSelection(root.totalCount - 1, event.modifiers, false,
                                                  true)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                               || event.key === Qt.Key_Space) {
                        root.activateFocused()
                        event.accepted = true
                    }
                }

                Component.onCompleted: root.scheduleScrollRestore()

                delegate: Item {
                    id: thumbnailDelegate
                    objectName: "editorFilmstripTile"
                    required property int index
                    required property int elementId
                    required property int imageId
                    required property string fileName
                    required property int rating
                    required property int photoFlag
                    required property bool isEdited
                    required property var editedAt
                    required property string editVersionName
                    required property string thumbUrl
                    required property bool thumbLoading
                    required property bool thumbMissingSource
                    required property string thumbErrorText

                    property string liveThumbUrl: thumbUrl
                    property bool liveThumbLoading: thumbLoading
                    property bool liveThumbMissingSource: thumbMissingSource
                    property string liveThumbErrorText: thumbErrorText
                    property int pinnedElementId: 0
                    property int pinnedImageId: 0
                    property int pinnedMaxEdge: 0

                    readonly property bool isEditing: Number(elementId) === root.selectedElementId
                    readonly property bool isLibrarySelected: root.isImageSelected(elementId)
                    // The rating role updates with every dataChanged of the model.
                    readonly property int displayRating: Math.max(0, Math.min(5, Number(rating)))
                    readonly property bool hasFocusFrame: root.focusIndex === index
                                                               && filmstripListView.activeFocus
                    readonly property bool thumbnailReady: liveThumbUrl.length > 0
                    readonly property bool thumbnailProblemState: !thumbnailReady
                                                                    && !liveThumbLoading
                                                                    && (liveThumbMissingSource
                                                                        || liveThumbErrorText.length > 0)
                    readonly property string thumbnailProblemText: liveThumbErrorText

                    height: ListView.view ? ListView.view.height : 1
                    // The card fits a 3:2 photo slot to the height left above its
                    // one-line file name caption.
                    width: Math.max(appTheme.spaceXl * 7, thumbnailCard.implicitWidth)
                    Accessible.role: Accessible.ListItem
                    Accessible.name: fileName.length > 0 ? fileName
                                                         : qsTr("Image %1").arg(index + 1)
                    Accessible.description: {
                        const parts = [isEditing
                                       ? qsTr("Current image")
                                       : (isLibrarySelected ? qsTr("Selected image")
                                                            : qsTr("Open image")),
                                       displayRating > 0
                                       ? qsTr("%n star(s)", "", displayRating)
                                       : qsTr("Unrated")]
                        if (isEdited) {
                            parts.push(qsTr("Edited"))
                        }
                        if (photoFlag !== PhotoFlags.unflagged) {
                            parts.push(PhotoFlags.label(photoFlag))
                        }
                        return parts.join(", ")
                    }

                    function releasePinnedThumbnail() {
                        if (pinnedElementId !== 0 && pinnedImageId !== 0 && root.libraryModule) {
                            root.libraryModule.SetThumbnailVisible(pinnedElementId, pinnedImageId,
                                                                   false, pinnedMaxEdge)
                        }
                        pinnedElementId = 0
                        pinnedImageId = 0
                        pinnedMaxEdge = 0
                    }

                    function bindThumbnailLifetime() {
                        liveThumbUrl = thumbUrl
                        liveThumbLoading = thumbLoading
                        liveThumbMissingSource = thumbMissingSource
                        liveThumbErrorText = thumbErrorText
                        if (pinnedElementId === elementId && pinnedImageId === imageId
                                && pinnedMaxEdge === root.filmstripThumbnailMaxEdge) {
                            return
                        }
                        releasePinnedThumbnail()
                        pinnedElementId = Number(elementId)
                        pinnedImageId = Number(imageId)
                        pinnedMaxEdge = root.filmstripThumbnailMaxEdge
                        if (pinnedElementId !== 0 && pinnedImageId !== 0 && root.libraryModule) {
                            root.libraryModule.SetThumbnailVisible(pinnedElementId, pinnedImageId,
                                                                   true, pinnedMaxEdge)
                        }
                    }

                    function releaseThumbnailBinding() {
                        releasePinnedThumbnail()
                    }

                    onThumbUrlChanged: liveThumbUrl = thumbUrl
                    onThumbLoadingChanged: liveThumbLoading = thumbLoading
                    onThumbMissingSourceChanged: liveThumbMissingSource = thumbMissingSource
                    onThumbErrorTextChanged: liveThumbErrorText = thumbErrorText
                    Component.onCompleted: bindThumbnailLifetime()
                    onElementIdChanged: bindThumbnailLifetime()
                    onImageIdChanged: bindThumbnailLifetime()
                    Component.onDestruction: releaseThumbnailBinding()

                    EditorFilmstripThumbnailCard {
                        id: thumbnailCard
                        anchors.fill: parent
                        fileName: thumbnailDelegate.fileName
                        imageIndex: thumbnailDelegate.index
                        liveThumbUrl: thumbnailDelegate.liveThumbUrl
                        liveThumbLoading: thumbnailDelegate.liveThumbLoading
                        thumbnailReady: thumbnailDelegate.thumbnailReady
                        thumbnailProblemState: thumbnailDelegate.thumbnailProblemState
                        thumbnailProblemText: thumbnailDelegate.thumbnailProblemText
                        thumbnailMissingSource: thumbnailDelegate.liveThumbMissingSource
                        editing: thumbnailDelegate.isEditing
                        selected: thumbnailDelegate.isLibrarySelected
                        hovered: thumbnailMouse.containsMouse
                        hasFocusFrame: thumbnailDelegate.hasFocusFrame
                        saving: root.saving
                        renderBusy: root.renderBusy
                        displayRating: thumbnailDelegate.displayRating
                        photoFlag: thumbnailDelegate.photoFlag
                        edited: thumbnailDelegate.isEdited
                        editedAt: thumbnailDelegate.editedAt
                        editVersionName: thumbnailDelegate.editVersionName
                        thumbnailMaxEdge: root.filmstripThumbnailMaxEdge
                    }

                    MouseArea {
                        id: thumbnailMouse
                        anchors.fill: parent
                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: function(mouse) {
                            if (mouse.button === Qt.LeftButton) {
                                const hasSelectionModifier = (mouse.modifiers
                                                               & (Qt.ShiftModifier
                                                                  | Qt.ControlModifier)) !== 0
                                root.handleIndexSelection(thumbnailDelegate.index,
                                                          mouse.modifiers,
                                                          !hasSelectionModifier, false)
                            } else if (mouse.button === Qt.RightButton) {
                                const p = thumbnailMouse.mapToItem(null, mouse.x, mouse.y)
                                root.requestContextMenuForIndex(thumbnailDelegate.index, p.x, p.y)
                            }
                        }
                    }

                    Connections {
                        target: root.libraryModule
                        ignoreUnknownSignals: true
                        function onThumbnailUpdated(updatedElementId, updatedUrl, loading,
                                                    missingSource, errorText) {
                            if (Number(updatedElementId) === Number(thumbnailDelegate.elementId)) {
                                thumbnailDelegate.liveThumbUrl = updatedUrl || ""
                                thumbnailDelegate.liveThumbLoading = Boolean(loading)
                                thumbnailDelegate.liveThumbMissingSource = Boolean(missingSource)
                                thumbnailDelegate.liveThumbErrorText = errorText || ""
                            }
                        }
                    }
                }
            }
        }

    }
}
