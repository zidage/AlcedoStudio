import QtQuick
import QtQuick.Shapes

// A part of the photograph in the Navigator well (#1379, #1490): a 1 px light line inside a
// 1 px dark one, so it reads on light and dark images. The box of the main view is solid; the
// box of the Detail card is dashed. The owner sets the geometry.
Item {
    id: root

    property color lineColor: appTheme.textColor
    property bool dashed: false

    Rectangle {
        anchors.fill: parent
        color: "transparent"
        border.width: 1
        border.color: Qt.rgba(0, 0, 0, 0.6)
    }

    Rectangle {
        visible: !root.dashed
        anchors.fill: parent
        anchors.margins: 1
        color: "transparent"
        border.width: 1
        border.color: root.lineColor
    }

    Shape {
        id: dashedLine
        visible: root.dashed
        anchors.fill: parent
        anchors.margins: 1
        preferredRendererType: Shape.CurveRenderer

        ShapePath {
            fillColor: "transparent"
            strokeColor: root.lineColor
            strokeWidth: 1
            strokeStyle: ShapePath.DashLine
            dashPattern: [3, 2]

            PathRectangle {
                x: 0.5
                y: 0.5
                width: Math.max(0, dashedLine.width - 1)
                height: Math.max(0, dashedLine.height - 1)
            }
        }
    }
}
