import QtQuick
import QtQuick.Controls

// The markers of the color probe on the viewport (#1388). The live sample draws a ring and, next
// to it, a chip with its swatch and its R, G, B codes; a pin draws its numbered badge. A pin
// outside the frame of the scopes is dimmed. A right click on a pin badge removes the pin. The
// layer has the size and scale of the viewport item; positions come from the interaction
// controller, so the markers follow zoom and pan.
Item {
    id: root

    property var probe: null
    property var interaction: null

    readonly property var samples: probe ? probe.samples : []
    // Read by each marker position so it follows the view.
    readonly property var viewKey: interaction
                                   ? [interaction.zoom, interaction.panX, interaction.panY,
                                      interaction.viewportWidth, interaction.viewportHeight,
                                      interaction.renderReferenceWidth,
                                      interaction.renderReferenceHeight]
                                   : []
    readonly property color ringColor: appTheme.maskOverlayControlColor
    readonly property color outlineColor: appTheme.maskOverlayControlOutlineColor
    readonly property var channelColors: [appTheme.plotChannelRedColor,
                                          appTheme.plotChannelGreenColor,
                                          appTheme.plotChannelBlueColor]

    Repeater {
        model: root.samples

        delegate: Item {
            id: marker

            required property var modelData

            readonly property bool live: modelData.live === true
            readonly property point itemPoint: {
                const key = root.viewKey
                return root.interaction
                        ? root.interaction.imageUvToItemPoint(modelData.u, modelData.v)
                        : Qt.point(-1, -1)
            }
            readonly property bool onScreen: itemPoint.x >= 0 && itemPoint.y >= 0
                                             && itemPoint.x <= root.width
                                             && itemPoint.y <= root.height

            x: itemPoint.x
            y: itemPoint.y
            width: 0
            height: 0
            visible: onScreen
            z: live ? 2 : 1

            // Live sample: a ring with a dark outline.
            Rectangle {
                visible: marker.live
                anchors.centerIn: parent
                width: 13
                height: 13
                radius: width / 2
                color: "transparent"
                border.width: 3
                border.color: Qt.rgba(root.outlineColor.r, root.outlineColor.g,
                                      root.outlineColor.b, 0.6)

                Rectangle {
                    anchors.centerIn: parent
                    width: 11
                    height: 11
                    radius: width / 2
                    color: "transparent"
                    border.width: 1.5
                    border.color: root.ringColor
                }
            }

            // Pin: the numbered badge.
            Rectangle {
                id: pinBadge
                visible: !marker.live
                anchors.centerIn: parent
                width: 16
                height: 16
                radius: width / 2
                color: root.outlineColor
                border.width: 1.5
                border.color: root.ringColor
                opacity: marker.modelData.outside ? 0.45 : 1.0
                Accessible.role: Accessible.Graphic
                Accessible.name: qsTr("Color sample %1").arg(marker.modelData.number)

                Text {
                    anchors.centerIn: parent
                    text: String(marker.modelData.number)
                    color: root.ringColor
                    font.family: appTheme.dataFontFamily
                    font.pixelSize: appTheme.fontSizeMicro
                    font.weight: Font.Bold
                }

                TapHandler {
                    enabled: !marker.live
                    acceptedButtons: Qt.RightButton
                    onTapped: {
                        if (root.probe)
                            root.probe.removePin(marker.modelData.number)
                    }
                }
            }

            // Live sample: the chip next to the ring, kept inside the layer.
            Rectangle {
                id: chip
                visible: marker.live && marker.modelData.valid === true
                readonly property real gap: 12
                x: marker.itemPoint.x + gap + width > root.width ? -gap - width : gap
                y: marker.itemPoint.y + gap + height > root.height ? -gap - height : gap
                width: chipRow.implicitWidth + 2 * appTheme.spaceXs + 2
                height: 20
                radius: appTheme.badgeRadius
                color: Qt.rgba(appTheme.cardSurfaceColor.r, appTheme.cardSurfaceColor.g,
                               appTheme.cardSurfaceColor.b, 0.92)
                border.width: 1
                border.color: appTheme.cardBorderColor

                Row {
                    id: chipRow
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.leftMargin: appTheme.spaceXs + 1
                    spacing: appTheme.spaceXs

                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: 10
                        height: 10
                        radius: 2
                        color: marker.modelData.color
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
                            text: String(index === 0 ? marker.modelData.red
                                                     : index === 1 ? marker.modelData.green
                                                                   : marker.modelData.blue)
                            color: root.channelColors[index]
                            font: codeMetrics.font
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
