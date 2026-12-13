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
//
// The pins come from the list model of the probe and the live sample from its own entry, so a
// moving sample or a new value updates its marker in place; no marker is made again.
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
    readonly property font codeFont: codeMetrics.font
    readonly property real codeAdvance: codeMetrics.advanceWidth

    // One sample: `entry` is its map (EditorColorProbeModel::samples), `owner` this item.
    component SampleMarker: Item {
        id: marker

        required property var entry
        property Item owner: null

        readonly property bool live: entry !== undefined && entry.live === true
        readonly property point itemPoint: {
            const key = marker.owner ? marker.owner.viewKey : null
            return marker.owner && marker.owner.interaction && marker.entry
                    && marker.entry.u !== undefined
                    ? marker.owner.interaction.imageUvToItemPoint(marker.entry.u, marker.entry.v)
                    : Qt.point(-1, -1)
        }
        readonly property bool onScreen: owner !== null && itemPoint.x >= 0 && itemPoint.y >= 0
                                         && itemPoint.x <= owner.width
                                         && itemPoint.y <= owner.height
        // The values of the photo slot shown at the marker.
        readonly property var values: {
            if (!entry || !owner)
                return ({})
            const slots = entry.slots
            const index = owner.slotAt(itemPoint)
            return slots && index < slots.length ? slots[index] : entry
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
            border.color: marker.owner
                          ? Qt.rgba(marker.owner.outlineColor.r, marker.owner.outlineColor.g,
                                    marker.owner.outlineColor.b, 0.6)
                          : "transparent"

            Rectangle {
                anchors.centerIn: parent
                width: 11
                height: 11
                radius: width / 2
                color: "transparent"
                border.width: 1.5
                border.color: marker.owner ? marker.owner.ringColor : "transparent"
            }
        }

        // Pin: the numbered badge.
        Rectangle {
            visible: !marker.live
            anchors.centerIn: parent
            width: 16
            height: 16
            radius: width / 2
            color: marker.owner ? marker.owner.outlineColor : "transparent"
            border.width: 1.5
            border.color: marker.owner ? marker.owner.ringColor : "transparent"
            opacity: marker.values.outside ? 0.45 : 1.0
            Accessible.role: Accessible.Graphic
            Accessible.name: qsTr("Color sample %1").arg(marker.entry ? marker.entry.number : 0)

            Text {
                anchors.centerIn: parent
                text: marker.entry ? String(marker.entry.number) : ""
                color: marker.owner ? marker.owner.ringColor : "transparent"
                font.family: appTheme.dataFontFamily
                font.pixelSize: appTheme.fontSizeMicro
                font.weight: Font.Bold
            }

            TapHandler {
                enabled: !marker.live
                acceptedButtons: Qt.RightButton
                onTapped: {
                    if (marker.owner && marker.owner.probe && marker.entry)
                        marker.owner.probe.removePin(marker.entry.number)
                }
            }
        }

        // Live sample: the chip next to the ring, kept inside the layer.
        Rectangle {
            id: chip
            visible: marker.live && marker.values.valid === true
            readonly property real gap: 12
            x: marker.owner && marker.itemPoint.x + gap + width > marker.owner.width
               ? -gap - width : gap
            y: marker.owner && marker.itemPoint.y + gap + height > marker.owner.height
               ? -gap - height : gap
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
                    color: marker.values.color !== undefined ? marker.values.color
                                                             : "transparent"
                    border.width: 1
                    border.color: Qt.rgba(1, 1, 1, 0.25)
                }

                Repeater {
                    model: 3

                    Text {
                        required property int index
                        anchors.verticalCenter: parent.verticalCenter
                        width: marker.owner ? marker.owner.codeAdvance : 0
                        horizontalAlignment: Text.AlignRight
                        text: String(index === 0 ? marker.values.red
                                                 : index === 1 ? marker.values.green
                                                               : marker.values.blue)
                        color: marker.owner ? marker.owner.channelColors[index] : "transparent"
                        font: marker.owner ? marker.owner.codeFont : Qt.font({})
                    }
                }
            }
        }
    }

    Repeater {
        model: root.probe ? root.probe.pins : null

        delegate: SampleMarker {
            owner: root
        }
    }

    SampleMarker {
        owner: root
        entry: root.probe ? root.probe.liveSample : ({})
        visible: onScreen && root.probe !== null && root.probe.hasLiveSample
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
