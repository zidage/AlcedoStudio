import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Alcedo.Main 1.0

// Persistent left rail for editor-wide tools plus the independent transaction
// and Version panels. Only the active panel body is loaded; scroll offsets live
// on the rail so Loader teardown/recreation restores the prior viewport.
//
// Fold motion matches the filmstrip: panelOpenProgress interpolates the rail's
// layout width so the center viewport grows and shrinks with the panel. The
// icon column stays put; the panel host clips a full-width body.
//
// The panel is the Inspect card area (EditorInspectCards, #1379) above the
// selected page. It is open while a page is selected or the card area is on;
// with the card area on and no page, it shows only the cards. The photo strip
// (EditorInspectPhotoStrip, #1399) heads the card area and does not scroll.
Item {
    id: root
    objectName: "editorWorkspaceRail"

    property var theme: null
    property var host: null
    property var editorSession: null
    property var interactionPolicy: null
    // The viewport's EditorInteractionController and the comparison, for the Navigator card.
    property var viewInteraction: null
    property var comparison: null
    property var adjustmentTransfer: (typeof appModules !== "undefined" && appModules)
                                      ? appModules.adjustmentTransfer : null
    property bool recoveryPending: false
    property var historyModel: internalHistoryModel
    property Item blurSource: null

    // Scroll offsets stored outside Loader-owned panel bodies.
    property real historyListContentY: 0
    property real versionsListContentY: 0
    property real maskGroupsListContentY: 0
    property real lutsListContentY: 0
    // LUT browser view state, kept here because the page body unloads on close.
    // The width is the user's drag-resized choice; expandedPanelWidth clamps it.
    property real lutPanelWidth: appTheme.editorLutBrowserPanelWidth
    property string lutViewMode: "grid"
    // Widest the expanded panel may be; the workspace keeps its viewport minimum.
    property real maximumPanelWidth: appTheme.editorLutBrowserPanelWidth
    property string _lastBodyPage: ""

    readonly property bool versionCheckoutEnabled: editorSession
                                                  ? !root.recoveryPending
                                                    && Boolean(editorSession.actions.canCheckoutVersion)
                                                  : !root.recoveryPending
    readonly property string versionCheckoutDisabledReason: root.recoveryPending
                                                            ? qsTr("Resolve the editor save first")
                                                            : (interactionPolicy
                                                               ? String(interactionPolicy.checkoutVersionReason || "")
                                                               : "")

    readonly property color colText: theme ? theme.colText : appTheme.textColor
    readonly property color colMuted: theme ? theme.colTextMuted : appTheme.textMutedColor
    readonly property color colCardSurface: theme ? theme.colCardSurface : appTheme.cardSurfaceColor
    readonly property color colCardBorder: theme ? theme.colCardBorder : appTheme.cardBorderColor
    readonly property int panelRadius: theme ? theme.panelRadius : appTheme.panelRadius

    readonly property string activePage: editorSession
                                         ? String(editorSession.editorToolPanelPage || "")
                                         : ""
    readonly property var inspectCards: editorSession && editorSession.inspectCards
                                        ? editorSession.inspectCards : null
    readonly property bool inspectShown: root.inspectCards ? root.inspectCards.areaVisible : false
    readonly property bool panelExpanded: isPanelPage(activePage) || root.inspectShown
    // What the panel shows. A closing fold keeps the content it had, so the
    // clipped panel does not change while it slides away (syncShownContent).
    property bool _shownInspect: false
    readonly property int railWidth: 68
    readonly property int expandedPanelWidth: {
        if (bodyPage === "nodes" || bodyPage === "maskgroups")
            return nodesLayoutStore.preferredPanelWidth
        // LUT browser (LUT library plan L6A): the drag-resized width, capped so the
        // viewport keeps its minimum width.
        if (bodyPage === "luts")
            return clampLutPanelWidth(root.lutPanelWidth)
        return appTheme.editorSidePanelWidth
    }

    function clampLutPanelWidth(width) {
        return Math.round(Math.max(appTheme.editorLutBrowserPanelWidthMin,
                                   Math.min(width, root.maximumPanelWidth)))
    }
    readonly property int panelGap: appTheme.spaceSm

    // Visual fold progress (0 closed → 1 open). Drives layout width + body
    // opacity, the same behavior as EditorFilmstrip.dockExpandProgress.
    property real panelOpenProgress: 0
    property bool foldManualDrive: false
    property bool _motionArmed: false
    property int _foldDuration: appTheme.motionFoldOpenMs

    readonly property bool layoutExpanded: root.panelOpenProgress > 0.001
    readonly property real panelRevealWidth: (panelGap + expandedPanelWidth) * panelOpenProgress
    readonly property real totalWidth: railWidth + panelRevealWidth
    readonly property string bodyPage: _lastBodyPage

    function isPanelPage(page) {
        return page === "history" || page === "versions" || page === "nodes"
                || page === "maskgroups" || page === "luts"
    }

    readonly property string statusMessage: {
        var body = panelBodyLoader.item
        if (body && body.statusMessage !== undefined)
            return String(body.statusMessage || "")
        return ""
    }

    // Diagnostics / tests: body loader and delegate presence.
    readonly property Item panelBodyItem: panelBodyLoader.item
    readonly property bool panelBodyActive: panelBodyLoader.active
    readonly property int panelBodyCreateCount: _panelBodyCreateCount
    readonly property int panelBodyDestroyCount: _panelBodyDestroyCount
    property int _panelBodyCreateCount: 0
    property int _panelBodyDestroyCount: 0

    implicitWidth: totalWidth
    implicitHeight: 200
    Layout.preferredWidth: totalWidth
    Layout.minimumWidth: totalWidth
    Layout.maximumWidth: totalWidth
    Layout.fillHeight: true

    EditorHistoryModel {
        id: internalHistoryModel
        editorSession: root.editorSession
    }

    EditorNodeLayoutStore {
        id: nodesLayoutStore
    }

    EditorNodeController {
        id: nodesController
        objectName: "editorNodeController"
        editorSession: root.editorSession
        layoutStore: nodesLayoutStore
    }

    readonly property alias nodeController: nodesController

    function driveFoldProgress(value) {
        foldManualDrive = true
        panelOpenProgress = Math.max(0, Math.min(1, value))
    }

    function endFoldDrive() {
        foldManualDrive = false
        panelOpenProgress = panelExpanded ? 1 : 0
    }

    function selectPage(page) {
        if (!editorSession) return
        if (String(editorSession.editorToolPanelPage || "") === page) {
            editorSession.editorToolPanelPage = ""
        } else {
            editorSession.editorToolPanelPage = page
        }
    }

    function captureBodyScroll() {
        var body = panelBodyLoader.item
        if (!body)
            return
        var y = 0
        if (body.listContentY !== undefined)
            y = Number(body.listContentY || 0)
        if (_lastBodyPage === "history")
            historyListContentY = y
        else if (_lastBodyPage === "versions")
            versionsListContentY = y
        else if (_lastBodyPage === "maskgroups")
            maskGroupsListContentY = y
        else if (_lastBodyPage === "luts")
            lutsListContentY = y
    }

    function applyBodyScrollRestore() {
        var body = panelBodyLoader.item
        if (!body || body.restoreListContentY === undefined)
            return
        var y = 0
        if (bodyPage === "history")
            y = historyListContentY
        else if (bodyPage === "versions")
            y = versionsListContentY
        else if (bodyPage === "maskgroups")
            y = maskGroupsListContentY
        else if (bodyPage === "luts")
            y = lutsListContentY
        body.restoreListContentY(y)
    }

    // Apply the selected page and the card area to the panel content. When both
    // are off the panel is closing: keep the last content, so the fold clips that
    // content until panelOpenProgress reaches 0.
    function syncShownContent() {
        // Capture scroll of the body that is about to be destroyed or hidden.
        captureBodyScroll()
        var page = isPanelPage(activePage) ? activePage : ""
        if (page === "" && !inspectShown)
            return
        _lastBodyPage = page
        _shownInspect = inspectShown
    }

    onActivePageChanged: syncShownContent()
    onInspectShownChanged: syncShownContent()

    onPanelExpandedChanged: {
        _foldDuration = panelExpanded ? appTheme.motionFoldOpenMs : appTheme.motionFoldCloseMs
        if (!foldManualDrive)
            panelOpenProgress = panelExpanded ? 1 : 0
    }

    Component.onCompleted: {
        panelOpenProgress = panelExpanded ? 1 : 0
        _lastBodyPage = isPanelPage(activePage) ? activePage : ""
        _shownInspect = inspectShown
        _motionArmed = true
    }

    Behavior on panelOpenProgress {
        enabled: root._motionArmed && !root.foldManualDrive
        NumberAnimation {
            duration: appTheme.reduceMotion ? 0 : root._foldDuration
            easing.type: appTheme.motionEasing
        }
    }

    Rectangle {
        id: rail
        objectName: "editorToolRail"
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: root.railWidth
        radius: root.panelRadius
        color: root.colCardSurface
        border.width: 1
        border.color: root.colCardBorder

        Column {
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.margins: appTheme.spaceXs
            spacing: appTheme.spaceXs

            component RailButton: EditorRailButton {
                width: parent ? parent.width : implicitWidth
                textColor: root.colText
                mutedColor: root.colMuted
                fillIdle: root.colCardSurface
                fillHover: appTheme.buttonHoveredFillColor
                fillPressed: appTheme.buttonPressedFillColor
            }

            RailButton {
                id: inspectRailButton
                objectName: "editorInspectRailButton"
                enabled: root.inspectCards !== null
                selected: root.inspectShown
                iconSrc: "qrc:/panel_icons/inspect.svg"
                label: qsTr("Inspect")
                actionName: selected ? qsTr("Hide Inspect Cards") : qsTr("Show Inspect Cards")
                onClicked: root.inspectCards.areaVisible = !root.inspectShown
            }

            // Separates the card area toggle from the page toggles below.
            Rectangle {
                width: parent.width
                height: 1
                color: root.colCardBorder
            }

            RailButton {
                id: historyRailButton
                objectName: "editorHistoryRailButton"
                selected: root.activePage === "history"
                iconSrc: "qrc:/history_icons/git-commit-horizontal.svg"
                label: qsTr("History")
                actionName: selected ? qsTr("Hide Edit History") : qsTr("Show Edit History")
                onClicked: root.selectPage("history")
            }

            RailButton {
                id: versionsRailButton
                objectName: "editorVersionsRailButton"
                enabled: root.versionCheckoutEnabled
                selected: root.activePage === "versions"
                iconSrc: "qrc:/panel_icons/versions.svg"
                label: qsTr("Versions")
                actionName: selected ? qsTr("Hide Versions") : qsTr("Show Versions")
                onClicked: root.selectPage("versions")
            }

            RailButton {
                id: nodesRailButton
                objectName: "editorNodesRailButton"
                selected: root.activePage === "nodes"
                iconSrc: "qrc:/panel_icons/pipeline.svg"
                label: qsTr("Nodes")
                actionName: selected ? qsTr("Hide Nodes") : qsTr("Show Nodes")
                onClicked: root.selectPage("nodes")
            }

            RailButton {
                id: maskGroupsRailButton
                objectName: "editorMaskGroupsRailButton"
                selected: root.activePage === "maskgroups"
                iconSrc: "qrc:/panel_icons/box-multiple.svg"
                label: qsTr("Mask Groups")
                actionName: selected ? qsTr("Hide Mask Groups") : qsTr("Show Mask Groups")
                onClicked: root.selectPage("maskgroups")
            }

            RailButton {
                id: lutsRailButton
                objectName: "editorLutsRailButton"
                selected: root.activePage === "luts"
                iconSrc: "qrc:/panel_icons/box.svg"
                label: qsTr("LUTs")
                actionName: selected ? qsTr("Hide LUT Browser") : qsTr("Show LUT Browser")
                onClicked: root.selectPage("luts")
            }

            // Separates the panel toggles above from the dialog launcher below.
            Rectangle {
                width: parent.width
                height: 1
                color: root.colCardBorder
            }

            RailButton {
                id: backgroundTasksRailButton
                objectName: "editorBackgroundTasksRailButton"
                enabled: root.host !== null
                iconSrc: "qrc:/panel_icons/clock-play.svg"
                label: qsTr("Tasks")
                actionName: qsTr("Background Tasks")
                onClicked: root.host.openBackgroundTasksDialog()
            }
        }
    }

    // Panel shell: host width tracks progress; the full-width body is clipped
    // so the viewport reflows with the fold (filmstrip mode).
    Item {
        id: historyPanelHost
        objectName: "editorToolPanelHost"
        anchors.left: rail.right
        anchors.leftMargin: root.panelGap * root.panelOpenProgress
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: root.expandedPanelWidth * root.panelOpenProgress
        visible: root.layoutExpanded
        opacity: root.panelOpenProgress
        clip: true

        // The photo strip (#1399) heads the Inspect area. It stays outside the scrolling
        // column, so the cards and the page pass under it.
        EditorInspectPhotoStrip {
            id: photoStrip
            objectName: "editorInspectPhotoStrip"
            anchors.left: parent.left
            anchors.top: parent.top
            width: root.expandedPanelWidth
            height: visible ? implicitHeight : 0
            visible: root._shownInspect
            theme: root.theme
            editorSession: root.editorSession
        }

        // The cards and the page scroll as one column (#1379): the cards keep their full
        // height, and the page fills the rest of the panel, at least
        // editorInspectPageHeightMin. Only the wheel and touch scroll the column, so a
        // drag in a card or a page keeps its own meaning; a page list scrolls first.
        Flickable {
            id: panelScroll
            objectName: "editorToolPanelScroll"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: photoStrip.bottom
            anchors.bottom: parent.bottom
            anchors.topMargin: photoStrip.visible ? root.panelGap : 0
            contentWidth: width
            contentHeight: historyPanel.visible ? historyPanel.y + historyPanel.height
                                                : inspectCardsArea.height
            acceptedButtons: Qt.NoButton
            boundsBehavior: Flickable.StopAtBounds
            interactive: contentHeight > height + 0.5
            clip: true
            onContentHeightChanged: panelScroll.returnToBounds()

            ScrollBar.vertical: AlcedoScrollBar {}

            EditorInspectCards {
                id: inspectCardsArea
                objectName: "editorInspectCardsArea"
                x: 0
                y: 0
                width: root.expandedPanelWidth
                height: visible ? implicitHeight : 0
                visible: root._shownInspect
                theme: root.theme
                editorSession: root.editorSession
                viewInteraction: root.viewInteraction
                comparison: root.comparison
                shown: root._shownInspect && root.layoutExpanded
            }

            Rectangle {
                id: historyPanel
                objectName: "editorToolPanel"
                width: root.expandedPanelWidth
                y: inspectCardsArea.visible ? inspectCardsArea.height + root.panelGap : 0
                height: inspectCardsArea.visible
                        ? Math.max(appTheme.editorInspectPageHeightMin, panelScroll.height - y)
                        : panelScroll.height
                x: 0
                visible: root.bodyPage.length > 0
                radius: root.panelRadius
                color: root.colCardSurface
                border.width: 1
                border.color: root.colCardBorder

                Loader {
                    id: panelBodyLoader
                    objectName: "editorToolBodyLoader"
                    anchors.fill: parent
                    // Keep the last body mounted while a close fold is in flight.
                    // A fully closed rail (progress ≈ 0) owns no list or graph delegates.
                    active: root.layoutExpanded && root.isPanelPage(root.bodyPage)
                    asynchronous: false
                    sourceComponent: {
                        if (root.bodyPage === "history")
                            return historyBodyComponent
                        if (root.bodyPage === "versions")
                            return versionsBodyComponent
                        if (root.bodyPage === "nodes")
                            return nodesBodyComponent
                        if (root.bodyPage === "maskgroups")
                            return maskGroupsBodyComponent
                        if (root.bodyPage === "luts")
                            return lutsBodyComponent
                        return null
                    }

                    onLoaded: {
                        root._panelBodyCreateCount += 1
                        root.applyBodyScrollRestore()
                    }
                }
            }
        }
    }

    // LUT browser width grip on the panel's trailing edge. Dragging resizes the
    // page live (the viewport reflows as it does during the fold); a double
    // click restores the default width.
    Item {
        id: lutResizeHandle
        objectName: "editorLutPanelResizeHandle"
        readonly property bool active: lutResizeDrag.active
        property real startWidth: 0

        visible: root.activePage === "luts" && root.panelOpenProgress > 0.999
        x: historyPanelHost.x + historyPanelHost.width - width / 2
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: appTheme.spaceSm
        z: 2

        Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.topMargin: root.panelRadius
            anchors.bottomMargin: root.panelRadius
            width: 1
            color: root.colMuted
            opacity: lutResizeHover.hovered || lutResizeHandle.active ? 1 : 0
            Behavior on opacity {
                enabled: !appTheme.reduceMotion
                NumberAnimation { duration: appTheme.motionFadeMs }
            }
        }

        HoverHandler {
            id: lutResizeHover
            cursorShape: Qt.SizeHorCursor
        }

        DragHandler {
            id: lutResizeDrag
            target: null
            xAxis.enabled: true
            yAxis.enabled: false
            cursorShape: Qt.SizeHorCursor
            onActiveChanged: {
                if (active)
                    lutResizeHandle.startWidth = root.expandedPanelWidth
            }
            onTranslationChanged: {
                if (active)
                    root.lutPanelWidth = root.clampLutPanelWidth(lutResizeHandle.startWidth
                                                                 + translation.x)
            }
        }

        TapHandler {
            onDoubleTapped: root.lutPanelWidth = appTheme.editorLutBrowserPanelWidth
        }
    }

    Component {
        id: historyBodyComponent
        EditorHistoryTransactionsPanel {
            theme: root.theme
            editorSession: root.editorSession
            historyModel: root.historyModel
            blurSource: root.blurSource
            Component.onDestruction: {
                // Capture final scroll if the rail still owns this page key.
                if (root._lastBodyPage === "history" && listContentY !== undefined)
                    root.historyListContentY = Number(listContentY || 0)
                root._panelBodyDestroyCount += 1
            }
        }
    }

    Component {
        id: versionsBodyComponent
        EditorVersionsPanel {
            theme: root.theme
            editorSession: root.editorSession
            adjustmentTransfer: root.adjustmentTransfer
            historyModel: root.historyModel
            versionCheckoutEnabled: root.versionCheckoutEnabled
            versionCheckoutDisabledReason: root.versionCheckoutDisabledReason
            Component.onDestruction: {
                if (root._lastBodyPage === "versions" && listContentY !== undefined)
                    root.versionsListContentY = Number(listContentY || 0)
                root._panelBodyDestroyCount += 1
            }
        }
    }

    Component {
        id: nodesBodyComponent
        EditorNodesPanel {
            theme: root.theme
            editorSession: root.editorSession
            nodeController: nodesController
            nodeLayoutStore: nodesLayoutStore
            Component.onDestruction: {
                root._panelBodyDestroyCount += 1
            }
        }
    }

    Component {
        id: maskGroupsBodyComponent
        // Shares nodesController / nodesLayoutStore with the Nodes page: one
        // owner, two projections of the same PipelineDocument DAG.
        EditorMaskGroupsPanel {
            theme: root.theme
            editorSession: root.editorSession
            nodeController: nodesController
            nodeLayoutStore: nodesLayoutStore
            Component.onDestruction: {
                if (root._lastBodyPage === "maskgroups" && listContentY !== undefined)
                    root.maskGroupsListContentY = Number(listContentY || 0)
                root._panelBodyDestroyCount += 1
            }
        }
    }

    Component {
        id: lutsBodyComponent
        // One browser over the application-wide LUT model and target.
        EditorLutBrowserPanel {
            theme: root.theme
            editorSession: root.editorSession
            host: root.host
            viewMode: root.lutViewMode
            onViewModeChanged: root.lutViewMode = viewMode
            Component.onDestruction: {
                if (root._lastBodyPage === "luts" && listContentY !== undefined)
                    root.lutsListContentY = Number(listContentY || 0)
                root._panelBodyDestroyCount += 1
            }
        }
    }
}
