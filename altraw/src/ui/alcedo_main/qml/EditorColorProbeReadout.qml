import QtQuick
import QtQuick.Controls

// The readout row of the color probe (#1388), at the top of the filmstrip dock. Per sample: its
// badge (a ring for the live sample, the number of a pin), a swatch, and R, G, B as 0 to 255
// codes in the channel colors; a pin has a remove button. During a comparison each sample shows
// side A and side B, each after its side name. The row has a fixed height, so samples that come
// and go never resize the viewport. At the right end a legend shows the shortcuts of the probe
// as key caps (#1404); while the probe is off the row stays, with only the key that turns it on.
//
// The pins come from the list model of the probe and the live sample from its own entry, so a
// new value updates its chip in place; no chip is made again.
Item {
    id: root
    objectName: "editorColorProbeReadout"

    property var probe: null

    // During a comparison the samples show photo slot 0 (side A) and photo slot 1 (side B).
    readonly property bool comparison: probe ? probe.comparisonActive === true : false
    // Off (#1404): no samples; the legend shows only the key that turns the probe on.
    readonly property bool probeEnabled: probe ? probe.enabled === true : false
    readonly property var sideNames: [qsTr("A"), qsTr("B")]
    readonly property int rowHeight: 28
    readonly property color badgeInk: appTheme.maskOverlayControlColor
    readonly property color badgeFill: appTheme.maskOverlayControlOutlineColor
    readonly property var channelColors: [appTheme.plotChannelRedColor,
                                          appTheme.plotChannelGreenColor,
                                          appTheme.plotChannelBlueColor]
    readonly property font codeFont: codeMetrics.font
    readonly property real codeAdvance: codeMetrics.advanceWidth

    implicitHeight: rowHeight
    clip: true

    // One sample: `entry` is its map (EditorColorProbeModel::samples), `readout` this item.
    component SampleChip: Rectangle {
        id: sampleChip

        required property var entry
        property Item readout: null

        readonly property bool live: entry !== undefined && entry.live === true
        readonly property int number: entry && entry.number !== undefined ? entry.number : 0
        readonly property bool comparison: readout !== null && readout.comparison
        // The values of each photo slot shown: slot 0, and slot 1 during a comparison.
        readonly property var slotValues: {
            if (!entry)
                return []
            const values = entry.slots || [entry]
            return comparison ? values : values.slice(0, 1)
        }
        readonly property bool allOutside: slotValues.length > 0
                                           && slotValues.every(value => value.outside === true)

        function describe(value) {
            return value.valid === true
                    ? "R %1, G %2, B %3".arg(value.red).arg(value.green).arg(value.blue)
                    : ""
        }

        objectName: live ? "editorColorProbeLiveSample" : "editorColorProbePin" + number
        height: readout ? readout.rowHeight - 4 : 0
        width: chipContent.implicitWidth + 2 * appTheme.spaceXs
        radius: appTheme.badgeRadius
        color: appTheme.cardSurfaceColor
        border.width: 1
        border.color: appTheme.cardBorderColor
        opacity: allOutside ? 0.5 : 1.0
        Accessible.role: Accessible.StaticText
        Accessible.name: live ? qsTr("Color sample under the pointer")
                              : qsTr("Color sample %1").arg(number)
        Accessible.description: {
            if (!comparison)
                return slotValues.length > 0 ? describe(slotValues[0]) : ""
            const parts = []
            for (let i = 0; i < slotValues.length; ++i) {
                const text = describe(slotValues[i])
                if (text.length > 0)
                    parts.push(readout.sideNames[i] + ": " + text)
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
                color: sampleChip.live || !sampleChip.readout ? "transparent"
                                                              : sampleChip.readout.badgeFill
                border.width: 1.5
                border.color: sampleChip.readout ? sampleChip.readout.badgeInk : "transparent"

                Text {
                    anchors.centerIn: parent
                    visible: !sampleChip.live
                    text: String(sampleChip.number)
                    color: sampleChip.readout ? sampleChip.readout.badgeInk : "transparent"
                    font.family: appTheme.dataFontFamily
                    font.pixelSize: appTheme.fontSizeMicro
                    font.weight: Font.Bold
                }
            }

            // Per photo slot shown: the side name during a comparison, the swatch, and the
            // codes. A side whose point is outside its frame is dimmed. The slot rows stay while
            // the values change (one row, two during a comparison).
            Repeater {
                model: sampleChip.slotValues.length

                Row {
                    id: slotRow

                    required property int index

                    readonly property var value: index < sampleChip.slotValues.length
                                                 ? sampleChip.slotValues[index] : ({})
                    readonly property bool valid: value.valid === true

                    anchors.verticalCenter: parent.verticalCenter
                    spacing: appTheme.spaceXs
                    opacity: value.outside === true && !sampleChip.allOutside ? 0.5 : 1.0

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: sampleChip.comparison
                        leftPadding: slotRow.index > 0 ? appTheme.spaceXs : 0
                        text: sampleChip.readout ? sampleChip.readout.sideNames[slotRow.index]
                                                 : ""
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
                        color: slotRow.valid ? slotRow.value.color : "transparent"
                        border.width: 1
                        border.color: Qt.rgba(1, 1, 1, 0.25)
                    }

                    Repeater {
                        model: 3

                        Text {
                            required property int index
                            anchors.verticalCenter: parent.verticalCenter
                            width: sampleChip.readout ? sampleChip.readout.codeAdvance : 0
                            horizontalAlignment: Text.AlignRight
                            text: !slotRow.valid
                                  ? ""
                                  : String(index === 0 ? slotRow.value.red
                                                       : index === 1 ? slotRow.value.green
                                                                     : slotRow.value.blue)
                            color: sampleChip.readout ? sampleChip.readout.channelColors[index]
                                                      : "transparent"
                            font: sampleChip.readout ? sampleChip.readout.codeFont : Qt.font({})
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
                    actionName: qsTr("Remove Color Sample %1").arg(sampleChip.number)
                    onClicked: {
                        if (sampleChip.readout && sampleChip.readout.probe)
                            sampleChip.readout.probe.removePin(sampleChip.number)
                    }
                }
            }
        }
    }

    // One command of the shortcut legend (#1404): its key caps and what it does. A command that
    // cannot run now is dimmed.
    component LegendItem: Row {
        id: legendItem

        property string commandId: ""
        property string label: ""
        property bool available: true
        property bool showLabel: true
        // Widths with and without the label, for the legend to choose before it lays out.
        readonly property real fullWidth: keyCaps.implicitWidth + spacing + labelText.implicitWidth
        readonly property real compactWidth: keyCaps.implicitWidth

        spacing: 5
        opacity: available ? 1.0 : 0.38

        KeyCapCombo {
            id: keyCaps
            anchors.verticalCenter: parent.verticalCenter
            commandId: legendItem.commandId
        }

        Text {
            id: labelText
            anchors.verticalCenter: parent.verticalCenter
            visible: legendItem.showLabel
            text: legendItem.label
            color: appTheme.textMutedColor
            font.family: appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeCaption
            font.weight: Font.Medium
        }
    }

    Row {
        id: sampleRow
        anchors.left: parent.left
        anchors.verticalCenter: parent.verticalCenter
        visible: root.probeEnabled
        spacing: appTheme.spaceSm

        // Pins by number, then the live sample.
        Repeater {
            model: root.probe ? root.probe.pins : null

            delegate: SampleChip {
                readout: root
            }
        }

        SampleChip {
            readout: root
            entry: root.probe ? root.probe.liveSample : ({})
            visible: root.probe !== null && root.probe.hasLiveSample
        }
    }

    // The shortcut legend (#1404) at the right end. The samples keep their room: without space
    // for the labels only the key caps show, and without space for those the legend hides.
    Row {
        id: legend
        objectName: "editorColorProbeShortcutLegend"

        readonly property var items: root.probeEnabled ? [pinItem, clearItem, turnOffItem]
                                                       : [turnOnItem]
        readonly property real gap: 3 * appTheme.spaceSm
        readonly property real room: root.width - (root.probeEnabled ? sampleRow.width : 0)
                                     - 2 * gap
        function totalWidth(full) {
            let total = spacing * (items.length - 1)
            for (const item of items)
                total += full ? item.fullWidth : item.compactWidth
            return total
        }
        readonly property bool showLabels: room >= totalWidth(true)

        anchors.right: parent.right
        anchors.rightMargin: appTheme.spaceSm
        anchors.verticalCenter: parent.verticalCenter
        visible: room >= totalWidth(false)
        spacing: 12

        LegendItem {
            id: pinItem
            visible: root.probeEnabled
            commandId: "editor.pinColorSample"
            label: qsTr("Pin")
            available: root.probe !== null && root.probe.hasLiveSample === true
            showLabel: legend.showLabels
        }

        LegendItem {
            id: clearItem
            visible: root.probeEnabled
            commandId: "editor.clearColorSamples"
            label: qsTr("Clear pins")
            available: root.probe !== null && root.probe.pinCount > 0
            showLabel: legend.showLabels
        }

        LegendItem {
            id: turnOffItem
            visible: root.probeEnabled
            commandId: "editor.toggleColorProbe"
            label: qsTr("Turn off")
            showLabel: legend.showLabels
        }

        LegendItem {
            id: turnOnItem
            visible: !root.probeEnabled
            commandId: "editor.toggleColorProbe"
            label: qsTr("Turn on")
            showLabel: legend.showLabels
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
