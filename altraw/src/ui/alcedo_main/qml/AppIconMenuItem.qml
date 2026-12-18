import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts

// AppMenuItem with an icon in the state gutter, the key caps of a ShortcutRegistry
// command at the right, and a hover tooltip (#1324). Same row look as AppMenuItem
// (DESIGN.md "Context menus").
//
// - iconSrc: a monochrome panel icon, tinted with the text ink.
// - commandId: a ShortcutRegistry command; its keys show after the text. Empty: none.
// - toolTipText: what the item does. toolTipWarning: an optional second line in the
//   danger ink with the alert icon, for an item whose result cannot always be undone.
MenuItem {
    id: control

    property url iconSrc: ""
    property string commandId: ""
    property string toolTipText: ""
    property string toolTipWarning: ""

    readonly property color _ink: control.enabled ? appTheme.textColor : appTheme.textMutedColor

    leftPadding: appTheme.spaceSm
    rightPadding: appTheme.spaceSm
    topPadding: appTheme.spaceXs
    bottomPadding: appTheme.spaceXs
    implicitWidth: Math.max(implicitContentWidth + leftPadding + rightPadding, 160)
    implicitHeight: implicitContentHeight + topPadding + bottomPadding

    Accessible.description: control.toolTipWarning.length > 0
                            ? control.toolTipText + " " + control.toolTipWarning
                            : control.toolTipText

    contentItem: RowLayout {
        spacing: appTheme.spaceSm

        Item {
            Layout.preferredWidth: appTheme.spaceLg
            Layout.preferredHeight: appTheme.spaceLg

            ColorImage {
                anchors.centerIn: parent
                width: appTheme.spaceLg
                height: appTheme.spaceLg
                source: control.iconSrc
                sourceSize.width: appTheme.spaceLg
                sourceSize.height: appTheme.spaceLg
                fillMode: Image.PreserveAspectFit
                smooth: true
                visible: control.iconSrc.toString().length > 0
                color: control._ink
            }
        }

        Label {
            Layout.fillWidth: true
            text: control.text
            color: control._ink
            font.pixelSize: appTheme.fontSizeBody
            font.weight: appTheme.fontWeightRegular
            wrapMode: Text.NoWrap
            verticalAlignment: Text.AlignVCenter
        }

        KeyCapCombo {
            Layout.leftMargin: appTheme.spaceMd
            visible: control.commandId.length > 0
            commandId: control.commandId
            textColor: appTheme.textMutedColor
        }
    }

    background: Rectangle {
        radius: appTheme.controlRadiusSmall
        color: control.highlighted && control.enabled ? appTheme.hoverColor : "transparent"
    }

    ToolTip {
        id: itemTip
        visible: control.hovered && control.toolTipText.length > 0
        delay: 400
        x: control.width + appTheme.spaceXs
        y: 0
        width: Math.min(260, implicitWidth)
        contentItem: Column {
            spacing: appTheme.spaceXs

            Label {
                width: Math.min(236, implicitWidth)
                text: control.toolTipText
                color: itemTip.palette.toolTipText
                font: itemTip.font
                wrapMode: Text.Wrap
            }

            Row {
                visible: control.toolTipWarning.length > 0
                spacing: appTheme.spaceXs

                ColorImage {
                    y: 2
                    width: 14
                    height: 14
                    source: "qrc:/panel_icons/alert-triangle.svg"
                    sourceSize.width: 14
                    sourceSize.height: 14
                    color: appTheme.dangerColor
                }

                Label {
                    width: Math.min(218, implicitWidth)
                    text: control.toolTipWarning
                    color: appTheme.dangerColor
                    font: itemTip.font
                    wrapMode: Text.Wrap
                }
            }
        }
    }
}
