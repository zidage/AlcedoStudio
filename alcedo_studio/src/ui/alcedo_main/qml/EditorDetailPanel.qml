import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Alcedo.Main 1.0

// Detail page of the adjustment stack (#1490; DESIGN.md "Detail page"), after Look. The Actual
// Pixels section shows the edited photograph at 100 % (EditorDetailView). It renders only while
// this page is open, the stack is expanded, and the section is expanded. Locate in the section
// header lets the Navigator move the region.
Item {
    id: root
    objectName: "editorAdjustmentPanel_detail"

    property var theme: null
    property var editorSession: null
    property bool controlsEnabled: true
    // The page is the shown page of an expanded stack.
    property bool panelActive: false

    readonly property var detailInspector: root.editorSession ? root.editorSession.detailInspector
                                                              : null

    readonly property color colText: theme ? theme.colText : appTheme.textColor
    readonly property color colMuted: theme ? theme.colTextMuted : appTheme.textMutedColor
    readonly property color colCardSurface: theme ? theme.colCardSurface : appTheme.cardSurfaceColor
    readonly property color colCardBorder: theme ? theme.colCardBorder : appTheme.cardBorderColor
    readonly property color colHover: theme ? theme.colHover : appTheme.hoverColor
    readonly property color colAccent: theme ? theme.colAccentPrimary : appTheme.accentColor

    ColumnLayout {
        id: detailColumn
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        spacing: appTheme.spaceSm

        Label {
            Layout.fillWidth: true
            text: qsTr("Detail")
            color: root.colText
            font.pixelSize: appTheme.fontSizeTitle
            font.weight: appTheme.fontWeightHeading
        }

        CollapsibleSection {
            id: viewSection
            objectName: "editorAdjustmentGroupShell_detail_view"
            Layout.fillWidth: true
            title: qsTr("Actual Pixels")
            expanded: true
            controlsEnabled: root.controlsEnabled
            surfaceColor: root.colCardSurface
            disabledSurfaceColor: root.colCardSurface
            borderColor: root.colCardBorder
            textColor: root.colText
            mutedColor: root.colMuted
            hoverColor: root.colHover
            accentColor: root.colAccent
            // A square view across the section.
            bodyContentHeight: detailViewLoader.height + appTheme.spaceSm

            headerActions: Component {
                Item {
                    implicitWidth: appTheme.layerIconHitSize
                    implicitHeight: appTheme.layerIconHitSize

                    // While on, the Navigator moves the region of the view.
                    EditorLayerIconButton {
                        id: locateButton
                        objectName: "editorDetailLocateButton"
                        anchors.fill: parent
                        iconSrc: "qrc:/panel_icons/current-location.svg"
                        actionName: qsTr("Locate")
                        active: !!root.detailInspector && root.detailInspector.locating
                        enabled: !!root.detailInspector && root.detailInspector.hasRegion
                        idleColor: root.colMuted
                        activeColor: root.colText
                        Accessible.checkable: true
                        Accessible.checked: locateButton.active
                        onClicked: {
                            if (root.detailInspector)
                                root.detailInspector.locating = !root.detailInspector.locating
                        }
                    }
                }
            }

            // The view and its viewport exist only while they are on screen: unloading releases
            // the presentation target and its frames. The inspector keeps the region.
            Loader {
                id: detailViewLoader
                objectName: "editorDetailViewLoader"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: appTheme.spaceXs
                height: width
                active: root.panelActive && viewSection.expanded
                source: "EditorDetailView.qml"
                // The view binds its viewport when the session arrives here, after creation.
                onLoaded: {
                    item.theme = Qt.binding(function () { return root.theme })
                    item.editorSession = Qt.binding(function () { return root.editorSession })
                    item.shown = true
                }
            }
        }
    }
}
