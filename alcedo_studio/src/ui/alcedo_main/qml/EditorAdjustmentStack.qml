import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Alcedo.Main 1.0

// Right-side editor tools: up to two docked Inspect cards (#1588), selected-node
// name header, a stable adjustment navbar, and stacked panel bodies. The scopes
// are Inspect cards of the left panel (EditorInspectCards, #1379), and the user
// can drag them to the top of this one; the EXIF is in the left photo strip (#1399).
// The navbar does not hide pages when the selected node changes. Color Grade,
// Develop, and geometry writes still require the owning node. Post Processing
// (Diffusion, Clarity, Sharpen, Film Grain, Halation) always writes the document DRT node; the
// Clarity and Sharpen of the Detail page write the selected Color Grade.
//
// Surfaces use opaque named theme colors. The outer shell always uses the
// shared card surface so the right column matches History/Versions, the
// viewport placeholder, and the filmstrip. Disabled state mutes text/icons
// and disables controls — it does not recolor the shell to a second panel tone.
//
// Snapshot loading: stack fans out on AdjustmentSnapshotChanged / session bind.
// Child panels still bootstrap once on construction so first-frame projection
// works if session is assigned before StackLayout children exist.
Item {
    id: root
    objectName: "editorAdjustmentStack"

    property var theme: null
    property var editorSession: null
    property var interaction: null
    property var nodeController: null
    // EditorComparisonController; its Compare page is in the nav only while a comparison is open.
    property var comparison: null
    // The Inspect cards of the left panel (#1588): a card dragged there from the top of this
    // panel goes back, and one of them docks here.
    property Item inspectPeer: null
    readonly property Item dockedCardsItem: dockedCards
    // The application host (Main.qml): panels open dialogs through it.
    property var host: null
    // EditorAiDenoiseControl of the application (AI Denoise plan, DN7); null in panel tests.
    property var aiDenoise: null
    property bool controlsEnabled: true

    // ── Opaque semantic colors (no alpha derivations) ─────────────────────
    readonly property color colCardSurface: theme ? theme.colCardSurface : "#161719"
    readonly property color colCardBorder: theme ? theme.colCardBorder : Qt.rgba(1, 1, 1, 0.08)
    readonly property color colText: theme ? theme.colText : "#F5F1EA"
    readonly property color colMuted: theme ? theme.colTextMuted : "#AAA59D"
    readonly property color colAccent: theme ? theme.colAccentPrimary : appTheme.accentColor
    readonly property color colBase: theme ? theme.colBgBase : "#161719"
    readonly property int panelRadius: theme ? theme.panelRadius : 12
    readonly property int controlRadius: theme ? theme.controlRadius : 10

    readonly property var maskCreation: editorSession ? editorSession.maskCreation : null
    readonly property var aiMaskTool: typeof appModules !== "undefined" && appModules
                                      ? appModules.aiMaskTool
                                      : null
    readonly property bool maskPanelAvailable: root.maskCreation
                                               && root.maskCreation.maskControlsActive
    readonly property string activePanel: editorSession
                                          ? String(editorSession.activeAdjustmentPanel || "tone")
                                          : "tone"
    readonly property bool comparisonActive: !!(root.comparison && root.comparison.active)

    // Pipeline order on page 0. Mask sits on page 1 of the nav and scrolls into
    // the track only while mask editing owns the panel (activeAdjustmentPanel is
    // "masks"); finishing the edit scrolls page 0 back. Compare sits on page 2 the
    // same way, only while a comparison is open.
    readonly property var navItems: [
        { key: "raw", icon: "qrc:/panel_icons/aperture.svg",
          label: qsTr("RAW Decode"), itemObjectName: "editorAdjustmentNav_raw" },
        { key: "geometry", icon: "qrc:/panel_icons/crop.svg",
          label: qsTr("Geometry"), itemObjectName: "editorAdjustmentNav_geometry" },
        { key: "tone", icon: "qrc:/panel_icons/adjustments.svg",
          label: qsTr("Tone"), itemObjectName: "editorAdjustmentNav_tone" },
        { key: "look", icon: "qrc:/panel_icons/palette.svg",
          label: qsTr("Look"), itemObjectName: "editorAdjustmentNav_look" },
        { key: "detail", icon: "qrc:/panel_icons/details.svg",
          label: qsTr("Detail"), itemObjectName: "editorAdjustmentNav_detail" },
        { key: "lut", icon: "qrc:/panel_icons/box.svg",
          label: qsTr("LUT"), itemObjectName: "editorAdjustmentNav_lut" },
        { key: "display", icon: "qrc:/panel_icons/polaroid.svg",
          label: qsTr("Display Transform"),
          itemObjectName: "editorAdjustmentNav_display" },
        { key: "post", icon: "qrc:/panel_icons/sparkle.svg",
          label: qsTr("Post Processing"), itemObjectName: "editorAdjustmentNav_post" },
        { key: "masks", icon: "qrc:/panel_icons/mask.svg",
          label: qsTr("Mask"), itemObjectName: "editorAdjustmentNav_masks",
          enabled: root.maskPanelAvailable, page: 1 },
        { key: "compare", icon: "qrc:/panel_icons/compare.svg",
          label: qsTr("Compare"), itemObjectName: "editorAdjustmentNav_compare",
          enabled: root.comparisonActive, page: 2 }
    ]

    // Drag-resized width (#1401): the host (Main.qml) keeps it so it outlasts the editor
    // Loader; the local value stands in without one (panel tests). The workspace's edge
    // handle sets it; preferredPanelWidth clamps it.
    readonly property bool _hostKeepsWidth: !!root.host
                                            && root.host.editorAdjustmentStackWidth !== undefined
    property real _localPanelWidth: appTheme.editorSidePanelWidth
    readonly property real requestedPanelWidth: root._hostKeepsWidth
                                                ? root.host.editorAdjustmentStackWidth
                                                : root._localPanelWidth
    readonly property int minimumPanelWidth: appTheme.editorSidePanelWidthMin
    // Widest the stack may be; the workspace keeps its viewport minimum.
    property real maximumPanelWidth: appTheme.editorSidePanelWidthMax
    readonly property int preferredPanelWidth: Math.round(
        Math.max(minimumPanelWidth, Math.min(requestedPanelWidth, maximumPanelWidth)))
    property bool expanded: true

    function setPanelWidth(width) {
        if (root._hostKeepsWidth)
            root.host.editorAdjustmentStackWidth = width
        else
            root._localPanelWidth = width
    }

    property real stackExpandProgress: 1
    property bool foldManualDrive: false
    property bool _motionArmed: false
    property int _foldDuration: appTheme.motionFoldOpenMs
    readonly property real stackWidth: preferredPanelWidth * stackExpandProgress
    readonly property bool foldAtRestExpanded: expanded && stackExpandProgress >= 0.999

    implicitWidth: stackWidth
    implicitHeight: 400
    Layout.preferredWidth: stackWidth
    Layout.minimumWidth: foldAtRestExpanded ? minimumPanelWidth : 0
    Layout.maximumWidth: preferredPanelWidth
    Layout.fillHeight: true
    opacity: stackExpandProgress
    enabled: expanded
    clip: true

    function driveFoldProgress(value) {
        foldManualDrive = true
        stackExpandProgress = Math.max(0, Math.min(1, value))
    }

    function endFoldDrive() {
        foldManualDrive = false
        stackExpandProgress = expanded ? 1 : 0
    }

    onExpandedChanged: {
        _foldDuration = expanded ? appTheme.motionFoldOpenMs : appTheme.motionFoldCloseMs
        if (!foldManualDrive)
            stackExpandProgress = expanded ? 1 : 0
    }

    Behavior on stackExpandProgress {
        enabled: root._motionArmed && !root.foldManualDrive
        NumberAnimation {
            duration: appTheme.reduceMotion ? 0 : root._foldDuration
            easing.type: appTheme.motionEasing
        }
    }

    property int lastAppliedRevision: -1

    function loadFromSnapshot(snapshot) {
        if (!editorSession)
            return
        if (snapshot === undefined || snapshot === null)
            return
        root.lastAppliedRevision += 1
        if (typeof tonePanel.loadFromSnapshot === "function")
            tonePanel.loadFromSnapshot(snapshot)
        if (typeof lookPanel.loadFromSnapshot === "function")
            lookPanel.loadFromSnapshot(snapshot)
        if (typeof lutPanel.loadFromSnapshot === "function")
            lutPanel.loadFromSnapshot(snapshot)
        if (typeof displayPanel.loadFromSnapshot === "function")
            displayPanel.loadFromSnapshot(snapshot)
        if (typeof postPanel.loadFromSnapshot === "function")
            postPanel.loadFromSnapshot(snapshot)
        if (typeof geometryPanel.loadFromSnapshot === "function")
            geometryPanel.loadFromSnapshot(snapshot)
        if (typeof rawPanel.loadFromSnapshot === "function")
            rawPanel.loadFromSnapshot(snapshot)
        if (typeof masksPanel.loadFromSnapshot === "function")
            masksPanel.loadFromSnapshot(snapshot)
        if (typeof detailPanel.loadFromSnapshot === "function")
            detailPanel.loadFromSnapshot(snapshot)
    }

    function scheduleLoadFromSession() {
        if (!root.editorSession)
            return
        Qt.callLater(function () {
            if (root.editorSession)
                root.loadFromSnapshot(root.editorSession.adjustmentSnapshot)
        })
    }

    function selectPanel(panel) {
        if (!editorSession)
            return
        if (panel === "masks" && !root.maskPanelAvailable)
            return
        if (panel === "compare" && !root.comparisonActive)
            return
        editorSession.activeAdjustmentPanel = panel
    }

    function confirmMaskEditAndReturn() {
        if (!root.maskCreation || !root.maskCreation.maskControlsActive)
            return false
        root.maskCreation.finishBody()
        return true
    }

    function returnFromGeometryToTone() {
        if (root.activePanel !== "geometry")
            return false
        if (typeof geometryPanel.returnToTone === "function") {
            geometryPanel.returnToTone()
            return true
        }
        return false
    }

    function panelTitle(key) {
        switch (key) {
        case "look": return qsTr("Look")
        case "detail": return qsTr("Detail")
        case "lut": return qsTr("LUT")
        case "display": return qsTr("Display Transform")
        case "post": return qsTr("Post Processing")
        case "geometry": return qsTr("Geometry")
        case "raw": return qsTr("RAW Decode")
        case "masks": return qsTr("Mask")
        case "compare": return qsTr("Compare")
        default: return qsTr("Tone")
        }
    }

    function panelEmptyHint(key) {
        if (!root.controlsEnabled) {
            return qsTr("Select an image to enable adjustments")
        }
        return qsTr("No adjustments yet")
    }

    Rectangle {
        id: panelShell
        objectName: "editorRightPanelSlot"
        anchors.fill: parent
        radius: root.panelRadius
        color: root.colCardSurface
        border.width: 1
        border.color: root.colCardBorder
        clip: true

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: appTheme.spaceMd
            spacing: appTheme.spaceMd

            // Up to two Inspect cards docked at the top of the panel (#1588). They follow the
            // panel width and compute while the panel is unfolded; with no card the area is
            // gone, except for its drop slot while a card of the left panel is dragged.
            EditorInspectCards {
                id: dockedCards
                objectName: "editorDockedInspectCards"
                Layout.fillWidth: true
                Layout.preferredHeight: implicitHeight
                visible: dockedCards.dockCount > 0 || dockedCards.dropSlotShown
                theme: root.theme
                editorSession: root.editorSession
                viewInteraction: root.interaction
                comparison: root.comparison
                shown: root.stackExpandProgress > 0.001
                dock: "adjustments"
                peer: root.inspectPeer
            }

            EditorAdjustmentHeader {
                id: adjustmentHeader
                Layout.fillWidth: true
                theme: root.theme
                nodeName: root.nodeController
                          ? String(root.nodeController.selectedNodeName || "")
                          : ""
                maskCreation: root.editorSession ? root.editorSession.maskCreation : null
                aiMaskTool: root.aiMaskTool
                selectedNodeKind: root.nodeController
                                  ? String(root.nodeController.selectedNodeKind || "")
                                  : ""
                selectedNodeLocked: root.nodeController
                                    ? root.nodeController.selectedNodeDeletionProtected === true
                                    : false
                nodeController: root.nodeController
                editorBehavior: typeof appModules !== "undefined" && appModules
                                ? appModules.editorBehavior
                                : null
                controlsEnabled: root.controlsEnabled
            }

            SlidingIconNav {
                id: adjustmentNav
                objectName: "editorAdjustmentNav"
                Layout.fillWidth: true
                currentKey: root.activePanel
                // Image adjustments are disabled while comparing; the nav still reaches the
                // Compare page and shows the other pages read-only.
                controlsEnabled: root.controlsEnabled || root.comparisonActive
                trackColor: root.colBase
                trackBorderColor: root.colCardBorder
                idleIconColor: root.colMuted
                thumbObjectName: "editorAdjustmentNavThumb"
                // The column width: the eight pages of page 0 fit at the narrowest stack.
                fitWidth: parent.width
                items: root.navItems
                onActivated: key => root.selectPanel(key)
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                StackLayout {
                    id: panelStack
                    objectName: "editorAdjustmentPanelStack"
                    anchors.fill: parent
                    // The AI Mask edit shows its panel in the lower part of the Mask page (#564).
                    currentIndex: {
                        if (root.aiMaskTool && root.aiMaskTool.active)
                            return 7
                        switch (root.activePanel) {
                        case "look": return 1
                        case "lut": return 2
                        case "display": return 3
                        case "post": return 4
                        case "geometry": return 5
                        case "raw": return 6
                        case "masks": return 7
                        case "compare": return 8
                        case "detail": return 9
                        default: return 0
                        }
                    }

                    EditorTonePanel {
                        id: tonePanel
                        objectName: "editorAdjustmentPanel_tone"
                        theme: root.theme
                        editorSession: root.editorSession
                        controlsEnabled: root.controlsEnabled
                    }

                    EditorLookPanel {
                        id: lookPanel
                        objectName: "editorAdjustmentPanel_look"
                        theme: root.theme
                        editorSession: root.editorSession
                        controlsEnabled: root.controlsEnabled
                    }

                    // Strength and association only; choosing a LUT is the Editor rail's
                    // LUT browser page (LUT library plan L6A).
                    EditorLutControlPanel {
                        id: lutPanel
                        objectName: "editorAdjustmentPanel_lut"
                        theme: root.theme
                        editorSession: root.editorSession
                        controlsEnabled: root.controlsEnabled
                    }

                    EditorDisplayTransformPanel {
                        id: displayPanel
                        objectName: "editorAdjustmentPanel_display"
                        theme: root.theme
                        editorSession: root.editorSession
                        editorBehavior: typeof appModules !== "undefined" && appModules
                                        ? appModules.editorBehavior
                                        : null
                        controlsEnabled: root.controlsEnabled
                    }

                    EditorPostProcessPanel {
                        id: postPanel
                        objectName: "editorAdjustmentPanel_post"
                        theme: root.theme
                        editorSession: root.editorSession
                        controlsEnabled: root.controlsEnabled
                    }

                    EditorGeometryPanel {
                        id: geometryPanel
                        objectName: "editorAdjustmentPanel_geometry"
                        theme: root.theme
                        editorSession: root.editorSession
                        interaction: root.interaction
                        controlsEnabled: root.controlsEnabled
                        panelActive: root.activePanel === "geometry"
                    }

                    EditorRawDecodePanel {
                        id: rawPanel
                        objectName: "editorAdjustmentPanel_raw"
                        theme: root.theme
                        editorSession: root.editorSession
                        aiDenoise: root.aiDenoise
                        host: root.host
                        controlsEnabled: root.controlsEnabled
                    }

                    EditorMasksContextPanel {
                        id: masksPanel
                        objectName: "editorAdjustmentPanel_masks"
                        theme: root.theme
                        editorSession: root.editorSession
                        nodeController: root.nodeController
                        maskCreation: root.maskCreation
                        aiMaskTool: root.aiMaskTool
                        host: root.host
                        controlsEnabled: root.controlsEnabled && root.maskPanelAvailable
                    }

                    // Compare controls follow the comparison, not image-edit availability.
                    EditorComparisonPanel {
                        id: comparePanel
                        objectName: "editorAdjustmentPanel_compare"
                        sourceOptions: root.comparison ? root.comparison.sourceOptions : []
                        aSourceValue: root.comparison ? root.comparison.aSourceValue : ""
                        bSourceValue: root.comparison ? root.comparison.bSourceValue : ""
                        displayMode: root.comparison ? root.comparison.displayMode : "divider"
                        orientation: root.comparison ? root.comparison.orientation : "horizontal"
                        status: root.comparison ? root.comparison.status : "idle"
                        errorText: root.comparison ? root.comparison.errorText : ""
                        onASourceRequested: value => root.comparison.selectASource(value)
                        onBSourceRequested: value => root.comparison.selectBSource(value)
                        onDisplayModeRequested: value => root.comparison.setDisplayMode(value)
                        onOrientationRequested: value => root.comparison.setOrientation(value)
                        onSwapRequested: root.comparison.swap()
                        onRetryRequested: root.comparison.retry()
                        onCloseRequested: root.comparison.close()
                    }

                    // The edited photo at 100 % or 200 % (#1490); it renders only while this page shows.
                    EditorDetailPanel {
                        id: detailPanel
                        objectName: "editorAdjustmentPanel_detail"
                        theme: root.theme
                        editorSession: root.editorSession
                        nodeController: root.nodeController
                        controlsEnabled: root.controlsEnabled
                        panelActive: root.activePanel === "detail" && root.expanded
                    }
                }
            }
        }
    }

    Connections {
        target: root.editorSession
        function onAdjustmentSnapshotChanged() {
            root.loadFromSnapshot(root.editorSession ? root.editorSession.adjustmentSnapshot : null)
        }
    }
    onEditorSessionChanged: {
        root.lastAppliedRevision = -1
        root.scheduleLoadFromSession()
    }
    Component.onCompleted: {
        stackExpandProgress = expanded ? 1 : 0
        _motionArmed = true
        root.lastAppliedRevision = -1
        root.scheduleLoadFromSession()
    }
}
