import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Alcedo.Main 1.0

// Develop-owned White Balance. ColorTemp writes are rejected unless Develop is
// the selected node; this section lives on the RAW Decode page.
Item {
    id: root
    objectName: "editorWhiteBalanceSection"

    property var theme: null
    property var editorSession: null
    property var flickable: null
    property bool controlsEnabled: true

    readonly property color colText: theme ? theme.colText : appTheme.textColor
    readonly property color colMuted: theme ? theme.colTextMuted : appTheme.textMutedColor
    readonly property color colCardSurface: theme ? theme.colCardSurface : appTheme.cardSurfaceColor
    readonly property color colCardBorder: theme ? theme.colCardBorder : appTheme.cardBorderColor
    readonly property color colBase: theme ? theme.colBgBase : appTheme.bgBaseColor

    implicitHeight: section.implicitHeight
    implicitWidth: 200

    // The RAW white balance eyedropper (#1458). The section reports whether the tool can run:
    // shown (RAW Decode page, a RAW photograph), editable, and no comparison open. The
    // controller disarms the tool when that ends.
    readonly property var eyedropper: root.editorSession ? root.editorSession.eyedropper : null
    readonly property bool eyedropperArmed: !!(root.eyedropper
                                               && root.eyedropper.activeTool
                                                  === EditorEyedropperController.DevelopWhiteBalance)
    readonly property bool comparisonActive: !!(appModules.editorComparison
                                                && appModules.editorComparison.active)
    readonly property bool eyedropperAvailable: root.visible && root.controlsEnabled
                                                && colorTempModel.supported
                                                && !root.comparisonActive

    function syncEyedropperAvailable() {
        if (root.eyedropper)
            root.eyedropper.setToolAvailable(EditorEyedropperController.DevelopWhiteBalance,
                                             root.eyedropperAvailable)
    }

    onEyedropperChanged: syncEyedropperAvailable()
    onEyedropperAvailableChanged: syncEyedropperAvailable()
    Component.onCompleted: syncEyedropperAvailable()
    Component.onDestruction: {
        if (root.eyedropper)
            root.eyedropper.setToolAvailable(EditorEyedropperController.DevelopWhiteBalance, false)
    }

    // A click with the tool armed: Custom with the solved values, one history entry.
    Connections {
        target: root.eyedropper
        function onDevelopWhiteBalanceSolved(cct, tint) {
            colorTempModel.applyTemperatureAndTint(cct, tint)
        }
    }

    function loadFromSnapshot(snapshot) {
        if (!snapshot || snapshot.color_temp === undefined)
            return
        if (colorTempModel.dragActive)
            return
        colorTempModel.loadFromOperatorParams(snapshot.color_temp)
    }

    EditorColorTempModel {
        id: colorTempModel
        objectName: "rawColorTempModel"
        submitter: root.editorSession
        enabled: root.controlsEnabled
    }

    CollapsibleSection {
        id: section
        objectName: "editorAdjustmentGroupShell_raw_wb"
        width: parent.width
        title: qsTr("White Balance")
        expanded: true
        controlsEnabled: root.controlsEnabled
        surfaceColor: root.colCardSurface
        disabledSurfaceColor: root.colCardSurface
        borderColor: root.colCardBorder
        textColor: root.colText
        mutedColor: root.colMuted
        hoverColor: theme ? theme.colHover : appTheme.hoverColor
        accentColor: appTheme.editorSliderHandleColor
        bodyContentHeight: wbBody.implicitHeight + appTheme.spaceSm
        // Armed: the outline of the selected rail tools, no accent. A click does not fold the
        // section.
        headerActions: Component {
            IconActionButton {
                objectName: "rawWhiteBalanceEyedropperButton"
                compact: true
                iconSrc: "qrc:/panel_icons/eyedropper.svg"
                actionName: qsTr("White Balance Eyedropper")
                toolTipCommandId: "editor.whiteBalanceEyedropper"
                selected: root.eyedropperArmed
                selectedOutline: true
                enabled: root.eyedropperAvailable
                focusOnPointerPress: false
                onClicked: root.eyedropper.toggle(EditorEyedropperController.DevelopWhiteBalance)
            }
        }

        ColumnLayout {
            id: wbBody
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: appTheme.spaceXs
            spacing: appTheme.spaceSm

            RowLayout {
                Layout.fillWidth: true
                spacing: appTheme.spaceXs
                ModeChip {
                    label: qsTr("As Shot")
                    selected: colorTempModel.modeIndex === 0
                    chipEnabled: root.controlsEnabled && colorTempModel.supported
                    onActivated: colorTempModel.selectMode(0)
                }
                ModeChip {
                    label: qsTr("Custom")
                    selected: colorTempModel.modeIndex === 1
                    chipEnabled: root.controlsEnabled && colorTempModel.supported
                    onActivated: colorTempModel.selectMode(1)
                }
                Item { Layout.fillWidth: true }
                EditorInfoHint {
                    objectName: "rawWhiteBalanceInfoHint"
                    text: qsTr("RAW white balance sets the scene illuminant from the camera's own color data before the image enters the grading color space. As Shot uses the camera's recorded white balance. The Look page white balance is a separate creative adjustment applied after this one.")
                }
            }

            Text {
                visible: !colorTempModel.supported
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("White balance is unavailable for this image.")
                color: root.colMuted
                font.pixelSize: appTheme.fontSizeCaption
            }

            EditorWhiteBalanceSliders {
                Layout.fillWidth: true
                flickable: root.flickable
                slidersEnabled: root.controlsEnabled && colorTempModel.supported
                textColor: root.colText
                mutedColor: root.colMuted
                temperatureObjectName: "rawCctSlider"
                tintObjectName: "rawTintSlider"
                fieldKey: "color_temp"
                temperatureProperty: "kelvin"
                temperature: colorTempModel.cct
                temperatureSliderPos: colorTempModel.cctSliderPos
                tint: colorTempModel.tint
                temperatureDefault: colorTempModel.asShotCct
                tintDefault: colorTempModel.asShotTint
                onTemperatureDragBegin: colorTempModel.beginCctDrag()
                onTemperatureDragUpdate: function (pos) { colorTempModel.updateCctSliderDrag(pos) }
                onTemperatureDragFinish: colorTempModel.finishCctDrag()
                onTemperatureReset: colorTempModel.reset()
                onTintDragBegin: colorTempModel.beginTintDrag()
                onTintDragUpdate: function (value) { colorTempModel.updateTintDrag(value) }
                onTintDragFinish: colorTempModel.finishTintDrag()
                onTintReset: colorTempModel.reset()
            }
        }
    }

    component ModeChip: Rectangle {
        id: chip
        property string label: ""
        property bool selected: false
        property bool chipEnabled: true
        signal activated()

        implicitWidth: chipLabel.implicitWidth + 20
        implicitHeight: 26
        radius: appTheme.controlRadiusSmall
        color: selected ? appTheme.editorSliderHandleColor : root.colBase
        border.width: 1
        border.color: root.colCardBorder
        opacity: chipEnabled ? 1.0 : 0.45

        Text {
            id: chipLabel
            anchors.centerIn: parent
            text: chip.label
            color: chip.selected ? root.colBase : root.colText
            font.pixelSize: appTheme.fontSizeCaption
        }
        MouseArea {
            anchors.fill: parent
            enabled: chip.chipEnabled
            cursorShape: Qt.PointingHandCursor
            onClicked: chip.activated()
        }
    }
}
