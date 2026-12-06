import QtQuick
import QtQuick.Controls

// The readout row of the color probe (#1388), at the top of the filmstrip dock. Per sample: its
// badge (a ring for the live sample, the number of a pin), a swatch, and R, G, B as 0 to 255
// codes in the channel colors; a pin has a remove button. The row has a fixed height, so samples
// that come and go never resize the viewport. It carries no other text.
Item {
    id: root
    objectName: "editorColorProbeReadout"

    property var probe: null

    readonly property var samples: probe ? probe.samples : []
    readonly property int rowHeight: 28
    readonly property color badgeInk: appTheme.maskOverlayControlColor
    readonly property color badgeFill: appTheme.maskOverlayControlOutlineColor
    readonly property var channelColors: [appTheme.plotChannelRedColor,
                                          appTheme.plotChannelGreenColor,
                                          appTheme.plotChannelBlueColor]

    implicitHeight: rowHeight
    clip: true

    Row {
        id: sampleRow
        anchors.left: parent.left
        anchors.verticalCenter: parent.verticalCenter
        spacing: appTheme.spaceSm

        Repeater {
            model: root.samples

            delegate: Rectangle {
                id: sampleChip

                required property var modelData

                readonly property bool live: modelData.live === true
                readonly property bool valid: modelData.valid === true

                objectName: live ? "editorColorProbeLiveSample"
                                 : "editorColorProbePin" + modelData.number
                height: root.rowHeight - 4
                width: chipContent.implicitWidth + 2 * appTheme.spaceXs
                radius: appTheme.badgeRadius
                color: appTheme.cardSurfaceColor
                border.width: 1
                border.color: appTheme.cardBorderColor
                opacity: modelData.outside === true ? 0.5 : 1.0
                Accessible.role: Accessible.StaticText
                Accessible.name: live ? qsTr("Color sample under the pointer")
                                      : qsTr("Color sample %1").arg(modelData.number)
                Accessible.description: valid ? "R %1, G %2, B %3".arg(modelData.red)
                                                .arg(modelData.green).arg(modelData.blue)
                                              : ""

                Row {
                    id: chipContent
                    anchors.left: parent.left
                    anchors.leftMargin: appTheme.spaceXs
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: appTheme.spaceXs

                    // Badge: a ring for the live sample, the number of a pin.
                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: 16
                        height: 16
                        radius: width / 2
                        color: sampleChip.live ? "transparent" : root.badgeFill
                        border.width: 1.5
                        border.color: root.badgeInk

                        Text {
                            anchors.centerIn: parent
                            visible: !sampleChip.live
                            text: String(sampleChip.modelData.number)
                            color: root.badgeInk
                            font.family: appTheme.dataFontFamily
                            font.pixelSize: appTheme.fontSizeMicro
                            font.weight: Font.Bold
                        }
                    }

                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: 14
                        height: 14
                        radius: 3
                        color: sampleChip.valid ? sampleChip.modelData.color : "transparent"
                        border.width: 1
                        border.color: Qt.rgba(1, 1, 1, 0.25)
                    }

                    Repeater {
                        model: 3

                        Text {
                            required property int index
                            anchors.verticalCenter: parent.verticalCenter
                            width: codeMetrics.advanceWidth
                            horizontalAlignment: Text.AlignRight
                            text: !sampleChip.valid
                                  ? ""
                                  : String(index === 0 ? sampleChip.modelData.red
                                                       : index === 1 ? sampleChip.modelData.green
                                                                     : sampleChip.modelData.blue)
                            color: root.channelColors[index]
                            font: codeMetrics.font
                        }
                    }

                    Item {
                        visible: !sampleChip.live
                        width: appTheme.layerIconHitSize - 4
                        height: appTheme.layerIconHitSize - 4
                        anchors.verticalCenter: parent.verticalCenter

                        EditorLayerIconButton {
                            objectName: "editorColorProbeRemovePinButton"
                            anchors.fill: parent
                            iconSrc: "qrc:/panel_icons/close.svg"
                            actionName: qsTr("Remove Color Sample %1")
                                        .arg(sampleChip.modelData.number)
                            onClicked: {
                                if (root.probe)
                                    root.probe.removePin(sampleChip.modelData.number)
                            }
                        }
                    }
                }
            }
        }
    }

    TextMetrics {
        id: codeMetrics
        text: "255"
        font.family: appTheme.dataFontFamily
        font.pixelSize: appTheme.fontSizeCaption
        font.weight: Font.DemiBold
        font.features: { "tnum": 1 }
    }
}
