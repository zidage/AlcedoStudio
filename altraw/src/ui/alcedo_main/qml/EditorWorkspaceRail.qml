import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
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
//
// The trailing edge resizes the panel on every page and folds it past the
// minimum width (EditorPanelResizeHandle, #1401). Under the cards the page is as
// high as the scrolling area, and a button scrolls down to it.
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
    // The Inspect cards at the top of the adjustment panel (#1588): a card dragged there
    // from this panel docks there, and back.
    property Item inspectPeer: null
    readonly property Item inspectCardsItem: inspectCardsArea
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
    property string lutViewMode: "grid"
    // Widest the expanded panel may be; the workspace keeps its viewport minimum.
    property real maximumPanelWidth: appTheme.editorLutBrowserPanelWidth
    property string _lastBodyPage: ""

    // Drag-resized widths (#1401): one for the LUT page, one for every other page and
    // for the cards alone. The host (Main.qml) keeps them so they outlast the editor
    // Loader; the local values stand in without one (panel tests). expandedPanelWidth
    // clamps them.
    readonly property bool _hostKeepsWidths: !!root.host
                                             && root.host.editorToolPanelWidth !== undefined
    property real _localToolPanelWidth: appTheme.editorSidePanelWidth
    property real _localLutPanelWidth: appTheme.editorLutBrowserPanelWidth
    readonly property real toolPanelWidth: root._hostKeepsWidths
                                           ? root.host.editorToolPanelWidth
                                           : root._localToolPanelWidth
    readonly property real lutPanelWidth: root._hostKeepsWidths
                                          ? root.host.editorLutPanelWidth
                                          : root._localLutPanelWidth
    // What a fold by the edge drag closed, so a drag back out opens it again.
    property string _foldedPage: ""
    property bool _foldedInspect: false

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
    readonly property bool _lutWidth: bodyPage === "luts"
    readonly property int panelMinimumWidth: root._lutWidth
                                             ? appTheme.editorLutBrowserPanelWidthMin
                                             : appTheme.editorSidePanelWidthMin
    readonly property int panelDefaultWidth: root._lutWidth
                                             ? appTheme.editorLutBrowserPanelWidth
                                             : appTheme.editorSidePanelWidth
    // The drag-resized width of the shown page, before the clamp. The workspace caps the
    // other side with it, so the two clamps do not depend on each other.
    readonly property real requestedPanelWidth: root._lutWidth ? root.lutPanelWidth
                                                               : root.toolPanelWidth
    readonly property real requestedRevealWidth: (panelGap + requestedPanelWidth)
                                                 * panelOpenProgress
    // The drag-resized width, capped so the viewport keeps its minimum width.
    readonly property int expandedPanelWidth: clampPanelWidth(root.requestedPanelWidth)

    function clampPanelWidth(width) {
        return Math.round(Math.max(root.panelMinimumWidth,
                                   Math.min(width, root.maximumPanelWidth)))
    }

    // Sets the drag-resized width of the shown page.
    function setPanelWidth(width) {
        if (root._lutWidth) {
            if (root._hostKeepsWidths)
                root.host.editorLutPanelWidth = width
            else
                root._localLutPanelWidth = width
        } else if (root._hostKeepsWidths) {
            root.host.editorToolPanelWidth = width
        } else {
            root._localToolPanelWidth = width
        }
    }

    // An edge drag past the minimum: closes the page and the card area. The fold keeps
    // the shown content (syncShownContent), so the width stays that of the page.
    function foldPanel() {
        root._foldedPage = isPanelPage(activePage) ? activePage : ""
        root._foldedInspect = root.inspectShown
        if (editorSession)
            editorSession.editorToolPanelPage = ""
        if (root.inspectCards)
            root.inspectCards.areaVisible = false
    }

    // The same drag back out: opens what foldPanel closed.
    function openFoldedPanel() {
        if (root._foldedPage.length > 0 && editorSession)
            editorSession.editorToolPanelPage = root._foldedPage
        if (root._foldedInspect && root.inspectCards)
            root.inspectCards.areaVisible = true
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
        // height, and the page is as high as the column (#1401), so at the bottom it
        // fills the panel. Only the wheel and touch scroll the column, so a drag in a
        // card or a page keeps its own meaning; a page list scrolls first.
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

            readonly property real scrollLeft: Math.max(0, contentHeight - height - contentY)

            function scrollToBottom() {
                scrollToBottomAnimation.stop()
                scrollToBottomAnimation.to = Math.max(0, contentHeight - height)
                scrollToBottomAnimation.start()
            }

            NumberAnimation {
                id: scrollToBottomAnimation
                target: panelScroll
                property: "contentY"
                duration: appTheme.reduceMotion ? 0 : appTheme.motionFoldOpenMs
                easing.type: appTheme.motionEasing
            }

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
                dock: "rail"
                peer: root.inspectPeer
            }

            Rectangle {
                id: historyPanel
                objectName: "editorToolPanel"
                width: root.expandedPanelWidth
                y: inspectCardsArea.visible ? inspectCardsArea.height + root.panelGap : 0
                height: panelScroll.height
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

        // Scrolls the column down to the page (#1401). Shown while the cards and a page
        // are both open and more than editorInspectJumpHideDistance is left to scroll.
        Rectangle {
            id: jumpToPageButton
            objectName: "editorInspectJumpToPageButton"
            readonly property bool wanted: root._shownInspect && historyPanel.visible
                                           && panelScroll.scrollLeft
                                              > appTheme.editorInspectJumpHideDistance
            anchors.horizontalCenter: panelScroll.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: appTheme.spaceLg
            width: appTheme.editorInspectJumpButtonSize
            height: width
            radius: width / 2
            z: 1
            color: jumpToPageMouse.pressed ? appTheme.buttonPressedFillColor
                                           : jumpToPageMouse.containsMouse
                                             ? appTheme.buttonHoveredFillColor
                                             : appTheme.buttonIdleFillColor
            border.width: 1
            border.color: Qt.rgba(1, 1, 1, 0.16)
            opacity: wanted ? 1 : 0
            visible: opacity > 0
            enabled: wanted

            Behavior on opacity {
                enabled: !appTheme.reduceMotion
                NumberAnimation { duration: appTheme.motionFadeMs }
            }

            Accessible.role: Accessible.Button
            Accessible.name: qsTr("Scroll to Page")
            Accessible.onPressAction: panelScroll.scrollToBottom()

            ColorImage {
                anchors.centerIn: parent
                width: appTheme.iconOpticalSizeCompact
                height: width
                source: "qrc:/panel_icons/arrow-bar-to-down.svg"
                sourceSize.width: width
                sourceSize.height: height
                color: root.colText
            }

            MouseArea {
                id: jumpToPageMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: panelScroll.scrollToBottom()
            }

            ToolTip.text: qsTr("Scroll to Page")
            ToolTip.visible: jumpToPageMouse.containsMouse
            ToolTip.delay: 400
        }
    }

    // Width edge on the panel's trailing edge, on every page (#1401). Dragging resizes
    // the panel live (the viewport reflows as it does during the fold); a drag past the
    // minimum folds the panel; a double click restores the default width.
    EditorPanelResizeHandle {
        id: panelResizeHandle
        objectName: "editorToolPanelResizeHandle"
        shown: root.panelExpanded && root.panelOpenProgress > 0.999
        x: historyPanelHost.x + historyPanelHost.width - width / 2
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        growDirection: 1
        panelWidth: root.expandedPanelWidth
        minimumWidth: root.panelMinimumWidth
        maximumWidth: root.maximumPanelWidth
        defaultWidth: root.panelDefaultWidth
        foldEnabled: root.editorSession !== null
        lineColor: root.colMuted
        lineInset: root.panelRadius
        onWidthRequested: function(width) { root.setPanelWidth(width) }
        onFoldRequested: root.foldPanel()
        onOpenRequested: root.openFoldedPanel()
    }

    Component {
        id: historyBodyComponent
        EditorHistoryTransactionsPanel {
            theme: root.theme
            editorSession: root.editorSession
            historyModel: root.historyModel
            blurSource: root.blurSource
            versionCheckoutEnabled: root.versionCheckoutEnabled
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
