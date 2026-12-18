import QtQuick
import QtTest

// Frame times of the Library on the production window (#1545). The C++ side
// (library_frame_time_quicktest.cpp, `frameRecorder`) opens a copy of a real project and creates
// Main of the compiled Alcedo.Main module; these functions drive that window only through the
// TestCase input functions and read the shown state of the Library.
//
// Each function is one run of scripts/library_frame_time.py, which selects it on the command
// line (LibraryFrameTime::test_scroll) and gives its conditions in ALCEDO_FRAME_TIME_* variables
// (frameRecorder.config, keys in lower case without the prefix). Each measured operation is one
// row of frameRecorder.endOperation.
//
// The functions wait with frameRecorder.waitMs (an event loop), never with TestCase.wait, which
// sleeps the GUI thread between its event passes. A check of the shown thumbnails runs every
// 50 ms; each row gives the time of its checks (checkMs), which the frames of the row include.
TestCase {
    id: testCase
    name: "LibraryFrameTime"
    when: windowShown

    readonly property var config: frameRecorder.config
    readonly property var zoomColumns: [2, 3, 4, 5, 6, 8, 11, 14]
    readonly property var zoomEdges: [2048, 1024, 1024, 512, 512, 256, 256, 256]
    // Wheel scroll: one notch (120) moves the grid 120 px. A notch every 33 ms is a fast turn of
    // a wheel.
    readonly property int notchIntervalMs: 33
    readonly property int switchRepeats: 5
    // Interval of the checks of the shown thumbnails, and the frames recorded after the state
    // that ends an operation.
    readonly property int thumbnailCheckMs: 50
    readonly property int tailMs: 300
    property var mainWindow: null
    property var pacing: null
    // The check time of the running operation.
    property real checkMs: 0

    // Animates on every frame while it exists, so the render loop prepares a frame for every
    // animation tick: a longer frame interval is time that the operation used.
    Component {
        id: pacingComponent
        Rectangle {
            width: 1
            height: 1
            z: 1000000
            color: "black"
            NumberAnimation on opacity {
                from: 0.02
                to: 0.03
                duration: 1000
                loops: Animation.Infinite
            }
        }
    }

    function configText(key, fallback) {
        const value = config[key]
        return value === undefined || String(value).length === 0 ? fallback : String(value)
    }

    function configInt(key, fallback) {
        return parseInt(configText(key, String(fallback)), 10)
    }

    function now() {
        return frameRecorder.nowMs()
    }

    function pause(ms) {
        frameRecorder.waitMs(ms)
    }

    // Run the event loop until @p predicate is true; the elapsed milliseconds. @p intervalMs is
    // the time between two checks. @p what is a text, or a function that gives the text at the
    // time out.
    function waitUntil(predicate, timeoutMs, what, intervalMs) {
        const step = intervalMs === undefined ? 5 : intervalMs
        const start = now()
        while (!predicate()) {
            if (now() - start > timeoutMs) {
                fail("Timed out after " + timeoutMs + " ms: "
                     + (typeof what === "function" ? what() : what))
            }
            pause(step)
        }
        return now() - start
    }

    // The root item of the window: the content item of ApplicationWindow and its header.
    function rootItem() {
        const content = mainWindow.contentItem
        return content.parent ? content.parent : content
    }

    function grid() {
        const view = findChild(rootItem(), "libraryThumbnailGridView")
        verify(view !== null, "the Library shows the photo grid")
        return view
    }

    // The tiles on the screen, as the tile layer draws them (#1550): the photo index and the
    // element id of each.
    function onScreenCards(view) {
        const layer = view.tileLayer
        const indices = layer.shownIndices()
        const shown = []
        for (let i = 0; i < indices.length; ++i) {
            shown.push({ view: view, index: indices[i],
                         elementId: layer.tileState(indices[i]).elementId })
        }
        return shown
    }

    // The tile draws a thumbnail of at least @p minEdge px. A photo without a thumbnail (a
    // missing source or an error) counts as shown: no thumbnail comes for it.
    function cardShowsTier(card, minEdge) {
        const state = card.view.tileLayer.tileState(card.index)
        if (state.missing || state.error) {
            return true
        }
        return state.tier > 0 && state.tier >= minEdge
    }

    function screenShowsTier(view, minEdge) {
        const start = now()
        const cards = onScreenCards(view)
        let shown = cards.length > 0
        for (let i = 0; shown && i < cards.length; ++i) {
            shown = cardShowsTier(cards[i], minEdge)
        }
        checkMs += now() - start
        return shown
    }

    // The cards on the screen that do not show the tier: element id, URL, Image state.
    function missingThumbnails(view, minEdge) {
        const cards = onScreenCards(view)
        const missing = []
        for (let i = 0; i < cards.length; ++i) {
            const card = cards[i]
            if (cardShowsTier(card, minEdge)) {
                continue
            }
            const state = view.tileLayer.tileState(card.index)
            missing.push("element " + card.elementId + " index " + card.index
                         + " tier " + state.tier + " loading " + state.loading
                         + " pinned " + view.tileLayer.pinnedTier(card.elementId))
        }
        return "view " + view + " cards on screen " + cards.length + ", not shown "
                + missing.length + ": " + missing.slice(0, 8).join("; ")
    }

    function waitForThumbnails(view, minEdge, timeoutMs, what) {
        const start = now()
        while (!screenShowsTier(view, minEdge)) {
            if (now() - start > timeoutMs) {
                fail("Timed out after " + timeoutMs + " ms: " + what + ". "
                     + missingThumbnails(view, minEdge))
            }
            pause(thumbnailCheckMs)
        }
        return now() - start
    }

    function zoomSettled(view) {
        return !view._zoomLayoutAnimating && !view.thumbnailBindingSuspended
    }

    function timedWheel(view, yDelta, modifiers) {
        const overlay = view.inputOverlay
        const start = now()
        mouseWheel(overlay, overlay.width / 2, overlay.height / 2, 0, yDelta, Qt.NoButton,
                   modifiers)
        return now() - start
    }

    function timedClick(item) {
        const start = now()
        mouseClick(item)
        return now() - start
    }

    function countsSince(before) {
        const after = frameRecorder.renditionCounts()
        return {
            sourceDecodes: after.sourceDecodes - before.sourceDecodes,
            pipelineRenders: after.pipelineRenders - before.pipelineRenders,
            tierScales: after.tierScales - before.tierScales,
            masterRenders: after.masterRenders - before.masterRenders,
            requests: after.requests - before.requests,
            memoryHits: after.memoryHits - before.memoryHits,
            diskHits: after.diskHits - before.diskHits,
            diskMisses: after.diskMisses - before.diskMisses
        }
    }

    function stats(values) {
        if (values.length === 0) {
            return { count: 0 }
        }
        const sorted = values.slice().sort(function(a, b) { return a - b })
        return {
            count: sorted.length,
            min: sorted[0],
            p50: sorted[Math.round(0.5 * (sorted.length - 1))],
            max: sorted[sorted.length - 1]
        }
    }

    function beginOperation(name, conditions) {
        checkMs = 0
        frameRecorder.beginOperation(name, conditions)
    }

    function endOperation(values) {
        values.checkMs = checkMs
        frameRecorder.endOperation(values)
    }

    // Scroll @p screens screens down with wheel notches (not measured).
    function scrollScreens(view, screens) {
        const notches = Math.ceil(screens * view.view.height / 120)
        for (let i = 0; i < notches; ++i) {
            timedWheel(view, -120, Qt.NoModifier)
            pause(16)
        }
    }

    function libraryCondition() {
        return configText("library", "flat")
    }

    function initTestCase() {
        // One exposed window: the render loop paces the frames of the production window as in
        // alcedo_main.
        testCase.Window.window.visible = false
        frameRecorder.captureRenderLoopTiming()
        verify(frameRecorder.openProject(), "the copy of the project opens")
        waitUntil(function() { return frameRecorder.libraryReady() }, 300000, "the project opens")
        mainWindow = frameRecorder.createMainWindow(configInt("zoom_level", 4))
        verify(mainWindow !== null, "Main of Alcedo.Main is created")
        waitUntil(function() { return mainWindow.visible && mainWindow.width > 0 }, 30000,
                  "the window shows")
        waitUntil(function() { return !appModules.library.queryUpdating }, 60000,
                  "the Library shows its result")
    }

    function cleanupTestCase() {
        if (pacing) {
            pacing.destroy()
        }
        if (mainWindow) {
            frameRecorder.closeMainWindow()
            mainWindow = null
        }
    }

    // Start the item that animates on every frame, and record 2 s without an operation: the
    // frame intervals of the render loop alone, to read the rows of the run with.
    function startPacing() {
        if (pacing) {
            return
        }
        pacing = pacingComponent.createObject(rootItem())
        pause(200)
        beginOperation("idle", { library: libraryCondition() })
        pause(2000)
        endOperation({})
    }

    // ── Stacked library: preparation run ──
    // Stack 4 photos at every 10 photos of the first page, 60 stacks; the copy keeps them.
    function test_prepareStacks() {
        verify(frameRecorder.startStackPreparation(4, 10, 60), "the stacks start")
        waitUntil(function() { return !frameRecorder.stackPreparationRunning() }, 1800000,
                  "the stacks are saved", 100)
        verify(frameRecorder.preparedStackCount() > 0, "stacks were saved")
    }

    function prepareStackedLibrary() {
        if (libraryCondition() !== "stacks") {
            return
        }
        verify(frameRecorder.expandStacks(), "the stack list of the stacked library is read")
        pause(50)
        waitUntil(function() { return !appModules.library.queryUpdating }, 60000,
                  "the expanded stacks show")
    }

    // ── Library <-> Editor ──
    function workspaceShown(target) {
        return appModules.workspaceRouter.workspace === target
                && !appModules.library.queryUpdating
    }

    function workspaceState(target) {
        return function() {
            return "the " + target + " shows (workspace " + appModules.workspaceRouter.workspace
                    + ", queryUpdating " + appModules.library.queryUpdating + ")"
        }
    }

    // After a switch to the Library: the time until each card on the screen shows a thumbnail,
    // at most @p timeoutMs. A card that requests no thumbnail (#1553) does not stop the run: the
    // values give the cards that showed none.
    function libraryThumbnailValues(view, start, timeoutMs) {
        while (!screenShowsTier(view, 0) && now() - start < timeoutMs) {
            pause(thumbnailCheckMs)
        }
        const values = { thumbnailsShownMs: now() - start, cardsWithoutThumbnail: 0 }
        if (!screenShowsTier(view, 0)) {
            values.thumbnailsShownMs = -1
            const cards = onScreenCards(view)
            const missing = []
            for (let i = 0; i < cards.length; ++i) {
                if (!cardShowsTier(cards[i], 0)) {
                    missing.push(cards[i].elementId)
                }
            }
            values.cardsWithoutThumbnail = missing.length
            values.elementsWithoutThumbnail = missing
            console.warn("frame_time: cards without a thumbnail after the switch: "
                         + missingThumbnails(view, 0))
        }
        return values
    }

    function switchWorkspace(button, target) {
        mouseClick(button)
        waitUntil(function() { return workspaceShown(target) }, 60000,
                  workspaceState(target))
        if (target === "library") {
            libraryThumbnailValues(grid(), now(), 15000)
        }
        pause(500)
    }

    function measureSwitch(button, from, target, repeat) {
        const before = frameRecorder.renditionCounts()
        const contentYBefore = from === "library" ? grid().contentY : -1
        beginOperation("switch_" + from + "_to_" + target, {
            library: libraryCondition(),
            repeat: repeat
        })
        const start = now()
        const handlerMs = timedClick(button)
        const shownMs = waitUntil(function() { return workspaceShown(target) }, 60000,
                                  "the " + target + " shows")
        let thumbnails = { thumbnailsShownMs: -1, cardsWithoutThumbnail: 0 }
        let contentY = -1
        if (target === "library") {
            const view = grid()
            thumbnails = libraryThumbnailValues(view, start, 15000)
            contentY = view.contentY
        }
        pause(tailMs)
        const values = countsSince(before)
        values.clickHandlerMs = handlerMs
        values.workspaceShownMs = shownMs
        values.thumbnailsShownMs = thumbnails.thumbnailsShownMs
        values.cardsWithoutThumbnail = thumbnails.cardsWithoutThumbnail
        if (thumbnails.elementsWithoutThumbnail) {
            values.elementsWithoutThumbnail = thumbnails.elementsWithoutThumbnail
        }
        values.gridContentY = contentY
        values.gridContentYBefore = contentYBefore
        endOperation(values)
        pause(500)
    }

    // Open the editor with a double click on the card in the middle of the screen.
    function openEditorOnScreenCard(view) {
        const cards = onScreenCards(view)
        verify(cards.length > 0, "the screen shows cards")
        // The card nearest the middle of the viewport. The tiles of the justified rows come in
        // the order of their slots, not of the screen.
        let card = cards[0]
        let centre = null
        let nearest = Number.MAX_VALUE
        for (let i = 0; i < cards.length; ++i) {
            // The tile layer and the input overlay fill the grid view.
            const r = view.tileLayer.drawnRect(cards[i].index)
            const cx = r.x + r.width / 2
            const cy = r.y + r.height / 2
            const dx = cx - view.view.width / 2
            const dy = cy - view.view.height / 2
            if (dx * dx + dy * dy < nearest) {
                nearest = dx * dx + dy * dy
                card = cards[i]
                centre = Qt.point(cx, cy)
            }
        }
        const elementId = card.elementId
        mouseDoubleClickSequence(view.inputOverlay, centre.x, centre.y)
        waitUntil(function() { return workspaceShown("editor") }, 60000, function() {
            return workspaceState("editor")() + " after a double click on element " + elementId
        })
        compare(appModules.workspaceRouter.elementId, elementId,
                "the editor shows the photo of the card")
        pause(500)
    }

    function test_switch() {
        prepareStackedLibrary()
        const view = grid()
        waitForThumbnails(view, 0, 180000, "the first screen shows its thumbnails")
        // Editor to Library is measured with the grid away from the top.
        scrollScreens(view, 5)
        waitForThumbnails(view, 0, 180000, "the scrolled screen shows its thumbnails")
        verify(view.contentY > view.view.height, "the grid is away from the top")
        const navigation = findChild(rootItem(), "editorWorkspaceNavigation")
        const editorButton = findChild(navigation, "editorNavButton")
        const libraryButton = findChild(navigation, "libraryNavButton")
        verify(editorButton !== null && libraryButton !== null, "the workspace switch shows")
        // The first open of the editor (its first render and pipelines) is not measured. It
        // opens a photo of the scrolled screen.
        openEditorOnScreenCard(view)
        switchWorkspace(libraryButton, "library")
        startPacing()
        for (let i = 0; i < switchRepeats; ++i) {
            // The return to the Library can show the top of the grid (#1546): each switch
            // starts with the grid 5 screens away from the top. Each row gives the position of
            // the grid after the return (gridContentY).
            const shown = grid()
            if (shown.contentY < 4 * shown.view.height) {
                scrollScreens(shown, 5)
                libraryThumbnailValues(shown, now(), 15000)
                pause(500)
            }
            measureSwitch(editorButton, "library", "editor", i)
            measureSwitch(libraryButton, "editor", "library", i)
        }
    }

    // ── Thumbnails after a return and after a result replacement (#1553) ──
    // Not a measurement: a check that fails. After each return from the Editor and after each
    // replacement of the Library result (a sort change, in the Library and while the Editor
    // shows), every card on the screen shows its thumbnail. A card that requested no thumbnail
    // shows neither a thumbnail nor the loading mark, and stays so.
    readonly property int thumbnailCheckTimeoutMs: 60000

    function checkScreenThumbnails(what) {
        const view = grid()
        waitUntil(function() { return zoomSettled(view) && !appModules.library.queryUpdating },
                  60000, "the grid settles: " + what)
        waitForThumbnails(view, 0, thumbnailCheckTimeoutMs, "every card shows its thumbnail: " + what)
    }

    // Replace the Library result through the sort action of the Inspector, and wait for it.
    function replaceLibraryResult(field, descending) {
        appModules.library.ToggleInspectorSort(field, descending)
        pause(50)
        waitUntil(function() { return !appModules.library.queryUpdating }, 60000,
                  "the replaced result shows")
    }

    function scrollAwayFromTop(view) {
        if (view.contentY < 4 * view.view.height) {
            scrollScreens(view, 5)
        }
    }

    function test_thumbnailsAfterSwitch() {
        prepareStackedLibrary()
        const navigation = findChild(rootItem(), "editorWorkspaceNavigation")
        const editorButton = findChild(navigation, "editorNavButton")
        const libraryButton = findChild(navigation, "libraryNavButton")
        verify(editorButton !== null && libraryButton !== null, "the workspace switch shows")
        checkScreenThumbnails("the first screen")
        scrollAwayFromTop(grid())
        checkScreenThumbnails("the scrolled screen")
        openEditorOnScreenCard(grid())

        // Returns from the Editor.
        for (let i = 0; i < switchRepeats; ++i) {
            switchWorkspace(libraryButton, "library")
            checkScreenThumbnails("return " + i + " from the Editor")
            scrollAwayFromTop(grid())
            checkScreenThumbnails("the scrolled screen before switch " + i + " to the Editor")
            switchWorkspace(editorButton, "editor")
        }

        // A result replacement while the Editor shows, then the return.
        replaceLibraryResult("date", true)
        switchWorkspace(libraryButton, "library")
        checkScreenThumbnails("the return after a sort change in the Editor")
        replaceLibraryResult("date", true)
        checkScreenThumbnails("the sort change back in the Library")

        // Result replacements in the Library, away from the top; each shows its first screen.
        for (let i = 0; i < switchRepeats; ++i) {
            scrollAwayFromTop(grid())
            replaceLibraryResult("date", i % 2 === 0)
            checkScreenThumbnails("sort change " + i + " in the Library")
            replaceLibraryResult("date", i % 2 === 0)
            checkScreenThumbnails("sort change " + i + " back in the Library")
        }

        // A result replacement during a zoom: the grid defers the releases of a zoom until the
        // zoom settles. Zoom notches in both directions keep the zoom going until the replaced
        // result shows.
        for (let i = 0; i < 4; ++i) {
            replaceDuringZoom(grid(), i % 2 === 0)
            checkScreenThumbnails("sort change " + i + " during a zoom")
        }
    }

    function replaceDuringZoom(view, descending) {
        waitUntil(function() { return zoomSettled(view) }, 30000, "the zoom settles")
        const overlay = view.inputOverlay
        const notch = function(yDelta) {
            mouseWheel(overlay, overlay.width / 2, overlay.height / 2, 0, yDelta, Qt.NoButton,
                       Qt.ControlModifier)
            pause(40)
        }
        notch(-120)
        verify(view.thumbnailBindingSuspended, "the zoom suspends the thumbnail binding")
        appModules.library.ToggleInspectorSort("date", descending)
        let notches = 1
        const start = now()
        do {
            notch(notches % 2 === 0 ? -120 : 120)
            ++notches
            if (now() - start > 60000) {
                fail("Timed out: the replaced result shows during the zoom")
            }
        } while (appModules.library.queryUpdating || notches % 2 !== 0)
        verify(view.thumbnailBindingSuspended, "the result was replaced during the zoom")
    }

    // ── Zoom steps ──
    function zoomStep(view, yDelta, measured) {
        waitUntil(function() { return zoomSettled(view) }, 30000, "the zoom settles")
        const from = view.zoomLevel
        const to = from - (yDelta > 0 ? 1 : -1)
        const before = frameRecorder.renditionCounts()
        if (measured) {
            beginOperation("zoom_step", {
                layout: view.justified ? "justified" : "classic",
                fromColumns: zoomColumns[from],
                toColumns: zoomColumns[to],
                direction: yDelta > 0 ? "larger" : "smaller"
            })
        }
        // The zoom end (#1555): from the end of the pin suspension, which changes the pins of
        // the new tier, until the end of the operation.
        const markZoomEnd = function() {
            if (!view.thumbnailBindingSuspended) {
                frameRecorder.markPhase("zoomEnd")
            }
        }
        view.thumbnailBindingSuspendedChanged.connect(markZoomEnd)
        const start = now()
        const handlerMs = timedWheel(view, yDelta, Qt.ControlModifier)
        compare(view.zoomLevel, to, "the wheel notch changes the zoom level by one")
        const settledMs = waitUntil(function() { return zoomSettled(view) }, 30000,
                                    "the zoom settles")
        waitForThumbnails(view, zoomEdges[to], measured ? 60000 : 180000,
                          "the tier of the level shows")
        const tierMs = now() - start
        pause(tailMs)
        view.thumbnailBindingSuspendedChanged.disconnect(markZoomEnd)
        if (measured) {
            const values = countsSince(before)
            values.wheelHandlerMs = handlerMs
            values.settledMs = settledMs
            values.tierShownMs = tierMs
            values.visiblePhotos = onScreenCards(view).length
            endOperation(values)
        }
        pause(500)
    }

    function test_zoom() {
        const view = grid()
        compare(view.justified, configText("layout", "classic") === "justified",
                "the grid shows the layout of the run")
        waitForThumbnails(view, 0, 180000, "the first screen shows its thumbnails")
        // Not measured: to 2 columns, which fills the caches of the levels on the way.
        while (view.zoomLevel > 0) {
            zoomStep(view, 120, false)
        }
        startPacing()
        while (view.zoomLevel < zoomColumns.length - 1) {
            zoomStep(view, -120, true)
        }
        while (view.zoomLevel > 0) {
            zoomStep(view, 120, true)
        }
    }

    // ── Scroll ──
    // The screens of a scroll run: the 20 screens of the scroll and the screen after them, with
    // the prefetch rows of the last one.
    readonly property int scrollScreenCount: 20

    // Not a measurement: fill the disk cache with the photos of the scroll of test_scroll, one
    // screen at a time, so that a later run with this disk cache is warm (#1552). A cold scroll
    // passes rows before their renders end, and their canceled requests store nothing.
    function test_fillScrollCache() {
        const view = grid()
        const edge = zoomEdges[view.zoomLevel]
        // The photos without a thumbnail have no stored tier; the warm runs read their list
        // (#1579). Each screen settles here, so each of their requests ends with its failure.
        frameRecorder.trackFailedThumbnails()
        const failed = []
        const noteFailed = function() {
            const cards = onScreenCards(view)
            for (let k = 0; k < cards.length; ++k) {
                const state = view.tileLayer.tileState(cards[k].index)
                if (state.error || state.missing) {
                    failed.push(state.elementId)
                }
            }
        }
        waitForThumbnails(view, edge, 180000, "the first screen shows its thumbnails")
        noteFailed()
        for (let i = 0; i <= scrollScreenCount; ++i) {
            scrollScreens(view, 1)
            waitForThumbnails(view, edge, 180000, "screen " + (i + 1) + " shows its thumbnails")
            noteFailed()
            // The photos of the prefetch rows below the screen.
            pause(200)
        }
        // The disk cache writer stores the last photos.
        pause(2000)
        verify(frameRecorder.saveFailedThumbnails(failed), "the list of the photos without a "
               + "thumbnail is stored")
    }

    function test_scroll() {
        const view = grid()
        const level = view.zoomLevel
        const cache = configText("cache_state", "warm")
        waitForThumbnails(view, zoomEdges[level], 180000, "the first screen shows its thumbnails")
        startPacing()
        const notches = Math.ceil(scrollScreenCount * view.view.height / 120)
        const startY = view.contentY
        const before = frameRecorder.renditionCounts()
        beginOperation("scroll", {
            layout: view.justified ? "justified" : "classic",
            columns: zoomColumns[level],
            cache: cache
        })
        const handlers = []
        // The tiles that entered the view before their photo (#1552): before each notch, the
        // tiles in the view that wait for their photo (the loading mark or an empty well). The
        // first screen shows all its photos, so each of them entered during the scroll.
        const waiting = {}
        // Index -> element id of the tiles with the loading mark.
        const loadingMarks = {}
        // The tiles with the loading mark whose photo page was not read yet when they entered.
        const pageWaits = {}
        // The tiles with the loading mark whose photo had no pin of the tile layer yet.
        const unpinned = {}
        let checksWithWaiting = 0
        const checkEntering = function() {
            const checkStart = now()
            const indices = view.tileLayer.waitingIndices()
            if (indices.length > 0) {
                ++checksWithWaiting
            }
            for (let k = 0; k < indices.length; ++k) {
                waiting[indices[k]] = true
                const tileState = view.tileLayer.tileState(indices[k])
                if (tileState.loading) {
                    loadingMarks[indices[k]] = tileState.elementId
                    if (!tileState.itemLoaded) {
                        pageWaits[indices[k]] = true
                    }
                    if (view.tileLayer.pinnedTier(tileState.elementId) === 0) {
                        unpinned[indices[k]] = true
                    }
                }
            }
            checkMs += now() - checkStart
        }
        const start = now()
        for (let i = 0; i < notches; ++i) {
            // The events that the app queued before the notch run first, as with the wheel
            // messages of the system: a notch that is late still waits for one event pass.
            const due = start + i * notchIntervalMs
            pause(Math.max(0, Math.round(due - now())))
            checkEntering()
            handlers.push(timedWheel(view, -120, Qt.NoModifier))
        }
        const scrolledMs = now() - start
        const scrollCounts = countsSince(before)
        // The last screen: the time from the last notch until it shows its thumbnails.
        const lastNotch = now()
        waitForThumbnails(view, zoomEdges[level], 180000, "the last screen shows its thumbnails")
        const lastScreenMs = now() - lastNotch
        pause(tailMs)
        const values = countsSince(before)
        values.notches = notches
        values.notchIntervalMs = notchIntervalMs
        values.scrollMs = scrolledMs
        values.screens = (view.contentY - startY) / view.view.height
        values.wheelHandlerMs = stats(handlers)
        values.scrollSourceDecodes = scrollCounts.sourceDecodes
        values.scrollPipelineRenders = scrollCounts.pipelineRenders
        values.lastScreenShownMs = lastScreenMs
        values.waitingTiles = Object.keys(waiting).length
        values.loadingMarkTiles = Object.keys(loadingMarks).length
        values.loadingMarkPageTiles = Object.keys(pageWaits).length
        values.loadingMarkUnpinnedTiles = Object.keys(unpinned).length
        // A photo whose thumbnail request fails (a render error or a missing source file) has
        // no stored tier: it shows the loading mark until the failure in each run (#1579). The
        // fill run of the disk cache lists them; this run adds the ones that failed here.
        const failed = {}
        const failedIds = frameRecorder.storedFailedThumbnails().concat(
                    frameRecorder.failedThumbnails())
        for (let k = 0; k < failedIds.length; ++k) {
            failed[failedIds[k]] = true
        }
        values.loadingMarkFailedTiles = Object.keys(loadingMarks).filter(
                    index => failed[loadingMarks[index]] === true).length
        if (cache === "warm") {
            // The photos of the tiles that the check below counts.
            values.loadingMarkWaitIds = Object.keys(loadingMarks).filter(
                        index => failed[loadingMarks[index]] !== true).map(
                        index => loadingMarks[index])
        }
        values.checksWithWaiting = checksWithWaiting
        endOperation(values)
        // With a warm disk cache the photos of the rows ahead of the view arrive before the rows
        // enter it (#1552), except the photos without a thumbnail.
        if (cache === "warm") {
            compare(values.loadingMarkTiles - values.loadingMarkFailedTiles, 0,
                    "no tile of a photo with a thumbnail shows the loading mark when it enters")
        }
    }

    // ── Scroll bar drag (#1552) ──
    // A drag of the scroll bar from the top to the end of the result, in steps of 16 ms. The
    // drag requests no thumbnail of the rows that it passes: the requests of the operation are
    // the ones of the photos that the grid pins at the stop position (the view and its prefetch
    // rows). Not only a measurement: the run fails when the drag requests more.
    readonly property int dragSteps: 60

    function test_scrollBarDrag() {
        const view = grid()
        const bar = findChild(rootItem(), "thumbnailGridView_scrollBar")
        verify(bar !== null, "the grid shows its scroll bar")
        // The Library can open at the position of its last view.
        view.restoreContentY(-view.layoutContentHeight())
        waitUntil(function() { return bar.position <= 0.001 }, 10000,
                  function() { return "the grid moves to the top: scroll bar at " + bar.position })
        waitForThumbnails(view, zoomEdges[view.zoomLevel], 180000,
                          "the first screen shows its thumbnails")
        startPacing()
        // The disk cache writer and the idle master renders of the first screen end first.
        pause(1000)
        const before = frameRecorder.renditionCounts()
        beginOperation("scroll_bar_drag", {
            layout: view.justified ? "justified" : "classic",
            columns: zoomColumns[view.zoomLevel],
            photos: appModules.library.totalCount
        })
        const x = bar.width / 2
        const fromY = Math.max(2, bar.size * bar.height / 2)
        const toY = bar.height + 20
        const start = now()
        mousePress(bar, x, fromY, Qt.LeftButton)
        for (let i = 1; i <= dragSteps; ++i) {
            pause(16)
            mouseMove(bar, x, fromY + (toY - fromY) * i / dragSteps, -1, Qt.LeftButton)
        }
        const dragCounts = countsSince(before)
        mouseRelease(bar, x, toY, Qt.LeftButton)
        const dragMs = now() - start
        const shownMs = waitForThumbnails(view, zoomEdges[view.zoomLevel], 180000,
                                          "the stop position shows its thumbnails")
        pause(tailMs)
        const values = countsSince(before)
        const pinned = view.tileLayer.pinnedElementIds().length
        values.dragMs = dragMs
        values.dragSteps = dragSteps
        values.requestsDuringDrag = dragCounts.requests
        values.stopShownMs = shownMs
        values.pinnedAtStop = pinned
        values.visiblePhotos = onScreenCards(view).length
        values.scrollFraction = view.contentY / Math.max(1, view.layoutContentHeight())
        endOperation(values)
        verify(values.scrollFraction > 0.9, "the drag reaches the end of the result")
        verify(values.requests <= pinned,
               "the drag requests the photos of the stop position only: " + values.requests
               + " requests, " + pinned + " pinned photos")
    }

    // ── Zoom to a larger tier ──
    // The run starts with an empty disk cache at the level of ALCEDO_FRAME_TIME_ZOOM_LEVEL, so
    // the caches hold only the smaller tier when the zoom to TARGET_LEVEL starts. The photos are
    // checked every 25 ms for the time at which each shows the new tier.
    function test_tier() {
        const target = configInt("target_level", -1)
        const view = grid()
        const from = view.zoomLevel
        verify(target >= 0 && target < from, "the target level shows larger photos")
        waitForThumbnails(view, zoomEdges[from], 180000, "the smaller tier shows")
        // The disk cache writer stores the smaller tier.
        pause(1000)
        // With "idle_masters", the photos of the screen get their 1024 masters in idle time
        // first (#1548): the time and the disk space of that idle work go into the row.
        const idleStart = now()
        const idleBefore = frameRecorder.renditionCounts()
        const idleMasters = configText("idle_masters", "") === "1"
        if (idleMasters) {
            waitUntil(function() {
                return frameRecorder.renditionCounts().waitingMasterRenders === 0
            }, 600000, "the master renders end", 100)
            // The disk cache writer stores the last master.
            pause(1000)
        }
        const idleAfter = frameRecorder.renditionCounts()
        const idleMs = now() - idleStart
        startPacing()
        const before = frameRecorder.renditionCounts()
        beginOperation("zoom_to_larger_tier", {
            layout: view.justified ? "justified" : "classic",
            fromColumns: zoomColumns[from],
            toColumns: zoomColumns[target],
            fromEdge: zoomEdges[from],
            toEdge: zoomEdges[target],
            cache: idleMasters ? "idle masters" : "smaller tier"
        })
        const start = now()
        let handlerMs = 0
        while (view.zoomLevel > target) {
            handlerMs += timedWheel(view, 120, Qt.ControlModifier)
            pause(16)
        }
        // The time from the first wheel notch until each photo on the screen shows the new tier.
        const edge = zoomEdges[target]
        const shownAt = {}
        let allShownMs = -1
        while (allShownMs < 0) {
            if (now() - start > 180000) {
                fail("Timed out: the larger tier shows")
            }
            const checkStart = now()
            let all = zoomSettled(view)
            const cards = onScreenCards(view)
            for (let i = 0; i < cards.length; ++i) {
                const id = cards[i].elementId
                if (shownAt[id] === undefined && cardShowsTier(cards[i], edge)) {
                    shownAt[id] = now() - start
                }
                all = all && shownAt[id] !== undefined
            }
            checkMs += now() - checkStart
            if (all && cards.length > 0) {
                allShownMs = now() - start
            } else {
                pause(25)
            }
        }
        const visible = onScreenCards(view)
        const times = []
        for (let i = 0; i < visible.length; ++i) {
            times.push(shownAt[visible[i].elementId])
        }
        pause(tailMs)
        const values = countsSince(before)
        values.wheelHandlerMs = handlerMs
        values.visiblePhotos = visible.length
        values.photoTierShownMs = stats(times)
        values.allShownMs = allShownMs
        values.idleMs = idleMs
        values.idleMasterRenders = idleAfter.masterRenders - idleBefore.masterRenders
        values.idleRenders = idleAfter.pipelineRenders - idleBefore.pipelineRenders
        values.diskEntriesBeforeZoom = idleAfter.diskEntries
        values.diskBytesBeforeZoom = idleAfter.diskBytes
        endOperation(values)
    }
}
