import QtQuick
import QtQuick.Controls.Basic
import Alcedo.Main 1.0

// Body of the Navigator Inspect card (#1379; DESIGN.md "Inspect cards"): the
// scope's Overview of the whole photograph, with a box around the part the
// viewport shows while it is zoomed in. In a divider comparison the box holds
// the divider. A click centers the view on the point, a drag moves the box,
// and the wheel zooms about the pointer; EditorInteractionController owns the
// view (visibleImageRect, centerOnImagePoint, zoomAtImagePoint).
//
// While the Detail card shows a region (#1490), a dashed box marks it. With the
// card's Locate button on, a click and a box drag move that region instead of
// the view, by the same pointer mapping; EditorDetailInspector owns the region.
Item {
    id: root
    objectName: "editorInspectNavigatorBody"

    property var theme: null
    property var editorSession: null
    // EditorInteractionController of the editor viewport.
    property var viewInteraction: null
    // EditorComparisonController; the divider shows while a divider comparison is on screen.
    property var comparison: null

    readonly property var scopeController: editorSession ? editorSession.scopeController : null
    readonly property var detailInspector: editorSession ? editorSession.detailInspector : null
    readonly property bool hasData: navigatorImage.hasData
    readonly property rect imageRect: navigatorImage.imageRect
    readonly property rect visibleRect: viewInteraction ? viewInteraction.visibleImageRect
                                                        : Qt.rect(0, 0, 0, 0)
    readonly property bool zoomedIn: !!viewInteraction && viewInteraction.zoom > 1.0001
    readonly property bool canNavigate: !!viewInteraction && viewInteraction.interactionEnabled
                                        && !(viewInteraction.cropToolEnabled
                                             && viewInteraction.cropOverlayVisible)
    readonly property bool boxShown: root.hasData && root.zoomedIn
                                     && root.visibleRect.width > 0
                                     && root.visibleRect.height > 0
    // The region of the Detail card, and whether the Navigator moves it.
    readonly property rect detailRect: root.detailInspector ? root.detailInspector.regionRect
                                                            : Qt.rect(0, 0, 0, 0)
    readonly property bool detailShown: root.hasData && !!root.detailInspector
                                        && root.detailInspector.hasRegion
    readonly property bool locating: root.detailShown && root.detailInspector.locating
    readonly property bool dividerShown: root.boxShown && !!root.comparison
                                         && root.comparison.active
                                         && root.comparison.status === "ready"
                                         && root.comparison.displayMode === "divider"
    readonly property bool dividerVertical: !!root.comparison
                                            && root.comparison.orientation === "vertical"
    // The view values the divider mapping depends on; itemPointToImageUv is a call, so the
    // binding below follows the view through this list.
    readonly property var viewKey: viewInteraction
                                   ? [viewInteraction.zoom, viewInteraction.panX,
                                      viewInteraction.panY, viewInteraction.viewportWidth,
                                      viewInteraction.viewportHeight]
                                   : []
    // Image UV of the divider: the viewport point of the divider mapped into the photograph.
    readonly property real dividerUv: {
        if (!root.dividerShown || root.viewKey.length === 0)
            return 0
        const ic = root.viewInteraction
        const position = root.comparison.dividerPosition
        const uv = root.dividerVertical
                ? ic.itemPointToImageUv(ic.viewportWidth / 2, position * ic.viewportHeight)
                : ic.itemPointToImageUv(position * ic.viewportWidth, ic.viewportHeight / 2)
        return root.dividerVertical ? uv.y : uv.x
    }

    readonly property color colBase: theme ? theme.colBgBase : appTheme.bgBaseColor
    readonly property color colText: theme ? theme.colText : appTheme.textColor
    readonly property color colMuted: theme ? theme.colTextMuted : appTheme.textMutedColor

    function imagePointAt(x, y) {
        const r = navigatorImage.imageRect
        return Qt.point(Math.max(0, Math.min(1, (x - navigatorImage.x - r.x) / r.width)),
                        Math.max(0, Math.min(1, (y - navigatorImage.y - r.y) / r.height)))
    }

    function rectContains(v, point) {
        return point.x >= v.x && point.x <= v.x + v.width
                && point.y >= v.y && point.y <= v.y + v.height
    }

    Rectangle {
        id: well
        objectName: "editorNavigatorWell"
        anchors.fill: parent
        radius: appTheme.controlRadiusSmall
        color: root.colBase
        clip: true

        EditorNavigatorItem {
            id: navigatorImage
            objectName: "editorNavigatorImage"
            anchors.fill: parent
            anchors.margins: appTheme.spaceXs
            controller: root.scopeController
            // Color probe markers (#1388), in the colors of the viewport markers.
            probeModel: root.editorSession ? root.editorSession.colorProbe : null
            probeRingColor: appTheme.maskOverlayControlColor
            probeOutlineColor: appTheme.maskOverlayControlOutlineColor
            probeFont: Qt.font({ family: appTheme.dataFontFamily,
                                 pixelSize: appTheme.fontSizeMicro,
                                 weight: Font.Bold })
            Accessible.ignored: true
        }

        // The visible part of the photograph.
        EditorInspectRegionBox {
            id: regionBox
            objectName: "editorNavigatorRegion"
            visible: root.boxShown
            x: navigatorImage.x + root.imageRect.x + root.visibleRect.x * root.imageRect.width
            y: navigatorImage.y + root.imageRect.y + root.visibleRect.y * root.imageRect.height
            width: Math.max(4, root.visibleRect.width * root.imageRect.width)
            height: Math.max(4, root.visibleRect.height * root.imageRect.height)
            lineColor: root.colText

            Rectangle {
                objectName: "editorNavigatorDivider"
                visible: root.dividerShown
                readonly property real offset: root.dividerVertical
                                               ? (root.dividerUv - root.visibleRect.y)
                                                 * root.imageRect.height
                                               : (root.dividerUv - root.visibleRect.x)
                                                 * root.imageRect.width
                x: root.dividerVertical ? 0 : Math.max(0, Math.min(parent.width - 1, offset))
                y: root.dividerVertical ? Math.max(0, Math.min(parent.height - 1, offset)) : 0
                width: root.dividerVertical ? parent.width : 1
                height: root.dividerVertical ? 1 : parent.height
                color: root.colText
            }
        }

        // The region of the Detail card.
        EditorInspectRegionBox {
            id: detailBox
            objectName: "editorNavigatorDetailRegion"
            visible: root.detailShown
            x: navigatorImage.x + root.imageRect.x + root.detailRect.x * root.imageRect.width
            y: navigatorImage.y + root.imageRect.y + root.detailRect.y * root.imageRect.height
            width: Math.max(4, root.detailRect.width * root.imageRect.width)
            height: Math.max(4, root.detailRect.height * root.imageRect.height)
            lineColor: root.colText
            dashed: true
        }

        MouseArea {
            id: navigatorInput
            objectName: "editorNavigatorInput"
            anchors.fill: parent
            enabled: root.hasData && (root.canNavigate || root.locating)
            hoverEnabled: true
            preventStealing: true
            acceptedButtons: Qt.LeftButton
            cursorShape: pressed && (root.zoomedIn || root.locating) ? Qt.ClosedHandCursor
                         : (root.locating ? Qt.CrossCursor
                                          : (root.zoomedIn ? Qt.OpenHandCursor : Qt.ArrowCursor))
            // Image UV from the pointer to the box center, kept during a box drag.
            property point grabOffset: Qt.point(0, 0)
            property bool dragging: false
            // The drag moves the region of the Detail card, not the view.
            property bool movingDetail: false

            function moveTo(mouse) {
                const point = root.imagePointAt(mouse.x, mouse.y)
                if (movingDetail)
                    root.detailInspector.centerOn(point.x - grabOffset.x, point.y - grabOffset.y)
                else
                    root.viewInteraction.centerOnImagePoint(point.x - grabOffset.x,
                                                            point.y - grabOffset.y)
            }

            function endDrag() {
                if (!dragging)
                    return
                dragging = false
                if (!movingDetail)
                    root.viewInteraction.finishViewInputSequence()
            }

            onPressed: function (mouse) {
                const point = root.imagePointAt(mouse.x, mouse.y)
                movingDetail = root.locating
                const v = movingDetail ? root.detailRect : root.visibleRect
                // A press in the box drags it from where it was taken; a press outside
                // centers the box on the point and drags from there.
                grabOffset = root.rectContains(v, point)
                        ? Qt.point(point.x - (v.x + v.width / 2), point.y - (v.y + v.height / 2))
                        : Qt.point(0, 0)
                dragging = true
                if (!movingDetail)
                    root.viewInteraction.beginViewInputSequence()
                moveTo(mouse)
            }
            onPositionChanged: function (mouse) {
                if (dragging)
                    moveTo(mouse)
            }
            onReleased: endDrag()
            onCanceled: endDrag()
            onWheel: function (wheel) {
                if (!root.canNavigate) {
                    wheel.accepted = false
                    return
                }
                const point = root.imagePointAt(wheel.x, wheel.y)
                root.viewInteraction.zoomAtImagePoint(point.x, point.y, wheel.angleDelta.y)
                wheel.accepted = true
            }
        }

        Label {
            objectName: "editorNavigatorEmptyLabel"
            anchors.centerIn: parent
            width: parent.width - 2 * appTheme.spaceSm
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
            text: root.editorSession && root.editorSession.hasImage
                  ? qsTr("Reading image")
                  : qsTr("Select an image to navigate")
            color: root.colMuted
            font.family: theme ? theme.uiFontFamily : appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeCaption
            visible: !root.hasData
            Accessible.role: Accessible.StaticText
            Accessible.name: text
        }
    }
}
