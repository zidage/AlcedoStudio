import QtQuick

// One key of a shortcut (#1404): a transparent rounded frame around the name of the key.
// KeyCapCombo puts the keys of a combination side by side.
Rectangle {
    id: root

    property string text: ""
    property color textColor: appTheme.textMutedColor
    property color frameColor: Qt.rgba(appTheme.textMutedColor.r, appTheme.textMutedColor.g,
                                       appTheme.textMutedColor.b, 0.45)

    implicitHeight: 18
    implicitWidth: Math.max(implicitHeight, label.implicitWidth + 10)
    radius: 4
    color: "transparent"
    border.width: 1
    border.color: frameColor

    Text {
        id: label
        anchors.centerIn: parent
        text: root.text
        color: root.textColor
        font.family: appTheme.uiFontFamily
        font.pixelSize: appTheme.fontSizeMicro
        font.weight: Font.Medium
    }
}
