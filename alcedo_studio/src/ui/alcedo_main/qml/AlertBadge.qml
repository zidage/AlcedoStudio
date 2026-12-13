import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Warning and error message (DESIGN.md "Alert badges"): white text on a
// `alertBadgeFillColor` badge. Every warning or error sentence uses this
// component instead of plain red text, which is hard to read on dark surfaces.
// The badge wraps its text and hides itself while the text is empty. An error record (#1304)
// shows its title as the text and its detail as the tooltip.
Rectangle {
    id: root

    property string text: ""
    property string detail: ""

    visible: text.length > 0
    implicitWidth: label.implicitWidth + label.anchors.leftMargin + label.anchors.rightMargin
    implicitHeight: label.implicitHeight + label.anchors.topMargin + label.anchors.bottomMargin
    Layout.fillWidth: true
    radius: appTheme.badgeRadius
    color: appTheme.alertBadgeFillColor

    Accessible.role: Accessible.AlertMessage
    Accessible.name: text

    HoverHandler {
        id: detailHover
    }

    ToolTip.visible: detailHover.hovered && root.detail.length > 0
    ToolTip.text: root.detail
    ToolTip.delay: 500

    Label {
        id: label
        anchors.fill: parent
        anchors.leftMargin: appTheme.spaceSm
        anchors.rightMargin: appTheme.spaceSm
        anchors.topMargin: appTheme.spaceXs
        anchors.bottomMargin: appTheme.spaceXs
        text: root.text
        // Messages can name files and presets from other people (edit presets plan 3.5).
        textFormat: Text.PlainText
        color: appTheme.alertBadgeTextColor
        wrapMode: Text.Wrap
        verticalAlignment: Text.AlignVCenter
        font.family: appTheme.uiFontFamily
        font.pixelSize: appTheme.fontSizeCaption
        font.weight: appTheme.fontWeightStrong
    }
}
