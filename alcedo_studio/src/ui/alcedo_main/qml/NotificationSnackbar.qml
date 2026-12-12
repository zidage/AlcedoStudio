import QtQuick
import QtQuick.Controls

// Transient snackbar popup with auto-dismiss timer. The host forwards
// messages via show(); this component owns the popup, timer, and text.
Popup {
    id: root
    property var theme: null
    property var host: null
    property string message: ""
    parent: Overlay.overlay
    modal: false
    focus: false
    closePolicy: Popup.NoAutoClose
    padding: 12
    width: host ? Math.min(host.width - 24, 760) : 760
    x: host ? Math.round((host.width - width) / 2) : 0
    y: host ? host.height - height - 16 : 0

    background: Rectangle {
        radius: 10
        color: theme ? theme.colGlassPanel : "#1C1C1D"
        border.width: 1
        border.color: theme ? theme.colGlassStroke : Qt.rgba(1, 1, 1, 0.08)
    }

    // An error notice (an error record of the function scope, #1299) shows in the alert badge
    // of DESIGN.md "Alert badges"; other messages are neutral text.
    property bool errorNotice: false

    contentItem: Item {
        implicitWidth: root.errorNotice ? errorBadge.implicitWidth : messageLabel.implicitWidth
        implicitHeight: root.errorNotice ? errorBadge.implicitHeight : messageLabel.implicitHeight

        Label {
            id: messageLabel
            anchors.left: parent.left
            anchors.right: parent.right
            visible: !root.errorNotice
            text: root.message
            color: theme ? theme.colText : "#F5F1EA"
            wrapMode: Text.WordWrap
            horizontalAlignment: Text.AlignHCenter
        }

        AlertBadge {
            id: errorBadge
            objectName: "notificationSnackbarErrorBadge"
            anchors.left: parent.left
            anchors.right: parent.right
            visible: root.errorNotice && text.length > 0
            text: root.errorNotice ? root.message : ""
        }
    }

    enter: Transition {
        NumberAnimation { property: "opacity"; from: 0.0; to: 1.0; duration: 120 }
    }
    exit: Transition {
        NumberAnimation { property: "opacity"; from: 1.0; to: 0.0; duration: 120 }
    }

    readonly property int defaultDurationMs: 2600

    Timer {
        id: snackbarTimer
        interval: root.defaultDurationMs
        repeat: false
        onTriggered: root.close()
    }

    // durationMs: how long the message stays; the default when it is not a positive number.
    function show(messageText, durationMs) {
        root.showMessage(messageText, durationMs, false)
    }

    // The error notice of an error record of the function scope (#1299).
    function showError(messageText, durationMs) {
        root.showMessage(messageText, durationMs, true)
    }

    function showMessage(messageText, durationMs, errorNotice) {
        if (!messageText || String(messageText).trim().length === 0) {
            return
        }
        root.errorNotice = errorNotice
        root.message = String(messageText)
        snackbarTimer.interval = durationMs > 0 ? durationMs : root.defaultDurationMs
        snackbarTimer.restart()
        if (!root.opened) {
            root.open()
        }
    }
}