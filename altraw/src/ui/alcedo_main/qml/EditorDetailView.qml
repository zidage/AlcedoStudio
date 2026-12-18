import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Window
import Alcedo.Main 1.0

// The view of the Detail page (#1490; DESIGN.md "Detail page"): the edited photograph at 100 %
// or 200 %, one edited pixel on one physical screen pixel or on 2 x 2 of them, in an
// EditorViewportItem of its own while the main view shows what it shows. The region opens at the middle of the main
// view and stays through edits and node changes. A drag of the image or the arrow keys move it;
// the main view does not move. EditorDetailInspector (editorSession.detailInspector) owns the
// region and the presentation target; this view gives it the pane and binds the viewport.
Item {
    id: root
    objectName: "editorDetailView"

    property var theme: null
    property var editorSession: null
    // Whether the view is on screen: the Detail page is open and its section is expanded.
    property bool shown: false

    readonly property var inspector: editorSession ? editorSession.detailInspector : null
    readonly property bool hasImage: !!editorSession && editorSession.hasImage
    readonly property bool hasRegion: !!inspector && inspector.hasRegion
    readonly property string errorText: inspector ? inspector.errorText : ""
    readonly property real ratio: Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
    readonly property real inset: appTheme.spaceXs

    readonly property color colBase: theme ? theme.colBgBase : appTheme.bgBaseColor
    readonly property color colText: theme ? theme.colText : appTheme.textColor
    readonly property color colMuted: theme ? theme.colTextMuted : appTheme.textMutedColor

    // A key press moves the region by a tenth of the pane, with Shift by half of it. The photo
    // moves the other way, as under a drag.
    function panByKey(event) {
        if (!root.inspector || !root.hasRegion)
            return false
        const fraction = (event.modifiers & Qt.ShiftModifier) ? 0.5 : 0.1
        const stepX = well.width * fraction
        const stepY = well.height * fraction
        switch (event.key) {
        case Qt.Key_Left: root.inspector.panBy(stepX, 0); return true
        case Qt.Key_Right: root.inspector.panBy(-stepX, 0); return true
        case Qt.Key_Up: root.inspector.panBy(0, stepY); return true
        case Qt.Key_Down: root.inspector.panBy(0, -stepY); return true
        default: return false
        }
    }

    Binding {
        target: root.inspector
        when: !!root.inspector
        property: "paneSize"
        value: Qt.size(Math.max(0, well.width - 2 * root.inset),
                       Math.max(0, well.height - 2 * root.inset))
    }
    Binding {
        target: root.inspector
        when: !!root.inspector
        property: "devicePixelRatio"
        value: root.ratio
    }
    Binding {
        target: root.inspector
        when: !!root.inspector
        property: "shown"
        value: root.shown && root.visible
    }

    // The inspector that holds the viewport as its target. The session can arrive after the view
    // completes (a Loader sets it after creation), so the binding follows the inspector.
    property var boundInspector: null

    function releaseViewport() {
        if (!root.boundInspector)
            return
        // The region closes and the target goes before the viewport does.
        root.boundInspector.unbindViewport(detailViewport)
        root.boundInspector.shown = false
        root.boundInspector = null
    }

    function syncViewportBinding() {
        if (root.boundInspector === root.inspector)
            return
        root.releaseViewport()
        if (root.inspector) {
            root.boundInspector = root.inspector
            root.inspector.bindViewport(detailViewport)
        }
    }

    onInspectorChanged: root.syncViewportBinding()
    Component.onCompleted: root.syncViewportBinding()
    Component.onDestruction: root.releaseViewport()

    Rectangle {
        id: well
        objectName: "editorDetailWell"
        anchors.fill: parent
        radius: appTheme.controlRadiusSmall
        color: root.colBase
        border.width: well.activeFocus ? 1 : 0
        border.color: root.colText
        clip: true
        activeFocusOnTab: true
        Accessible.role: Accessible.Graphic
        Accessible.name: qsTr("Detail Image")
        Keys.onPressed: function (event) {
            if (root.panByKey(event))
                event.accepted = true
        }

        EditorViewportItem {
            id: detailViewport
            objectName: "editorDetailViewport"
            // Hidden only without a region: a hidden viewport refuses its frames, so the frame
            // after a failure could not clear it.
            visible: root.hasRegion
            width: root.hasRegion ? root.inspector.displaySize.width : 0
            height: root.hasRegion ? root.inspector.displaySize.height : 0
            // Centered on whole physical pixels, so each photo pixel covers whole screen pixels.
            x: Math.round((well.width - width) / 2 * root.ratio) / root.ratio
            y: Math.round((well.height - height) / 2 * root.ratio) / root.ratio
            fixedColorBufferWidth: root.hasRegion ? root.inspector.screenPixels.width : 0
            fixedColorBufferHeight: root.hasRegion ? root.inspector.screenPixels.height : 0
            maskCoverageVisible: false
            Accessible.ignored: true
        }

        MouseArea {
            id: dragArea
            objectName: "editorDetailInput"
            anchors.fill: parent
            enabled: root.hasRegion
            preventStealing: true
            acceptedButtons: Qt.LeftButton
            cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
            property point last: Qt.point(0, 0)

            onPressed: function (mouse) {
                well.forceActiveFocus(Qt.MouseFocusReason)
                last = Qt.point(mouse.x, mouse.y)
            }
            onPositionChanged: function (mouse) {
                if (!pressed || !root.inspector)
                    return
                root.inspector.panBy(mouse.x - last.x, mouse.y - last.y)
                last = Qt.point(mouse.x, mouse.y)
            }
        }

        // A render failure covers the last image of the card.
        Rectangle {
            anchors.fill: parent
            visible: root.errorText.length > 0
            radius: well.radius
            color: root.colBase
        }

        Label {
            objectName: "editorDetailStatusLabel"
            anchors.centerIn: parent
            width: parent.width - 2 * appTheme.spaceSm
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            maximumLineCount: 4
            elide: Text.ElideRight
            text: root.errorText.length > 0 ? root.errorText
                  : (root.hasImage ? qsTr("Reading image") : qsTr("Select an image to inspect"))
            color: root.errorText.length > 0 ? appTheme.dangerColor : root.colMuted
            font.family: theme ? theme.uiFontFamily : appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeCaption
            visible: root.errorText.length > 0 || !root.hasRegion
            Accessible.role: Accessible.StaticText
            Accessible.name: text
        }
    }
}
