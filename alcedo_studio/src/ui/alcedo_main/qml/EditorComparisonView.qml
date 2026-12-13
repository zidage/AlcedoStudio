import QtQuick
import QtQuick.Controls

// The comparison layer over the editor viewport (#1326 step 3).
//
// The viewport draws the pair itself: side A in photo slot 0 and side B in photo slot 1, split by
// a divider or side by side (EditorComparisonController::slot_layout). This item covers the
// viewport item exactly (same size and scale) and adds the side captions and the movable divider
// line with its grip. It draws no photo pixels.
//
// While the pair renders or after it failed, an opaque surface covers the viewport and shows the
// status text; it takes every pointer event. With a presented pair ("ready") only the divider
// grip takes pointer input: the wheel, drags, and double clicks reach the viewport underneath,
// so zoom, pan, 1:1, and fit work on both sides.
//
// The view owns no comparison state. The owner binds the properties below and writes back the
// divider position from `dividerPositionRequested`.
Item {
    id: root
    objectName: "editorComparisonView"

    // "idle" | "loading" | "ready" | "failed"
    property string status: "idle"
    property string errorText: ""
    // "complete" (side by side) | "divider"
    property string displayMode: "divider"
    // "horizontal" (left/right) | "vertical" (top/bottom)
    property string orientation: "horizontal"
    // Divider position as a fraction of the width (left/right) or height (top/bottom), 0 to 1.
    property real dividerPosition: 0.5
    // When true, B is on the left/top and A on the right/bottom.
    property bool swapped: false
    property string aLabel: ""
    property string bLabel: ""

    signal dividerPositionRequested(real position)

    readonly property bool horizontal: orientation !== "vertical"
    readonly property bool dividerMode: displayMode !== "complete"
    readonly property bool pairShown: status === "ready"
    readonly property real dividerStep: 0.01
    readonly property real dividerPageStep: 0.1
    // Divider line in item coordinates.
    readonly property real dividerX: dividerPosition * width
    readonly property real dividerY: dividerPosition * height

    readonly property color colSurface: appTheme.cardSurfaceColor
    readonly property color colText: appTheme.textColor
    readonly property color colMuted: appTheme.textMutedColor
    readonly property color colDanger: appTheme.dangerColor
    readonly property color colGrip: appTheme.bgBaseColor
    readonly property color colGripActive: appTheme.buttonHoveredFillColor
    readonly property color colCaptionBackground: appTheme.cardSurfaceColor

    function clampPosition(value) {
        return Math.max(0, Math.min(1, value))
    }

    function requestDividerPosition(value) {
        const next = clampPosition(value)
        if (next !== root.dividerPosition)
            root.dividerPositionRequested(next)
    }

    // Until a pair is presented the surface hides the viewport (which may still show the editor
    // document or an earlier pair) and takes every pointer event.
    Rectangle {
        objectName: "editorComparisonCover"
        anchors.fill: parent
        color: root.colSurface
        visible: !root.pairShown
    }
    MouseArea {
        anchors.fill: parent
        enabled: !root.pairShown
        visible: enabled
        acceptedButtons: Qt.AllButtons
        hoverEnabled: true
        onWheel: function (wheel) {
            wheel.accepted = true
        }
    }

    // Side captions: the first side is at the top-left, the second at the top-right
    // (left/right) or bottom-left (top/bottom).
    // Inline components do not see the `root` id, so the caption reads appTheme directly.
    component SideCaption: Rectangle {
        id: caption
        property string sideName: ""
        property string sourceLabel: ""
        property real maximumLabelWidth: 0
        property bool rightToLeft: false
        color: appTheme.cardSurfaceColor
        radius: appTheme.controlRadiusSmall
        width: captionRow.implicitWidth + 2 * appTheme.spaceSm
        height: captionRow.implicitHeight + appTheme.spaceXs * 2

        Row {
            id: captionRow
            anchors.centerIn: parent
            spacing: appTheme.spaceSm
            layoutDirection: caption.rightToLeft ? Qt.RightToLeft : Qt.LeftToRight

            Label {
                text: caption.sideName
                color: appTheme.textMutedColor
                font.family: appTheme.uiFontFamily
                font.pixelSize: appTheme.fontSizeCaption
                font.weight: appTheme.fontWeightStrong
            }
            Label {
                text: caption.sourceLabel
                color: appTheme.textColor
                font.family: appTheme.uiFontFamily
                font.pixelSize: appTheme.fontSizeCaption
                elide: Text.ElideRight
                width: Math.max(0, Math.min(implicitWidth, caption.maximumLabelWidth))
            }
        }
    }

    SideCaption {
        id: firstCaption
        objectName: "editorComparisonFirstCaption"
        visible: root.pairShown
        x: appTheme.spaceSm
        y: appTheme.spaceSm
        sideName: root.swapped ? qsTr("B") : qsTr("A")
        sourceLabel: root.swapped ? root.bLabel : root.aLabel
        maximumLabelWidth: root.width / 2 - appTheme.spaceXl * 2
    }
    // Placed with x/y, not with anchors switched by bindings: QML gives no order for those
    // bindings, so a layout change could anchor the caption at two opposite edges for a moment.
    SideCaption {
        id: secondCaption
        objectName: "editorComparisonSecondCaption"
        visible: root.pairShown
        x: root.horizontal ? root.width - width - appTheme.spaceSm : appTheme.spaceSm
        y: root.horizontal ? appTheme.spaceSm : root.height - height - appTheme.spaceSm
        rightToLeft: root.horizontal
        sideName: root.swapped ? qsTr("A") : qsTr("B")
        sourceLabel: root.swapped ? root.aLabel : root.bLabel
        maximumLabelWidth: root.width / 2 - appTheme.spaceXl * 2
    }

    // Movable divider: a 1 px line across the viewport with a grip at its center.
    Item {
        id: divider
        objectName: "editorComparisonDivider"
        readonly property real hit: appTheme.iconButtonHitSizeCompact
        visible: root.dividerMode && root.pairShown
        x: root.horizontal ? root.dividerX - hit / 2 : 0
        y: root.horizontal ? 0 : root.dividerY - hit / 2
        width: root.horizontal ? hit : root.width
        height: root.horizontal ? root.height : hit
        activeFocusOnTab: visible
        Accessible.role: Accessible.Slider
        Accessible.name: qsTr("Comparison divider")
        Accessible.description: root.horizontal
                                ? qsTr("Move left or right to reveal A or B.")
                                : qsTr("Move up or down to reveal A or B.")

        Keys.onPressed: function (event) {
            const step = (event.modifiers & Qt.ShiftModifier) ? root.dividerPageStep
                                                               : root.dividerStep
            const decrease = root.horizontal ? Qt.Key_Left : Qt.Key_Up
            const increase = root.horizontal ? Qt.Key_Right : Qt.Key_Down
            if (event.key === decrease) {
                root.requestDividerPosition(root.dividerPosition - step)
            } else if (event.key === increase) {
                root.requestDividerPosition(root.dividerPosition + step)
            } else if (event.key === Qt.Key_Home) {
                root.requestDividerPosition(0)
            } else if (event.key === Qt.Key_End) {
                root.requestDividerPosition(1)
            } else {
                return
            }
            event.accepted = true
        }

        Rectangle {
            objectName: "editorComparisonDividerLine"
            color: root.colText
            x: root.horizontal ? (parent.width - width) / 2 : 0
            y: root.horizontal ? 0 : (parent.height - height) / 2
            width: root.horizontal ? 1 : parent.width
            height: root.horizontal ? parent.height : 1
        }

        Rectangle {
            id: grip
            objectName: "editorComparisonDividerGrip"
            readonly property bool active: dividerMouse.containsMouse
                                           || dividerMouse.pressed || divider.activeFocus
            anchors.centerIn: parent
            width: root.horizontal ? divider.hit / 2 : divider.hit
            height: root.horizontal ? divider.hit : divider.hit / 2
            radius: appTheme.controlRadiusSmall
            color: active ? root.colGripActive : root.colGrip
            border.width: 1
            border.color: root.colText

            // Only the grip takes the pointer: the rest of the line passes zoom and pan to the
            // viewport.
            MouseArea {
                id: dividerMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: root.horizontal ? Qt.SplitHCursor : Qt.SplitVCursor
                preventStealing: true
                function moveTo(mouse) {
                    const point = mapToItem(root, mouse.x, mouse.y)
                    if (root.horizontal && root.width > 0)
                        root.requestDividerPosition(point.x / root.width)
                    else if (!root.horizontal && root.height > 0)
                        root.requestDividerPosition(point.y / root.height)
                }
                onPressed: function (mouse) {
                    divider.forceActiveFocus()
                    moveTo(mouse)
                }
                onPositionChanged: function (mouse) {
                    if (pressed)
                        moveTo(mouse)
                }
            }
        }
    }

    Label {
        id: statusText
        objectName: "editorComparisonStatusText"
        anchors.centerIn: parent
        width: Math.min(implicitWidth, parent.width - 2 * appTheme.spaceXl)
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        visible: !root.pairShown && text.length > 0
        color: root.status === "failed" ? root.colDanger : root.colMuted
        font.family: appTheme.uiFontFamily
        font.pixelSize: appTheme.fontSizeBody
        text: {
            if (root.status === "failed")
                return root.errorText
            if (root.status === "loading")
                return qsTr("Rendering comparison images")
            return ""
        }
    }
}
