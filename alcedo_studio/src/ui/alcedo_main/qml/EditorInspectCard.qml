import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts
import Alcedo.Main 1.0

// One Inspect card of the editor's left panel (#1379; DESIGN.md "Inspect
// cards"). The header holds the drag grip, the type menu, the A/B switch of a
// scope card in a comparison, an optional value, collapse, and close; the body
// shows the card type. A collapsed card is its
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
    // Whether the card area is on screen; the Detail body renders only then.
    property bool shown: false
    // Height of the body well; the card area sets it.
    property real bodyHeight: appTheme.editorInspectScopeHeight
    // Header value (Navigator zoom, Vectorscope gain); empty shows nothing.
    property string valueText: ""
    // Plot gain of the card (EditorInspectCardsModel); the Vectorscope value toggles it.
    property int gain: 1
    // Side of a comparison the scope card shows ("a" or "b"), and the photo slot it
    // shows now (EditorInspectCardsModel roles source and scopeSlot).
    property string source: "b"
    property int scopeSlot: 0
    // Vertical offset of a grip drag in flight; the card area resets it.
    property real dragOffset: 0
    readonly property bool dragging: gripDrag.active
    readonly property int headerHeight: appTheme.editorInspectHeaderHeight
    readonly property bool scopeCard: root.cardType === "histogram"
                                      || root.cardType === "waveform"
                                      || root.cardType === "rgbParade"
                                      || root.cardType === "vectorscope"
    readonly property bool hasGain: root.cardType === "vectorscope"
    // A scope card picks side A or B while a comparison shows both; the Navigator shows A.
    readonly property bool sourceShown: root.scopeCard && !!root.cardsModel
                                        && root.cardsModel.comparisonActive
    readonly property bool detailCard: root.cardType === "detail"
    readonly property var detailInspector: root.editorSession ? root.editorSession.detailInspector
                                                              : null

    function toggleGain() {
        if (root.cardsModel)
            root.cardsModel.setCardGain(root.cardIndex, root.gain === 2 ? 1 : 2)
    }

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

        SegmentedCardSwitcher {
            id: sourceSwitch
            objectName: "editorInspectCardSourceSwitch"
            visible: root.sourceShown
            Layout.preferredWidth: 2 * appTheme.layerIconHitSize
            Layout.preferredHeight: appTheme.layerIconHitSize
            Layout.rightMargin: appTheme.spaceXs
            trackInset: 2
            segmentHeight: 0
            titlePixelSize: appTheme.fontSizeMicro
            trackColor: root.colBase
            trackBorderColor: root.colCardBorder
            textColor: root.colText
            entries: [
                { label: qsTr("A"), value: "a" },
                { label: qsTr("B"), value: "b" }
            ]
            currentValue: root.source
            Accessible.role: Accessible.Grouping
            Accessible.name: qsTr("Comparison Side")
            onSelected: function (index, value) {
                if (root.cardsModel)
                    root.cardsModel.setCardSource(root.cardIndex, value)
            }
        }

        // Detail card (#1490): while on, the Navigator moves the region of the card.
        Item {
            visible: root.detailCard
            Layout.preferredWidth: appTheme.layerIconHitSize
            Layout.preferredHeight: appTheme.layerIconHitSize

            EditorLayerIconButton {
                id: locateButton
                objectName: "editorInspectCardLocateButton"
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

        Label {
            id: valueLabel
            objectName: "editorInspectCardValue"
            visible: root.valueText.length > 0
            text: root.valueText
            color: valueArea.containsMouse || valueLabel.activeFocus ? root.colText : root.colMuted
            font.family: appTheme.headlineFontFamily
            font.features: { "tnum": 1 }
            font.pixelSize: appTheme.fontSizeCaption
            Layout.rightMargin: appTheme.spaceXs
            // The Vectorscope gain is a button: a click toggles 1x and 2x.
            activeFocusOnTab: root.hasGain
            Accessible.role: root.hasGain ? Accessible.Button : Accessible.StaticText
            Accessible.name: root.hasGain ? qsTr("Gain") : text
            Accessible.description: text
            Accessible.onPressAction: {
                if (root.hasGain)
                    root.toggleGain()
            }
            Keys.onPressed: function (event) {
                if (root.hasGain && (event.key === Qt.Key_Space || event.key === Qt.Key_Return
                                     || event.key === Qt.Key_Enter)) {
                    root.toggleGain()
                    event.accepted = true
                }
            }

            MouseArea {
                id: valueArea
                anchors.fill: parent
                anchors.margins: -appTheme.spaceXs
                enabled: root.hasGain
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: root.toggleGain()
            }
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
                                        : (root.cardType === "navigator"
                                           ? navigatorBodyComponent
                                           : (root.detailCard ? detailBodyComponent : null))
    }

    Component {
        id: detailBodyComponent
        EditorInspectDetailBody {
            theme: root.theme
            editorSession: root.editorSession
            shown: root.shown
        }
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
            gain: root.gain
            slot: root.scopeSlot
        }
    }
}
