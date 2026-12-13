import QtQuick
import Alcedo.Main 1.0

// The keys of a shortcut as key caps with a "+" between them (#1404).
//
// - commandId: a ShortcutRegistry command; the keys of its first binding are shown and follow a
//   change in Settings > Keyboard. Without a binding nothing is shown.
// - keys: the names of the keys, used when commandId is empty.
Row {
    id: root

    property string commandId: ""
    property var keys: []
    property color textColor: appTheme.textMutedColor
    // Bumped on commandBindingChanged so the keys of the command are read again.
    property int _bindingStamp: 0

    readonly property var shownKeys: {
        const stamp = root._bindingStamp
        return root.commandId.length > 0 ? ShortcutRegistry.shortcutKeyCaps(root.commandId)
                                         : (root.keys || [])
    }

    spacing: 3

    Repeater {
        model: root.shownKeys.length

        Row {
            id: keyRow

            required property int index

            anchors.verticalCenter: parent.verticalCenter
            spacing: root.spacing

            Text {
                anchors.verticalCenter: parent.verticalCenter
                visible: keyRow.index > 0
                text: "+"
                color: root.textColor
                font.family: appTheme.uiFontFamily
                font.pixelSize: appTheme.fontSizeMicro
                font.weight: Font.Medium
            }

            KeyCap {
                anchors.verticalCenter: parent.verticalCenter
                text: root.shownKeys[keyRow.index] || ""
                textColor: root.textColor
            }
        }
    }

    Connections {
        target: ShortcutRegistry
        function onCommandBindingChanged(changedId) {
            if (changedId === root.commandId)
                root._bindingStamp += 1
        }
    }
}
