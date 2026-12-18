import QtQuick

// Drag edge of an editor side panel (#1401). A drag sets the panel width between
// minimumWidth and maximumWidth; a drag foldDistance past the minimum asks the panel
// to fold, and a drag back out in the same gesture asks it to open again. A release
// while folded gives back the width from the start of the drag, so a later open
// restores it. A double click asks for the default width.
//
// The handle keeps no width of its own: the owner applies widthRequested and the
// fold requests. It stays visible while pressed, so a fold does not end the drag.
MouseArea {
    id: handle

    // +1 when a drag to the right widens the panel (the left panel's trailing edge),
    // -1 when a drag to the left does (the right panel's leading edge).
    property int growDirection: 1
    property real panelWidth: 0
    property real minimumWidth: 0
    property real maximumWidth: 0
    property real defaultWidth: 0
    // False when the owner cannot fold the panel: the drag then stops at the minimum.
    property bool foldEnabled: true
    property real foldDistance: appTheme.editorSidePanelFoldDistance
    // The owner's resting condition for the edge (panel open, fold at rest).
    property bool shown: true
    property color lineColor: appTheme.textMutedColor
    property real lineInset: appTheme.panelRadius
    readonly property bool folded: handle._folded

    signal widthRequested(real width)
    signal foldRequested()
    signal openRequested()

    property real _startX: 0
    property real _startWidth: 0
    property bool _folded: false

    function clampWidth(width) {
        return Math.round(Math.max(handle.minimumWidth,
                                   Math.min(width, Math.max(handle.minimumWidth,
                                                            handle.maximumWidth))))
    }

    function finishDrag() {
        if (handle._folded)
            handle.widthRequested(handle._startWidth)
        handle._folded = false
    }

    visible: handle.shown || handle.pressed
    width: appTheme.spaceSm
    z: 2
    hoverEnabled: true
    preventStealing: true
    acceptedButtons: Qt.LeftButton
    cursorShape: Qt.SizeHorCursor

    onPressed: function(mouse) {
        handle._startX = handle.mapToGlobal(mouse.x, 0).x
        handle._startWidth = handle.panelWidth
        handle._folded = false
    }
    onPositionChanged: function(mouse) {
        if (!handle.pressed)
            return
        const target = handle._startWidth
                + handle.growDirection * (handle.mapToGlobal(mouse.x, 0).x - handle._startX)
        if (handle.foldEnabled && target < handle.minimumWidth - handle.foldDistance) {
            if (!handle._folded) {
                handle._folded = true
                handle.foldRequested()
            }
            return
        }
        if (handle._folded) {
            handle._folded = false
            handle.openRequested()
        }
        handle.widthRequested(handle.clampWidth(target))
    }
    onReleased: handle.finishDrag()
    onCanceled: handle.finishDrag()
    onDoubleClicked: handle.widthRequested(handle.clampWidth(handle.defaultWidth))

    Rectangle {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.topMargin: handle.lineInset
        anchors.bottomMargin: handle.lineInset
        width: 1
        color: handle.lineColor
        opacity: (handle.containsMouse || handle.pressed) && !handle._folded ? 1 : 0
        Behavior on opacity {
            enabled: !appTheme.reduceMotion
            NumberAnimation { duration: appTheme.motionFadeMs }
        }
    }
}
