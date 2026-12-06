import QtQuick
import QtQuick.Controls

// The markers of the color probe on the viewport (#1388). The live sample draws a ring and, next
// to it, a chip with its swatch and its R, G, B codes; a pin draws its numbered badge. A pin
// outside the frame of the scopes is dimmed. A right click on a pin badge removes the pin. The
// layer has the size and scale of the viewport item; positions come from the interaction
// controller, so the markers follow zoom and pan.
//
// During a comparison the markers show the values of a photo slot: the layer of each half of a
// side-by-side view shows its side (`slot`); with a divider, a point past the divider shows
// `dividerSlot`.
Item {
    id: root

    property var probe: null
    property var interaction: null
    // The photo slot whose values the markers show: 0 (the editor, or side A) or 1 (side B).
    property int slot: 0
    // A divider splits the layer (a comparison in divider mode): past it, `dividerSlot` shows.
    property bool divided: false
    // True when the divider splits top and bottom; its position is a fraction of the extent.
    property bool dividerVertical: false
    property real dividerPosition: 0.5
    property int dividerSlot: 1

    // The photo slot shown at item point @p point.
    function slotAt(point) {
        if (!divided)
            return slot
        const fraction = dividerVertical ? point.y / Math.max(1, height)
                                         : point.x / Math.max(1, width)
        return fraction >= dividerPosition ? dividerSlot : slot
    }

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
            // The values of the photo slot shown at the marker.
            readonly property var values: {
                const slots = modelData.slots
                const index = root.slotAt(itemPoint)
                return slots && index < slots.length ? slots[index] : modelData
            }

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
                opacity: marker.values.outside ? 0.45 : 1.0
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
                visible: marker.live && marker.values.valid === true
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
                        color: marker.values.color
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
                            text: String(index === 0 ? marker.values.red
                                                     : index === 1 ? marker.values.green
                                                                   : marker.values.blue)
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
