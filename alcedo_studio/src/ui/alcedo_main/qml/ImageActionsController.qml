import QtQuick
import QtQml

// Album/image interaction logic extracted from Main.qml: focused-image
// inspection, delete/rating workflows, adjustment copy/paste, and the
// context-menu assembly. Stateless — all mutable state stays on the host
// (Main) and is reached via `host.*`; the selection/export state objects and
// the dialogs are passed in as properties so bare references resolve locally.
// appModules and languageManager are global context properties.
Item {
    id: root

    property var host: null
    property var selectionState: null
    property var imageContextMenu: null
    property var adjustmentTransferDialog: null
    property var applyPresetDialog: null
    property var deleteConfirmDialog: null

    // The targets of Delete, set when Delete is picked in the image menu (resolveMenuTargets).
    property var pendingDeleteTargets: []
    property var pendingRatingTarget: ({})
    property var pendingAdjustmentSource: ({})
    // The targets of Paste Adjustments, set when Paste is picked in the image menu.
    property var pendingAdjustmentPasteTargets: []
    // The photo that the image menu was opened on. The menu reads the state of this photo only;
    // a command resolves its targets when it runs (#1135).
    property var menuClickedItem: ({})
    property var focusedImageTarget: ({})
    property var focusedImageInspection: ({ success: false, tiles: [] })
    // Where the shared image menu was last opened from ("library" |
    // "editor-filmstrip"). Both resolve their targets with the same rule
    // (LibraryMutationOperations::ResolveTargets): the whole selection when it
    // holds the clicked image, otherwise the clicked image alone. Only Discard
    // depends on the origin.
    property string menuOrigin: "library"
    property bool _pendingEditorLibraryListSync: false
    property bool _pendingEditorLibraryListReveal: false
    // The position read of the list check that runs on the query worker (0: none).
    property real _editorListRequestId: 0
    property int _editorListRequestElementId: 0
    // Its answer, { elementId, row }, kept until the check applies it.
    property var _editorListAnswer: null
    // The last photo that a return to the editor opens when the list holds it,
    // { elementId, imageId } (see openLastEditorImage).
    property var _pendingEditorReentry: null
    // The open editor image when the current Library list does not hold it,
    // { elementId, imageId }, or null. The editor keeps the image open, and the filmstrip
    // shows it in its own slot before the list (EditorFilmstrip). The slot ends when the
    // editor opens another image or closes, or when a later list check finds the image in
    // the list.
    property var editorOutsideListImage: null
    // One Shift marking action awaits the existing mark task's completion.
    property var pendingFlagAdvance: null
    // The next photo may be in a page that has not loaded. Read its identity before marking.
    property var pendingFlagPhotoRead: null
    // The workspace of the previous route, to detect a return to the editor.
    property string _lastWorkspace: appModules.workspaceRouter
                                    ? String(appModules.workspaceRouter.workspace || "library")
                                    : "library"

    // Push the focused image element id into the interaction-policy controller so its cached
    // Q_PROPERTYs (which the inspector edit checks and the Delete action of the image menu bind
    // to) re-evaluate on PolicyChanged. The image menu focuses the clicked image.
    // focusedImageTarget is the reliable elementId source (focusedImageInspection
    // may omit it on the success branch).
    Binding {
        target: appModules.interactionPolicy
        property: "focusedElementId"
        value: root.focusedImageTarget ? Number(root.focusedImageTarget.elementId || 0) : 0
    }

    function selectionItemFromThumbnailRow(row) {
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
            imageId: Number(row.imageId),
            folderId: Number(row.folderId || appModules.folders.currentFolderId),
            scopeType: row.scopeType ? String(row.scopeType) : "",
            fileName: row.fileName ? row.fileName : qsTr("(unnamed)"),
            rating: Number(row.rating),
            isHdr: row.isHdr === true
        }
    }

    function setFocusedImage(item) {
        if (!item || Number(item.imageId) <= 0) {
            root.focusedImageTarget = ({})
            root.focusedImageInspection = ({ success: false, tiles: [] })
            return
        }
        // The same photo again, for example the second click of a double-click that opens the
        // editor: its inspection is already read, so no database read runs again. A change of
        // the photo's data refreshes the inspection with refreshFocusedImageInspection.
        const current = root.focusedImageTarget
        if (root.focusedImageInspection && root.focusedImageInspection.success === true
                && Number(current.elementId || 0) === Number(item.elementId || item.fileId)
                && Number(current.imageId || 0) === Number(item.imageId)
                && Number(current.folderId || 0)
                   === Number(item.folderId || appModules.folders.currentFolderId)
                && String(current.scopeType || "") === (item.scopeType ? String(item.scopeType) : "")) {
            return
        }
        root.focusedImageTarget = {
            elementId: Number(item.elementId || item.fileId),
            fileId: Number(item.fileId || item.elementId),
            imageId: Number(item.imageId),
            folderId: Number(item.folderId || appModules.folders.currentFolderId),
            scopeType: item.scopeType ? String(item.scopeType) : "",
            fileName: item.fileName ? item.fileName : qsTr("(unnamed)"),
            rating: Number(item.rating || 0),
            isHdr: item.isHdr === true
        }
        root.refreshFocusedImageInspection()
    }

    function refreshFocusedImageInspection() {
        if (!root.focusedImageTarget || Number(root.focusedImageTarget.imageId) <= 0) {
            root.focusedImageInspection = ({ success: false, tiles: [] })
            return
        }
        const result = appModules.images.GetFocusedImageInspection(
            Number(root.focusedImageTarget.elementId || root.focusedImageTarget.fileId),
            Number(root.focusedImageTarget.imageId))
        if (!result || result.success !== true) {
            root.focusedImageInspection = Object.assign({}, root.focusedImageTarget, {
                success: false,
                tiles: []
            })
            if (result && result.message) {
                host.showSnackbar(result.message)
            }
            return
        }
        root.focusedImageInspection = result
        root.focusedImageTarget = Object.assign({}, root.focusedImageTarget, {
            fileId: Number(result.fileId || result.elementId || root.focusedImageTarget.fileId),
            imageId: Number(result.imageId || root.focusedImageTarget.imageId),
            fileName: result.title ? String(result.title) : root.focusedImageTarget.fileName,
            rating: Number(result.rating || 0)
        })
    }

    function selectAllCurrentAlbum() {
        if (!host.backendInteractive) {
            return
        }
        // The backend reads every photo of the query; a page that still loads does not matter.
        appModules.library.SelectAllInCurrentView()
    }

    function openImageContextMenu(clickedItem, sceneX, sceneY, origin) {
        if (!host.backendInteractive) {
            return
        }
        if (!clickedItem) {
            return
        }
        const elementId = Number(clickedItem.elementId || 0)
        if (elementId <= 0) {
            return
        }
        root.menuOrigin = origin === "editor-filmstrip" ? "editor-filmstrip" : "library"
        // The menu reads the clicked photo only, so it opens in the same time for any
        // selection size. A command resolves its targets when it runs (#1135).
        root.menuClickedItem = {
            elementId: elementId,
            fileId: Number(clickedItem.fileId || elementId),
            imageId: Number(clickedItem.imageId || 0),
            folderId: Number(clickedItem.folderId || 0),
            scopeType: clickedItem.scopeType ? String(clickedItem.scopeType) : "",
            fileName: clickedItem.fileName ? String(clickedItem.fileName) : "",
            isHdr: clickedItem.isHdr === true
        }
        root.pendingDeleteTargets = []
        root.pendingAdjustmentPasteTargets = []
        root.setFocusedImage(clickedItem)
        const ratingResult = appModules.images.GetImageRating(
            Number(clickedItem.elementId),
            Number(clickedItem.imageId))
        root.pendingRatingTarget = {
            elementId: Number(clickedItem.elementId),
            fileId: Number(clickedItem.fileId || clickedItem.elementId),
            imageId: Number(clickedItem.imageId),
            fileName: clickedItem.fileName ? clickedItem.fileName : qsTr("(unnamed)"),
            rating: ratingResult && ratingResult.success === true
                    ? Number(ratingResult.rating)
                    : Number(clickedItem.rating || 0)
        }
        root.pendingAdjustmentSource = {
            elementId: Number(clickedItem.elementId),
            fileId: Number(clickedItem.fileId || clickedItem.elementId),
            imageId: Number(clickedItem.imageId),
            fileName: clickedItem.fileName ? clickedItem.fileName : qsTr("(unnamed)")
        }
        imageContextMenu.openAt(sceneX, sceneY)
    }

    // The images a command of the image menu acts on (LibraryMutationOperations::ResolveTargets):
    // the whole selection when it holds the clicked image, otherwise the clicked image alone.
    // Each command calls it once when it runs; an image that the command cannot change is
    // skipped by the command itself.
    function resolveMenuTargets() {
        if (Number(root.menuClickedItem.elementId || 0) <= 0) {
            return []
        }
        const targets = appModules.libraryMutations.ResolveTargets(root.menuClickedItem)
        return targets ? targets : []
    }

    function requestMenuPhotoFlag(flag) {
        const targets = menuOrigin === "editor-filmstrip" ? [menuClickedItem] : resolveMenuTargets()
        startPhotoFlag(targets, flag)
    }

    function startPhotoFlag(targets, flag) {
        const result = appModules.libraryMutations.SetPhotoFlagOfTargetsAsUser(targets, flag)
        if (result.started !== true && result.message)
            host.showSnackbar(result.message)
        return result
    }

    function flagShortcutTargets(workspace) {
        if (workspace === "editor") {
            const editor = appModules.editorSession
            return editor && editor.hasImage
                    ? [{ elementId: editor.elementId, imageId: editor.imageId }] : []
        }
        const selected = selectionState.currentSelectedItems()
        if (selected.length > 0)
            return selected
        const focused = Number(focusedImageTarget.elementId)
        return focused > 0 && appModules.library.thumbnailModel.rowByElementId(focused) >= 0
                ? [focusedImageTarget] : []
    }

    // Compare committed browsing inputs and the active photo when the worker finishes.
    function flagNavigationContext() {
        const library = appModules.library
        const stats = appModules.stats
        return JSON.stringify([host.activeWorkspace, appModules.folders.currentFolderId,
                               library.sortField, library.sortDescending, library.groupField,
                               appModules.search.activeSearchQuery,
                               stats.statsFilterDate, stats.statsFilterImportDate,
                               stats.statsFilterCamera, stats.statsFilterLens, stats.statsFilterLabel,
                               stats.statsFilterColorLabel, stats.statsFilterRating,
                               stats.statsFilterPhotoFlag])
    }

    function flagView(workspace) {
        return workspace === "editor" ? host.workspaceLayer.editorItem
                                      : host.workspaceLayer.libraryItem
    }

    function requestPhotoFlagShortcut(flag, advance) {
        const workspace = host.activeWorkspace
        const targets = flagShortcutTargets(workspace)
        if (targets.length === 0 || (advance && targets.length !== 1))
            return

        const elementId = Number(targets[0].elementId)
        const view = advance ? flagView(workspace) : null
        const next = view ? view.nextPhotoForFlag(elementId) : 0
        const position = view && view.nextPhotoFlagPosition
                         ? view.nextPhotoFlagPosition(elementId) : -1
        const navigation = { workspace: workspace, elementId: elementId, next: next,
                             position: position, context: flagNavigationContext() }
        pendingFlagPhotoRead = null
        if (view && next <= 0 && position >= 0) {
            if (appModules.library.queryUpdating) {
                host.showSnackbar(qsTr("Wait for the photo list, then try again."))
                return
            }
            const request = appModules.library.RequestOrderedFileIds([{begin: position,
                                                                       end: position + 1}])
            if (request > 0)
                pendingFlagPhotoRead = { request: request, flag: flag, navigation: navigation }
            else
                host.showSnackbar(qsTr("Could not read the next photo."))
            return
        }
        startFlagShortcutWrite(targets, flag, navigation)
    }

    function startFlagShortcutWrite(targets, flag, navigation) {
        const result = startPhotoFlag(targets, flag)
        if (result.started === true && navigation.next > 0) {
            navigation.taskId = result.taskId
            pendingFlagAdvance = navigation
        }
    }

    function flagNavigationStillApplies(navigation, targets) {
        return navigation.context === flagNavigationContext() && targets.length === 1
               && Number(targets[0].elementId) === navigation.elementId
    }

    function completeFlagAdvance(result) {
        const advance = pendingFlagAdvance
        if (!advance || advance.taskId !== result.taskId)
            return
        pendingFlagAdvance = null
        if (!result.saved || result.failedCount > 0 || result.queryWasReplacing === true)
            return
        const targets = flagShortcutTargets(advance.workspace)
        if (!flagNavigationStillApplies(advance, targets))
            return
        const view = flagView(advance.workspace)
        if (view)
            view.advanceAfterFlag(advance.next, advance.locatedPhoto, advance.position)
    }

    // Paste Adjustments of the image menu: EditorAdjustmentTransferActions reads these targets.
    function preparePasteTargets() {
        root.pendingAdjustmentPasteTargets = root.resolveMenuTargets()
    }

    function requestDeleteConfirmation() {
        root.pendingDeleteTargets = root.resolveMenuTargets()
        const count = root.pendingDeleteTargets.length
        if (count <= 0) {
            return
        }
        const fromProject = appModules.libraryMutations.DeleteScope() === "project"
        let text = ""
        if (count === 1) {
            text = fromProject
                    ? qsTr("Delete this image from project?")
                    : qsTr("Remove this image from this album?")
        } else {
            text = fromProject
                    ? qsTr("Delete %1 images from project?").arg(count)
                    : qsTr("Remove %1 images from this album?").arg(count)
        }
        deleteConfirmDialog.openWith(text)
    }

    // "Add to" > "Export Queue" in the image menu.
    function addTargetsToExportQueue() {
        const targets = root.resolveMenuTargets()
        if (targets.length === 0) {
            return
        }
        appModules.exportQueue.AddTargets(targets)
    }

    function runAddTargetsToAlbum(targetFolderId) {
        const targets = root.resolveMenuTargets()
        if (targets.length === 0) {
            return
        }
        const result = appModules.images.AddImagesToFolder(targets, Number(targetFolderId))
        if (result && result.message) {
            host.showSnackbar(result.message)
        }
    }

    // Row of the photo among the loaded rows of the current Library list, or -1. A photo
    // outside the loaded pages needs the position read (RequestEditorListPosition).
    function loadedLibraryRow(elementId) {
        const target = Number(elementId || 0)
        if (target <= 0 || !appModules || !appModules.library
                || !appModules.library.thumbnailModel) {
            return -1
        }
        const model = appModules.library.thumbnailModel
        return model.rowByElementId ? Number(model.rowByElementId(target)) : -1
    }

    // Return to the editor from the toolbar with the last edited photo. The editor list check
    // decides on the query worker whether the photo is in the current Library list: no
    // database read runs on the GUI thread here.
    // - The session still has the photo open, or its row is loaded: the editor shows it. When
    //   the list does not hold it, the list check gives it the filmstrip slot of an image
    //   outside the list (editorOutsideListImage).
    // - Otherwise the editor opens with no image, and the photo opens when the list check
    //   finds it in the list. A photo that the list does not hold is never loaded.
    function openLastEditorImage(elementId, imageId) {
        const router = appModules ? appModules.workspaceRouter : null
        const lastElementId = Number(elementId || 0)
        const lastImageId = Number(imageId || 0)
        if (!router || lastElementId <= 0 || lastImageId <= 0) {
            return
        }
        const session = appModules.editorSession
        const sessionHoldsImage = session && Boolean(session.hasImage)
                && Number(session.elementId || 0) === lastElementId
                && Number(session.imageId || 0) === lastImageId
        root._pendingEditorReentry = null
        if (sessionHoldsImage || root.loadedLibraryRow(lastElementId) >= 0) {
            router.openEditor(lastElementId, lastImageId)
            return
        }
        if (!router.openEditor(0, 0)) {
            return
        }
        root._pendingEditorReentry = { elementId: lastElementId, imageId: lastImageId }
        root.requestEditorLibraryListSync(false)
    }

    function firstLibraryImage() {
        if (!appModules || !appModules.library || !appModules.library.thumbnailModel) {
            return null
        }
        const model = appModules.library.thumbnailModel
        if (Number(model.count) <= 0) {
            return null
        }
        return root.selectionItemFromThumbnailRow(model.getItemAt(0))
    }

    function revealLibraryListImage(elementId, index) {
        if (!host || Number(elementId || 0) <= 0) {
            return
        }
        if (host.requestFilmstripScrollToElement) {
            host.requestFilmstripScrollToElement(elementId, index)
        }
        if (host.requestLibraryScrollToElement) {
            host.requestLibraryScrollToElement(elementId, index)
        }
    }

    // revealOpenImage: scroll the Library grid and the filmstrip to the open
    // image when it stays. A return from the Library passes false; the strip
    // keeps its own scroll position then.
    function requestEditorLibraryListSync(revealOpenImage) {
        if (!appModules || !appModules.workspaceRouter
                || String(appModules.workspaceRouter.workspace || "") !== "editor") {
            return
        }
        root._pendingEditorLibraryListSync = true
        if (revealOpenImage !== false) {
            root._pendingEditorLibraryListReveal = true
        }
        // A new check: a position read or answer of an earlier check is not used.
        root._editorListRequestId = 0
        root._editorListAnswer = null
        Qt.callLater(root.flushEditorLibraryListSync)
    }

    function finishEditorLibraryListSync() {
        root._pendingEditorLibraryListSync = false
        root._pendingEditorLibraryListReveal = false
        root._editorListRequestId = 0
        root._editorListAnswer = null
    }

    // The editor list check. It runs no database read on the GUI thread: a photo outside the
    // loaded rows is found with a position read on the query worker
    // (LibraryModule::RequestEditorListPosition), and the check continues when the answer
    // arrives (onEditorListPositionReady).
    function flushEditorLibraryListSync() {
        if (!root._pendingEditorLibraryListSync) {
            return
        }
        const router = appModules ? appModules.workspaceRouter : null
        if (!router || String(router.workspace || "") !== "editor") {
            root.finishEditorLibraryListSync()
            root._pendingEditorReentry = null
            return
        }
        // Compare against the accepted result only: wait while a library query
        // or a page read runs.
        const library = appModules.library
        const model = library ? library.thumbnailModel : null
        if ((library && library.queryUpdating) || (model && model.loading)) {
            return
        }
        const session = appModules.editorSession
        const state = session ? String(session.sessionState || "") : ""
        if (state === "Saving" || state === "Switching") {
            return
        }
        // The check is about the route target, the photo that the user opened. The router
        // publishes the route before the session runs the queued Open or Switch, so the
        // session can still show the previous photo: wait until it has the route target.
        const targetElementId = Number(router.elementId || 0)
        const targetImageId = Number(router.imageId || 0)
        if (targetElementId > 0) {
            root._pendingEditorReentry = null
            if (session && (Number(session.elementId || 0) !== targetElementId
                            || Number(session.imageId || 0) !== targetImageId)) {
                return
            }
        }
        const reentry = root._pendingEditorReentry
        const checkElementId = targetElementId > 0
                ? targetElementId
                : (reentry ? Number(reentry.elementId) : 0)
        if (checkElementId <= 0) {
            root.finishEditorLibraryListSync()
            return
        }

        let row = root.loadedLibraryRow(checkElementId)
        if (row < 0) {
            const answer = root._editorListAnswer
            if (!answer || Number(answer.elementId) !== checkElementId) {
                if (root._editorListRequestId > 0
                        && root._editorListRequestElementId === checkElementId) {
                    return
                }
                const requestId = library && library.RequestEditorListPosition
                        ? Number(library.RequestEditorListPosition(
                                     checkElementId, root._pendingEditorLibraryListReveal))
                        : 0
                if (requestId <= 0) {
                    root.finishEditorLibraryListSync()
                    return
                }
                root._editorListRequestId = requestId
                root._editorListRequestElementId = checkElementId
                return
            }
            row = Number(answer.row)
        }
        if (targetElementId > 0) {
            root.applyEditorLibraryListSync(targetElementId, targetImageId, row,
                                            root._pendingEditorLibraryListReveal)
        } else {
            root.applyEditorReentry(row)
        }
        root.finishEditorLibraryListSync()
    }

    // After a collection, filter, search, or sort change, the filmstrip follows the
    // same list as the Library grid. The open image always stays open:
    // - The list holds it: its tile in the list is the editing tile.
    // - The list does not hold it: the filmstrip shows it in its own slot before the
    //   list (editorOutsideListImage), so the open image always has one defined
    //   filmstrip position. The slot ends when the editor opens another image.
    // row: the row of the route target in the list, -1 when the list does not hold it, or -2
    // when the position read failed (nothing changes).
    function applyEditorLibraryListSync(elementId, imageId, row, revealOpenImage) {
        if (row >= 0) {
            root.editorOutsideListImage = null
            if (revealOpenImage) {
                const model = appModules.library ? appModules.library.thumbnailModel : null
                const item = model && model.getItemAt ? model.getItemAt(row) : null
                root.revealLibraryListImage(elementId, row)
                if (item && Number(item.elementId || 0) === elementId) {
                    root.setFocusedImage(root.selectionItemFromThumbnailRow(item))
                }
            }
            return
        }
        if (row === -1) {
            root.editorOutsideListImage = { elementId: Number(elementId), imageId: Number(imageId) }
        }
    }

    // The slot of an image outside the list belongs to that open image only.
    function releaseOutsideListImageIfReplaced() {
        const outside = root.editorOutsideListImage
        if (!outside) {
            return
        }
        const session = appModules.editorSession
        if (!session || !Boolean(session.hasImage)
                || Number(session.elementId || 0) !== Number(outside.elementId)
                || Number(session.imageId || 0) !== Number(outside.imageId)) {
            root.editorOutsideListImage = null
        }
    }

    // The return to the editor whose last photo was not open (openLastEditorImage): open it
    // when the list holds it; otherwise the editor stays empty. A photo that is not open is
    // never loaded for the slot of an image outside the list.
    function applyEditorReentry(row) {
        const reentry = root._pendingEditorReentry
        root._pendingEditorReentry = null
        if (reentry && row >= 0) {
            appModules.workspaceRouter.openEditor(Number(reentry.elementId),
                                                  Number(reentry.imageId))
        }
    }

    // QML handlers run only for signals whose names start with a lower-case
    // letter. The backend signals here (StateChanged, QueryStateChanged,
    // RouteChanged) start with an upper-case letter, so these
    // Connections use the change handlers of the properties that they notify.
    Connections {
        target: appModules.editorSession
        ignoreUnknownSignals: true
        function onSessionStateChanged() { root.flushEditorLibraryListSync() }
        function onElementIdChanged() { root.releaseOutsideListImageIfReplaced() }
    }

    // Every accepted library result (filter, search, collection, or sort
    // change) checks the open image against the new list. The editor keeps
    // its filmstrip scroll position: no reveal.
    Connections {
        target: appModules.library
        ignoreUnknownSignals: true
        function onQueryUpdatingChanged() {
            if (appModules.library && !appModules.library.queryUpdating) {
                root.requestEditorLibraryListSync(false)
            }
            root.flushEditorLibraryListSync()
        }
        function onOrderedFileIdsReady(requestId, photos) {
            const pending = root.pendingFlagPhotoRead
            if (!pending || Number(requestId) !== Number(pending.request))
                return
            root.pendingFlagPhotoRead = null
            const advance = pending.navigation
            const targets = root.flagShortcutTargets(advance.workspace)
            if (!root.flagNavigationStillApplies(advance, targets))
                return
            if (photos && photos.length > 0) {
                advance.locatedPhoto = photos[0]
                advance.next = Number(photos[0].elementId)
            }
            root.startFlagShortcutWrite(targets, pending.flag, advance)
        }
        function onEditorListPositionReady(requestId, fileId, occurrence) {
            if (root._editorListRequestId <= 0 || Number(requestId) !== root._editorListRequestId) {
                return
            }
            root._editorListRequestId = 0
            root._editorListAnswer = { elementId: Number(fileId), row: Number(occurrence) }
            root.flushEditorLibraryListSync()
        }
    }

    Connections {
        target: appModules.library.thumbnailModel
        ignoreUnknownSignals: true
        function onLoadingChanged() { root.flushEditorLibraryListSync() }
    }

    // A filter change in the Library does not sync the editor (it is hidden).
    // When the user returns to the editor, check the open image against the
    // filtered list.
    Connections {
        target: appModules.workspaceRouter
        ignoreUnknownSignals: true
        function onWorkspaceChanged() {
            const workspace = String(appModules.workspaceRouter.workspace || "library")
            const entered = workspace === "editor" && root._lastWorkspace !== "editor"
            root._lastWorkspace = workspace
            if (workspace !== "editor") {
                root._pendingEditorReentry = null
                root.finishEditorLibraryListSync()
            } else if (entered) {
                root.requestEditorLibraryListSync(false)
            }
        }
    }

    function runDeleteTargets() {
        if (!root.pendingDeleteTargets || root.pendingDeleteTargets.length === 0) {
            return
        }
        // The delete runs on a worker as a background task. When it starts, a deleted editor
        // image closes; when it is complete, the backend prunes the selection and the export
        // queue, and onDeleteTargetsFinished below clears a deleted focused image.
        const result = appModules.libraryMutations.StartDeleteTargetsAsUser(
            root.pendingDeleteTargets)
        if (result && result.started !== true && result.message) {
            host.showSnackbar(result.message)
        }
        root.pendingDeleteTargets = []
    }

    Connections {
        target: appModules.libraryMutations
        function onDeleteTargetsFinished(result) { root.handleDeleteFinished(result) }
    }

    function handleDeleteFinished(result) {
        if (result && result.success === false && result.message) {
            host.showSnackbar(result.message)
        }
        const deletedIds = (result && result.deletedElementIds) ? result.deletedElementIds : []
        if (deletedIds.length > 0) {
            const focusedElementId = Number(root.focusedImageTarget.elementId || 0)
            const focusedFileId = Number(root.focusedImageTarget.fileId || 0)
            for (let i = 0; i < deletedIds.length; ++i) {
                const deletedId = Number(deletedIds[i])
                if (deletedId === focusedElementId || deletedId === focusedFileId) {
                    root.setFocusedImage(null)
                    break
                }
            }
        }
    }

    function requestSetImageRating(rating) {
        if (!root.pendingRatingTarget || Number(root.pendingRatingTarget.imageId) <= 0) {
            return
        }
        // A slider produces only valid values; the clamp keeps the old QML behavior.
        const normalizedRating = Math.max(0, Math.min(5, Number(rating)))
        // A rating picked from the menu goes to every target when several are selected.
        const menuTargets = root.resolveMenuTargets()
        const targets = menuTargets.length > 1 ? menuTargets : [root.pendingRatingTarget]
        const result = appModules.libraryMutations.RateTargetsAsUser(targets, normalizedRating)
        if (result && result.batch === true) {
            // Batch path: the library shows the new stars at once; the save runs as a
            // background task and onImageRatingsFinished reports the result.
            if (result.started === true) {
                root.pendingRatingTarget = Object.assign({}, root.pendingRatingTarget, {
                    rating: normalizedRating
                })
                return
            }
            if (result.message) {
                host.showSnackbar(result.message)
            }
            return
        }
        if (result && result.success === true) {
            root.pendingRatingTarget = Object.assign({}, root.pendingRatingTarget, {
                rating: Number(result.rating)
            })
            if (Number(root.focusedImageTarget.imageId || 0)
                    === Number(root.pendingRatingTarget.imageId || 0)) {
                root.refreshFocusedImageInspection()
            }
        }
        if (result && result.message) {
            host.showSnackbar(result.message)
        }
    }

    Connections {
        target: appModules.images
        ignoreUnknownSignals: true
        function onImageMarksFinished(result) {
            if (!result)
                return
            root.completeFlagAdvance(result)
            if ((result.success !== true || result.saved !== true || result.failedCount > 0)
                    && result.message)
                host.showSnackbar(result.message)
        }
        function onImageRatingsFinished(result) {
            const focusedElementId = Number(root.focusedImageTarget.elementId || 0)
            const ratedIds = result && result.ratedElementIds ? result.ratedElementIds : []
            const failedIds = result && result.failedElementIds ? result.failedElementIds : []
            const touched = ratedIds.concat(failedIds)
            for (let i = 0; i < touched.length; ++i) {
                if (focusedElementId > 0 && Number(touched[i]) === focusedElementId) {
                    root.refreshFocusedImageInspection()
                    break
                }
            }
            if (result && result.message) {
                host.showSnackbar(result.message)
            }
        }
    }

    // A star click on a Library card rates that one photo, not the selection, after the
    // interaction policy check (an AI scoring run or a rating batch can hold the rating).
    function requestSetCardImageRating(item, rating) {
        const elementId = Number(item ? (item.elementId || item.fileId || 0) : 0)
        const imageId = Number(item ? (item.imageId || 0) : 0)
        if (elementId <= 0 || imageId <= 0) {
            return
        }
        const policy = appModules.interactionPolicy.EvaluateEditImageRating(elementId)
        if (policy && policy.allowed === false) {
            if (policy.reason) {
                host.showSnackbar(policy.reason)
            }
            return
        }
        const normalizedRating = Math.max(0, Math.min(5, Number(rating)))
        const result = appModules.libraryMutations.RateTargetsAsUser([{
            elementId: elementId,
            imageId: imageId
        }], normalizedRating)
        if (result && result.success === true
                && Number(root.focusedImageTarget.imageId || 0) === imageId) {
            root.focusedImageTarget = Object.assign({}, root.focusedImageTarget, {
                rating: Number(result.rating)
            })
            root.refreshFocusedImageInspection()
        }
        if (result && result.message) {
            host.showSnackbar(result.message)
        }
    }

    // Rates the photo open in the editor (#1321): the stars of the filmstrip header and the editor
    // rating shortcuts. The checks and the write are those of a star click on a Library card. The
    // revision tells the filmstrip to read the stored rating again: a photo outside the Library
    // list has no list row whose change would show the new rating.
    property int editorImageRatingRevision: 0
    function requestSetOpenEditorImageRating(rating) {
        const session = appModules.editorSession
        if (!session || session.hasImage !== true) {
            return
        }
        root.requestSetCardImageRating({
            elementId: Number(session.elementId || 0),
            imageId: Number(session.imageId || 0)
        }, rating)
        root.editorImageRatingRevision += 1
    }

    function requestSetFocusedImageRating(rating) {
        if (!root.focusedImageTarget || Number(root.focusedImageTarget.imageId) <= 0) {
            return
        }
        const normalizedRating = Math.max(0, Math.min(5, Number(rating)))
        const result = appModules.libraryMutations.RateTargetsAsUser([{
            elementId: Number(root.focusedImageTarget.elementId || root.focusedImageTarget.fileId),
            imageId: Number(root.focusedImageTarget.imageId)
        }], normalizedRating)
        if (result && result.success === true) {
            root.focusedImageTarget = Object.assign({}, root.focusedImageTarget, {
                rating: Number(result.rating)
            })
            root.refreshFocusedImageInspection()
        }
        if (result && result.message) {
            host.showSnackbar(result.message)
        }
    }

    function requestSaveFocusedDescription(caption) {
        if (!root.focusedImageTarget || Number(root.focusedImageTarget.fileId
                || root.focusedImageTarget.elementId) <= 0) {
            return
        }
        const result = appModules.images.SetImageDescription(
            Number(root.focusedImageTarget.fileId || root.focusedImageTarget.elementId),
            String(caption || ""))
        if (result && result.success === true) {
            root.refreshFocusedImageInspection()
        }
        if (result && result.message) {
            host.showSnackbar(result.message)
        }
    }

    function requestSaveFocusedRatingReason(reasons) {
        if (!root.focusedImageTarget || Number(root.focusedImageTarget.fileId
                || root.focusedImageTarget.elementId) <= 0) {
            return
        }
        const result = appModules.images.SetImageRatingReasons(
            Number(root.focusedImageTarget.fileId || root.focusedImageTarget.elementId),
            String(reasons || ""))
        if (result && result.success === true) {
            root.refreshFocusedImageInspection()
        }
        if (result && result.message) {
            host.showSnackbar(result.message)
        }
    }

    function requestCopyAdjustments() {
        if (!root.pendingAdjustmentSource || Number(root.pendingAdjustmentSource.elementId) <= 0) {
            return
        }
        const result = appModules.adjustmentTransfer.PrepareCopy(
            Number(root.pendingAdjustmentSource.elementId))
        if (!result || result.success !== true) {
            if (result && result.message) {
                host.showSnackbar(result.message)
            }
            return
        }
        adjustmentTransferDialog.mode = "copy"
        adjustmentTransferDialog.sourceTitle = result.sourceTitle ? String(result.sourceTitle) : ""
        adjustmentTransferDialog.open()
    }

    // Apply Preset... of the image menu (edit presets plan 2.3): the targets of Paste
    // Adjustments. A Paste that the policy blocks leaves the dialog closed and shows the reason.
    function requestApplyPreset() {
        const targets = root.resolveMenuTargets()
        if (!applyPresetDialog || targets.length === 0) {
            return
        }
        const policy = appModules.interactionPolicy
        if (policy && policy.canPasteAdjustments !== true) {
            const reason = String(policy.pasteAdjustmentsReason || "")
            if (reason.length > 0) {
                host.showSnackbar(reason)
            }
            return
        }
        applyPresetDialog.targets = targets
        applyPresetDialog.open()
    }
}