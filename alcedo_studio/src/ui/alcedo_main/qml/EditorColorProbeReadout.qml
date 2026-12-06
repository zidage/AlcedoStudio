import QtQuick
import QtQuick.Controls

// The readout row of the color probe (#1388), at the top of the filmstrip dock. Per sample: its
// badge (a ring for the live sample, the number of a pin), a swatch, and R, G, B as 0 to 255
// codes in the channel colors; a pin has a remove button. During a comparison each sample shows
// side A and side B, each after its side name. The row has a fixed height, so samples that come
// and go never resize the viewport. It carries no other text.
Item {
    id: root
    objectName: "editorColorProbeReadout"

    property var probe: null

    readonly property var samples: probe ? probe.samples : []
    // During a comparison the samples show photo slot 0 (side A) and photo slot 1 (side B).
    readonly property bool comparison: probe ? probe.comparisonActive === true : false
    readonly property var sideNames: [qsTr("A"), qsTr("B")]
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
                // The values of each photo slot shown: slot 0, and slot 1 during a comparison.
                readonly property var slotValues: {
                    const values = modelData.slots || [modelData]
                    return root.comparison ? values : values.slice(0, 1)
                }
                readonly property bool allOutside: slotValues.every(value => value.outside === true)

                function describe(value) {
                    return value.valid === true
                            ? "R %1, G %2, B %3".arg(value.red).arg(value.green).arg(value.blue)
                            : ""
                }

                objectName: live ? "editorColorProbeLiveSample"
                                 : "editorColorProbePin" + modelData.number
                height: root.rowHeight - 4
                width: chipContent.implicitWidth + 2 * appTheme.spaceXs
                radius: appTheme.badgeRadius
                color: appTheme.cardSurfaceColor
                border.width: 1
                border.color: appTheme.cardBorderColor
                opacity: allOutside ? 0.5 : 1.0
                Accessible.role: Accessible.StaticText
                Accessible.name: live ? qsTr("Color sample under the pointer")
                                      : qsTr("Color sample %1").arg(modelData.number)
                Accessible.description: {
                    if (!root.comparison)
                        return describe(slotValues[0])
                    const parts = []
                    for (let i = 0; i < slotValues.length; ++i) {
                        const text = describe(slotValues[i])
                        if (text.length > 0)
                            parts.push(root.sideNames[i] + ": " + text)
                    }
                    return parts.join("; ")
                }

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

                    // Per photo slot shown: the side name during a comparison, the swatch, and
                    // the codes. A side whose point is outside its frame is dimmed.
                    Repeater {
                        model: sampleChip.slotValues

                        Row {
                            id: slotRow

                            required property var modelData
                            required property int index

                            readonly property bool valid: modelData.valid === true

                            anchors.verticalCenter: parent.verticalCenter
                            spacing: appTheme.spaceXs
                            opacity: modelData.outside === true && !sampleChip.allOutside
                                     ? 0.5 : 1.0

                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                visible: root.comparison
                                leftPadding: slotRow.index > 0 ? appTheme.spaceXs : 0
                                text: root.sideNames[slotRow.index]
                                color: appTheme.textMutedColor
                                font.family: appTheme.uiFontFamily
                                font.pixelSize: appTheme.fontSizeMicro
                                font.weight: appTheme.fontWeightStrong
                            }

                            Rectangle {
                                anchors.verticalCenter: parent.verticalCenter
                                width: 14
                                height: 14
                                radius: 3
                                color: slotRow.valid ? slotRow.modelData.color : "transparent"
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
                                    text: !slotRow.valid
                                          ? ""
                                          : String(index === 0 ? slotRow.modelData.red
                                                               : index === 1 ? slotRow.modelData.green
                                                                             : slotRow.modelData.blue)
                                    color: root.channelColors[index]
                                    font: codeMetrics.font
                                }
                            }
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
