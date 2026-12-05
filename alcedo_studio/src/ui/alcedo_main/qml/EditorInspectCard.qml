import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts
import Alcedo.Main 1.0

// One Inspect card of the editor's left panel (#1379; DESIGN.md "Inspect
// cards"). The header holds the drag grip, the type menu, an optional value,
// collapse, and close; the body shows the card type. A collapsed card is its
// header row only and computes nothing. Every layout change goes through
// EditorInspectCardsModel; the card area (EditorInspectCards) sizes the body
// and turns a grip drag into a move.
Rectangle {
    id: root
    objectName: "editorInspectCard"

    property var theme: null
    property var editorSession: null
    property var cardsModel: null
    // The viewport's EditorInteractionController and the comparison, for the Navigator body.
    property var viewInteraction: null
    property var comparison: null
    property int cardIndex: -1
    property string cardType: ""
    property bool collapsed: false
    // Height of the body well; the card area sets it.
    property real bodyHeight: appTheme.editorInspectScopeHeight
    // Header value (Navigator zoom, Vectorscope gain); empty shows nothing.
    property string valueText: ""
    // Vertical offset of a grip drag in flight; the card area resets it.
    property real dragOffset: 0
    readonly property bool dragging: gripDrag.active
    readonly property int headerHeight: appTheme.editorInspectHeaderHeight
    readonly property bool scopeCard: root.cardType === "histogram"
                                      || root.cardType === "waveform"
                                      || root.cardType === "rgbParade"

    readonly property color colText: theme ? theme.colText : appTheme.textColor
    readonly property color colMuted: theme ? theme.colTextMuted : appTheme.textMutedColor
    readonly property color colCardSurface: theme ? theme.colCardSurface : appTheme.cardSurfaceColor
    readonly property color colCardBorder: theme ? theme.colCardBorder : appTheme.cardBorderColor
    readonly property color colBase: theme ? theme.colBgBase : appTheme.bgBaseColor

    // Name of a card type; the card area gives its function (EditorInspectCards.typeLabel).
    property var typeLabel: function (type) { return type }

    signal dragMoved(real offset)
    signal dragReleased()

    // A grip drag keeps the card inside the column of cards that holds it.
    function clampedDragOffset(offset) {
        if (!root.parent)
            return offset
        return Math.max(-root.y, Math.min(offset, root.parent.height - root.y - root.height))
    }

    implicitHeight: root.headerHeight + (root.collapsed ? 0 : root.bodyHeight + appTheme.spaceSm)
    height: implicitHeight
    radius: theme ? theme.panelRadius : appTheme.panelRadius
    color: root.colCardSurface
    border.width: 1
    border.color: root.dragging ? root.colMuted : root.colCardBorder
    z: root.dragging ? 2 : 0
    transform: Translate { y: root.dragOffset }

    Accessible.role: Accessible.Grouping
    Accessible.name: root.typeLabel(root.cardType)

    RowLayout {
        id: header
        objectName: "editorInspectCardHeader"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: appTheme.spaceXs
        anchors.rightMargin: appTheme.spaceXs
        height: root.headerHeight
        spacing: 2

        Item {
            id: grip
            objectName: "editorInspectCardGrip"
            Layout.preferredWidth: appTheme.spaceLg
            Layout.fillHeight: true
            Accessible.role: Accessible.Button
            Accessible.name: qsTr("Move Card")

            ColorImage {
                anchors.centerIn: parent
                width: appTheme.layerIconGlyphSize
                height: appTheme.layerIconGlyphSize
                source: "qrc:/panel_icons/grip-vertical.svg"
                sourceSize.width: appTheme.layerIconGlyphSize
                sourceSize.height: appTheme.layerIconGlyphSize
                color: gripHover.hovered || root.dragging ? root.colText : root.colMuted
            }

            HoverHandler {
                id: gripHover
                cursorShape: root.dragging ? Qt.ClosedHandCursor : Qt.OpenHandCursor
            }

            DragHandler {
                id: gripDrag
                target: null
                xAxis.enabled: false
                grabPermissions: PointerHandler.TakeOverForbidden
                cursorShape: Qt.ClosedHandCursor
                onTranslationChanged: {
                    if (active) {
                        root.dragOffset = root.clampedDragOffset(translation.y)
                        root.dragMoved(root.clampedDragOffset(translation.y))
                    }
                }
                onActiveChanged: {
                    if (!active)
                        root.dragReleased()
                }
            }
        }

        Rectangle {
            id: typeButton
            objectName: "editorInspectCardTypeButton"
            Layout.preferredHeight: appTheme.layerIconHitSize
            Layout.preferredWidth: typeRow.implicitWidth + 2 * appTheme.spaceSm
            Layout.maximumWidth: header.width - 2 * appTheme.layerIconHitSize - appTheme.spaceLg
            radius: appTheme.controlRadiusSmall
            color: typeMenu.visible || typeArea.containsMouse ? root.colBase : "transparent"
            activeFocusOnTab: true
            Accessible.role: Accessible.ButtonMenu
            Accessible.name: qsTr("Card Type")
            Accessible.description: typeLabelText.text
            Accessible.onPressAction: typeMenu.popup(typeButton, 0, typeButton.height)
            Keys.onPressed: function (event) {
                if (event.key === Qt.Key_Space || event.key === Qt.Key_Return
                        || event.key === Qt.Key_Enter) {
                    typeMenu.popup(typeButton, 0, typeButton.height)
                    event.accepted = true
                }
            }

            Row {
                id: typeRow
                anchors.left: parent.left
                anchors.leftMargin: appTheme.spaceSm
                anchors.verticalCenter: parent.verticalCenter
                spacing: appTheme.spaceXs

                Label {
                    id: typeLabelText
                    objectName: "editorInspectCardTypeLabel"
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth,
                                    typeButton.Layout.maximumWidth - 2 * appTheme.spaceSm
                                    - appTheme.layerIconGlyphSize - appTheme.spaceXs)
                    text: root.typeLabel(root.cardType)
                    elide: Text.ElideRight
                    color: root.colText
                    font.family: theme ? theme.uiFontFamily : appTheme.uiFontFamily
                    font.pixelSize: appTheme.fontSizeBody
                    font.weight: appTheme.fontWeightStrong
                }

                ColorImage {
                    anchors.verticalCenter: parent.verticalCenter
                    width: appTheme.layerIconGlyphSize - 4
                    height: appTheme.layerIconGlyphSize - 4
                    source: "qrc:/panel_icons/chevron-right.svg"
                    sourceSize.width: appTheme.layerIconGlyphSize
                    sourceSize.height: appTheme.layerIconGlyphSize
                    rotation: 90
                    color: root.colMuted
                }
            }

            MouseArea {
                id: typeArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: typeMenu.popup(typeButton, 0, typeButton.height)
            }

            AppContextMenu {
                id: typeMenu
                objectName: "editorInspectCardTypeMenu"
                z: 1100

                Instantiator {
                    model: root.cardsModel ? root.cardsModel.availableTypes : []
                    delegate: AppMenuItem {
                        required property string modelData
                        text: root.typeLabel(modelData)
                        checked: modelData === root.cardType
                        enabled: checked || !root.cardsModel
                                 || root.cardsModel.openTypes.indexOf(modelData) < 0
                        onTriggered: {
                            if (root.cardsModel)
                                root.cardsModel.setCardType(root.cardIndex, modelData)
                        }
                    }
                    onObjectAdded: function (index, object) {
                        typeMenu.insertItem(index, object)
                    }
                    onObjectRemoved: function (index, object) {
                        typeMenu.removeItem(object)
                    }
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
        }

        Label {
            objectName: "editorInspectCardValue"
            visible: root.valueText.length > 0
            text: root.valueText
            color: root.colMuted
            font.family: appTheme.headlineFontFamily
            font.features: { "tnum": 1 }
            font.pixelSize: appTheme.fontSizeCaption
            Layout.rightMargin: appTheme.spaceXs
        }

        Item {
            Layout.preferredWidth: appTheme.layerIconHitSize
            Layout.preferredHeight: appTheme.layerIconHitSize

            EditorLayerIconButton {
                id: collapseButton
                objectName: "editorInspectCardCollapseButton"
                anchors.fill: parent
                iconSrc: "qrc:/panel_icons/chevron-right.svg"
                rotation: root.collapsed ? 90 : -90
                actionName: root.collapsed ? qsTr("Expand Card") : qsTr("Collapse Card")
                idleColor: root.colMuted
                activeColor: root.colText
                onClicked: {
                    if (root.cardsModel)
                        root.cardsModel.setCardCollapsed(root.cardIndex, !root.collapsed)
                }
            }
        }

        Item {
            Layout.preferredWidth: appTheme.layerIconHitSize
            Layout.preferredHeight: appTheme.layerIconHitSize

            EditorLayerIconButton {
                id: closeButton
                objectName: "editorInspectCardCloseButton"
                anchors.fill: parent
                iconSrc: "qrc:/panel_icons/close.svg"
                actionName: qsTr("Close Card")
                idleColor: root.colMuted
                activeColor: root.colText
                onClicked: {
                    if (root.cardsModel)
                        root.cardsModel.removeCard(root.cardIndex)
                }
            }
        }
    }

    Loader {
        id: bodyLoader
        objectName: "editorInspectCardBodyLoader"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: header.bottom
        anchors.leftMargin: appTheme.spaceSm
        anchors.rightMargin: appTheme.spaceSm
        height: root.bodyHeight
        active: !root.collapsed
        visible: active
        sourceComponent: root.scopeCard ? scopeBodyComponent
                                        : (root.cardType === "navigator" ? navigatorBodyComponent
                                                                         : null)
    }

    Component {
        id: navigatorBodyComponent
        EditorInspectNavigatorBody {
            theme: root.theme
            editorSession: root.editorSession
            viewInteraction: root.viewInteraction
            comparison: root.comparison
        }
    }

    Component {
        id: scopeBodyComponent
        EditorInspectScopeBody {
            theme: root.theme
            editorSession: root.editorSession
            plotType: root.cardType
        }
    }
}
