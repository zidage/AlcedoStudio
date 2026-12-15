import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Alcedo.Main 1.0

// Detail page of the adjustment stack (#1490; DESIGN.md "Detail page"), after Look. The view at
// the top shows the edited photograph at 100 % or 200 % (EditorDetailView); the switch in its
// corner sets the magnification. The view stays in place: only the Clarity and Sharpen controls
// below it scroll. The grip under the view sets its height, from kMinViewHeight to a square; the
// inspector keeps the height and the magnification across images and restarts. The view renders
// only while this page is open and the stack is expanded.
//
// Below it, Clarity and Sharpen of the selected Color Grade (#1495), the same EditorDetailControls
// as the DRT/Post finish of the Post Processing page. Another node kind has no grade values: the
// controls are off and show their defaults. Neither a slider edit nor a node change moves the
// region of the view.
Item {
    id: root
    objectName: "editorAdjustmentPanel_detail"

    property var theme: null
    property var editorSession: null
    // EditorNodeController: the selected node, its kind, and its name.
    property var nodeController: null
    property bool controlsEnabled: true
    // The page is the shown page of an expanded stack.
    property bool panelActive: false

    readonly property var detailInspector: root.editorSession ? root.editorSession.detailInspector
                                                              : null
    readonly property bool gradeSelected: !!root.nodeController
                                          && String(root.nodeController.selectedNodeKind || "")
                                             === "colorGrade"

    readonly property color colText: theme ? theme.colText : appTheme.textColor
    readonly property color colMuted: theme ? theme.colTextMuted : appTheme.textMutedColor
    readonly property color colCardSurface: theme ? theme.colCardSurface : appTheme.cardSurfaceColor
    readonly property color colCardBorder: theme ? theme.colCardBorder : appTheme.cardBorderColor
    readonly property color colHover: theme ? theme.colHover : appTheme.hoverColor
    readonly property color colAccent: theme ? theme.colAccentPrimary : appTheme.accentColor

    // The height range of the view. The controls keep at least kMinControlsHeight below it.
    readonly property real kMinViewHeight: 96
    readonly property real kMinControlsHeight: 120
    readonly property real maxViewHeight: Math.max(
        root.kMinViewHeight,
        Math.min(viewArea.width,
                 root.height - titleLabel.height - viewGrip.height - root.kMinControlsHeight
                 - 3 * detailColumn.spacing))
    // A stored height of 0 is the first open: a square, as large as the page allows.
    readonly property real storedViewHeight: root.detailInspector ? root.detailInspector.viewHeight
                                                                  : 0
    readonly property real viewHeight: Math.max(
        root.kMinViewHeight,
        Math.min(root.maxViewHeight,
                 root.storedViewHeight > 0 ? root.storedViewHeight : root.maxViewHeight))

    /// Load the values of the selected grade. Loading never submits.
    function loadFromSnapshot(snapshot) {
        if (root.gradeSelected)
            gradeDetailControls.loadFromSnapshot(snapshot)
        else
            gradeDetailControls.showDefaults()
    }

    onGradeSelectedChanged: root.loadFromSnapshot(root.editorSession
                                                  ? root.editorSession.adjustmentSnapshot
                                                  : null)
    Component.onCompleted: root.loadFromSnapshot(root.editorSession
                                                 ? root.editorSession.adjustmentSnapshot
                                                 : null)

    ColumnLayout {
        id: detailColumn
        anchors.fill: parent
        spacing: appTheme.spaceSm

        Label {
            id: titleLabel
            Layout.fillWidth: true
            text: qsTr("Detail")
            color: root.colText
            font.pixelSize: appTheme.fontSizeTitle
            font.weight: appTheme.fontWeightHeading
        }

        Item {
            id: viewArea
            objectName: "editorDetailViewArea"
            Layout.fillWidth: true
            Layout.preferredHeight: root.viewHeight

            // The view and its viewport exist only while they are on screen: unloading
            // releases the presentation target and its frames. The inspector keeps the region.
            Loader {
                id: detailViewLoader
                objectName: "editorDetailViewLoader"
                anchors.fill: parent
                active: root.panelActive
                source: "EditorDetailView.qml"
                // The view binds its viewport when the session arrives here, after creation.
                onLoaded: {
                    item.theme = Qt.binding(function () { return root.theme })
                    item.editorSession = Qt.binding(function () { return root.editorSession })
                    item.shown = true
                }
            }

            SegmentedCardSwitcher {
                id: magnificationSwitch
                objectName: "editorDetailMagnificationSwitch"
                anchors.top: parent.top
                anchors.right: parent.right
                anchors.margins: appTheme.spaceSm
                width: 96
                segmentHeight: appTheme.spaceLg
                trackInset: 2
                titlePixelSize: appTheme.fontSizeMicro
                enabled: root.controlsEnabled && !!root.detailInspector
                trackColor: root.theme ? root.theme.colBgBase : appTheme.bgBaseColor
                trackBorderColor: root.colCardBorder
                textColor: root.colText
                hoverColor: root.colHover
                currentValue: root.detailInspector ? String(root.detailInspector.magnification)
                                                   : "1"
                entries: [
                    { value: "1", label: qsTr("100%") },
                    { value: "2", label: qsTr("200%") }
                ]
                onSelected: function (index, value) {
                    if (root.detailInspector)
                        root.detailInspector.magnification = Number(value)
                }
            }
        }

        // Drag to set the height of the view.
        Item {
            id: viewGrip
            objectName: "editorDetailViewGrip"
            Layout.fillWidth: true
            Layout.topMargin: -appTheme.spaceXs
            Layout.bottomMargin: -appTheme.spaceXs
            implicitHeight: appTheme.spaceSm

            Rectangle {
                anchors.centerIn: parent
                width: 28
                height: 3
                radius: 1.5
                color: gripInput.pressed || gripInput.containsMouse ? root.colMuted
                                                                    : root.colCardBorder
            }

            MouseArea {
                id: gripInput
                anchors.fill: parent
                hoverEnabled: true
                preventStealing: true
                cursorShape: Qt.SizeVerCursor
                property real startY: 0
                property real startHeight: 0

                onPressed: function (mouse) {
                    startY = mapToItem(root, mouse.x, mouse.y).y
                    startHeight = root.viewHeight
                }
                onPositionChanged: function (mouse) {
                    if (!pressed || !root.detailInspector)
                        return
                    const y = mapToItem(root, mouse.x, mouse.y).y
                    root.detailInspector.viewHeight = Math.round(Math.max(
                        root.kMinViewHeight,
                        Math.min(root.maxViewHeight, startHeight + y - startY)))
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 1
            color: root.colCardBorder
        }

        Flickable {
            id: detailScroll
            objectName: "editorDetailPanelScroll"
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: width
            contentHeight: gradeDetailControls.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            flickableDirection: Flickable.VerticalFlick
            pressDelay: 0

            property int inputLockCount: 0
            function beginInputLock() {
                if (inputLockCount === 0)
                    interactive = false
                inputLockCount += 1
            }
            function endInputLock() {
                if (inputLockCount > 0)
                    inputLockCount -= 1
                if (inputLockCount <= 0) {
                    inputLockCount = 0
                    interactive = true
                }
            }

            WheelHandler {
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                grabPermissions: PointerHandler.CanTakeOverFromItems
                                 | PointerHandler.CanTakeOverFromHandlersOfDifferentType
                                 | PointerHandler.ApprovesTakeOverByAnything
                onWheel: function (event) {
                    var step = event.pixelDelta.y !== 0
                               ? event.pixelDelta.y
                               : event.angleDelta.y / 120 * 48
                    var maxY = Math.max(0, detailScroll.contentHeight - detailScroll.height)
                    detailScroll.contentY = Math.max(0, Math.min(maxY, detailScroll.contentY - step))
                    event.accepted = true
                }
            }

            // Clarity and Sharpen of the selected Color Grade, under its mask and mix.
            EditorDetailControls {
                id: gradeDetailControls
                objectName: "gradeDetailControls"
                width: detailScroll.width
                scope: "grade"
                editorSession: root.editorSession
                controlsEnabled: root.controlsEnabled && root.gradeSelected
                targetName: root.gradeSelected
                            ? String(root.nodeController.selectedNodeName || "")
                            : qsTr("No Color Grade")
                flickable: detailScroll
                textColor: root.colText
                mutedColor: root.colMuted
                surfaceColor: root.colCardSurface
                borderColor: root.colCardBorder
                hoverColor: root.colHover
                accentColor: root.colAccent
            }
        }
    }
}
