import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Shapes
import Alcedo.Main 1.0

// Inspect card area at the top of the editor's left panel (#1379; DESIGN.md
// "Inspect cards"). Up to three cards, each type on one card; the layout lives
// in EditorInspectCardsModel (editorSession.inspectCards), a global setting.
//
// Heights: the area takes its cards' height, up to availableHeight. When that
// is short, the expanded scope cards shrink first (editorInspectScopeHeight down
// to editorInspectScopeHeightMin), and then the area scrolls.
//
// This item owns the scope controller's visualActive: the scope runs while the
// area is shown and the session has an image. The model's scope mask names the
// plots of the expanded cards.
Item {
    id: root
    objectName: "editorInspectCards"

    property var theme: null
    property var editorSession: null
    // The viewport's EditorInteractionController and the comparison, for the Navigator.
    property var viewInteraction: null
    property var comparison: null
    // Whether the card area is on screen; the rail sets it.
    property bool shown: false
    // Tallest the area may be; the rail leaves the page its minimum below it.
    property real availableHeight: 0

    readonly property var cardsModel: editorSession && editorSession.inspectCards
                                      ? editorSession.inspectCards : null
    readonly property var scopeController: editorSession ? editorSession.scopeController : null
    readonly property bool visualActive: root.shown && !!root.editorSession
                                         && !!root.editorSession.hasImage
    readonly property int cardGap: appTheme.spaceSm
    readonly property bool canAddCard: root.cardsModel ? root.cardsModel.canAddCard : false

    readonly property color colText: theme ? theme.colText : appTheme.textColor
    readonly property color colMuted: theme ? theme.colTextMuted : appTheme.textMutedColor

    // Heights of the cards without the scope bodies, and the count of expanded scope cards.
    readonly property int expandedScopeCount: {
        var count = 0
        for (var i = 0; i < cardRepeater.count; ++i) {
            var card = cardRepeater.itemAt(i)
            if (card && !card.collapsed && card.scopeCard)
                ++count
        }
        return count
    }
    readonly property real fixedHeight: {
        var total = 0
        for (var i = 0; i < cardRepeater.count; ++i) {
            var card = cardRepeater.itemAt(i)
            if (!card)
                continue
            total += card.headerHeight
            if (!card.collapsed)
                total += appTheme.spaceSm + (card.scopeCard ? 0 : card.bodyHeight)
        }
        if (cardRepeater.count > 1)
            total += (cardRepeater.count - 1) * root.cardGap
        if (root.canAddCard)
            total += (cardRepeater.count > 0 ? root.cardGap : 0) + appTheme.editorInspectHeaderHeight
        return total
    }
    readonly property real scopeBodyHeight: {
        if (root.expandedScopeCount === 0)
            return appTheme.editorInspectScopeHeight
        var share = Math.floor((root.availableHeight - root.fixedHeight) / root.expandedScopeCount)
        return Math.max(appTheme.editorInspectScopeHeightMin,
                        Math.min(appTheme.editorInspectScopeHeight, share))
    }
    // The Navigator well takes the photograph's aspect, up to editorInspectNavigatorHeightMax.
    readonly property real navigatorBodyHeight: {
        const ic = root.viewInteraction
        const w = ic ? ic.renderReferenceWidth : 0
        const h = ic ? ic.renderReferenceHeight : 0
        const maxHeight = appTheme.editorInspectNavigatorHeightMax
        if (w <= 0 || h <= 0)
            return maxHeight
        const imageWidth = root.width - 2 * appTheme.spaceSm - 2 * appTheme.spaceXs
        return Math.min(maxHeight, Math.round(imageWidth * h / w + 2 * appTheme.spaceXs))
    }
    // Header value of the Navigator: the zoom of the view, as the viewport readout.
    readonly property string navigatorValueText: {
        const ic = root.viewInteraction
        if (!ic || !root.editorSession || !root.editorSession.hasImage)
            return ""
        return ic.zoom > 1.0001 ? qsTr("%1%").arg(Math.round(ic.trueZoom * 100)) : qsTr("FIT")
    }
    readonly property real contentHeight: root.fixedHeight
                                          + root.expandedScopeCount * root.scopeBodyHeight

    // Grip drag in flight: the card being moved and the index it lands at.
    property int dragFrom: -1
    property int dragTarget: -1

    implicitHeight: Math.max(0, Math.min(root.contentHeight, root.availableHeight))

    // Names of the card types, for the card headers and both menus.
    function typeLabel(type) {
        switch (type) {
        case "navigator": return qsTr("Navigator")
        case "histogram": return qsTr("Histogram")
        case "waveform": return qsTr("Waveform")
        case "rgbParade": return qsTr("RGB Parade")
        case "vectorscope": return qsTr("Vectorscope")
        default: return type
        }
    }

    function syncVisualActive() {
        if (root.scopeController)
            root.scopeController.visualActive = root.visualActive
    }

    // The index the dragged card lands at: the count of the other cards whose
    // center is above the dragged card's center.
    function dropTargetFor(fromIndex, centerY) {
        var target = 0
        for (var i = 0; i < cardRepeater.count; ++i) {
            if (i === fromIndex)
                continue
            var card = cardRepeater.itemAt(i)
            if (card && card.y + card.height / 2 < centerY)
                ++target
        }
        return target
    }

    function dropIndicatorY() {
        var others = []
        for (var i = 0; i < cardRepeater.count; ++i) {
            if (i !== root.dragFrom && cardRepeater.itemAt(i))
                others.push(cardRepeater.itemAt(i))
        }
        if (others.length === 0)
            return 0
        if (root.dragTarget < others.length)
            return others[root.dragTarget].y - root.cardGap / 2 - 1
        var last = others[others.length - 1]
        return last.y + last.height + root.cardGap / 2 - 1
    }

    onVisualActiveChanged: root.syncVisualActive()
    onScopeControllerChanged: root.syncVisualActive()
    Component.onCompleted: root.syncVisualActive()
    Component.onDestruction: {
        if (root.scopeController)
            root.scopeController.visualActive = false
    }

    Flickable {
        id: cardsFlick
        objectName: "editorInspectCardsFlick"
        anchors.fill: parent
        clip: true
        contentWidth: width
        contentHeight: root.contentHeight
        interactive: root.contentHeight > height + 0.5 && root.dragFrom < 0
        boundsBehavior: Flickable.StopAtBounds

        ScrollBar.vertical: AlcedoScrollBar {}

        Column {
            id: cardColumn
            width: cardsFlick.width
            spacing: root.cardGap

            Repeater {
                id: cardRepeater
                model: root.cardsModel

                delegate: EditorInspectCard {
                    id: cardDelegate
                    required property int index
                    // The roles of the row: cardType, collapsed, gain, source, scopeSlot.
                    required property var model

                    width: cardColumn.width
                    cardType: cardDelegate.model.cardType
                    collapsed: cardDelegate.model.collapsed
                    theme: root.theme
                    editorSession: root.editorSession
                    cardsModel: root.cardsModel
                    viewInteraction: root.viewInteraction
                    comparison: root.comparison
                    gain: cardDelegate.model.gain
                    source: cardDelegate.model.source
                    scopeSlot: cardDelegate.model.scopeSlot
                    valueText: cardDelegate.cardType === "navigator"
                               ? root.navigatorValueText
                               : (cardDelegate.cardType === "vectorscope"
                                  ? qsTr("%1×").arg(cardDelegate.model.gain) : "")
                    cardIndex: index
                    typeLabel: root.typeLabel
                    bodyHeight: cardDelegate.scopeCard ? root.scopeBodyHeight
                                                       : root.navigatorBodyHeight

                    onDragMoved: function (offset) {
                        root.dragFrom = cardDelegate.index
                        root.dragTarget = root.dropTargetFor(cardDelegate.index,
                                                             cardDelegate.y + offset
                                                             + cardDelegate.height / 2)
                    }
                    onDragReleased: {
                        const from = root.dragFrom
                        const to = root.dragTarget
                        cardDelegate.dragOffset = 0
                        root.dragFrom = -1
                        root.dragTarget = -1
                        if (root.cardsModel && from >= 0 && to >= 0 && from !== to)
                            root.cardsModel.moveCard(from, to)
                    }
                }
            }

            Item {
                id: addRow
                objectName: "editorInspectAddCard"
                visible: root.canAddCard
                width: cardColumn.width
                height: appTheme.editorInspectHeaderHeight
                activeFocusOnTab: true
                Accessible.role: Accessible.ButtonMenu
                Accessible.name: qsTr("Add Card")
                Accessible.onPressAction: addMenu.popup(addRow, 0, addRow.height)
                Keys.onPressed: function (event) {
                    if (event.key === Qt.Key_Space || event.key === Qt.Key_Return
                            || event.key === Qt.Key_Enter) {
                        addMenu.popup(addRow, 0, addRow.height)
                        event.accepted = true
                    }
                }

                // The Add outline is dashed; Rectangle draws solid borders only.
                Shape {
                    anchors.fill: parent
                    preferredRendererType: Shape.CurveRenderer

                    ShapePath {
                        fillColor: addArea.containsMouse || addMenu.visible
                                   ? appTheme.buttonHoveredFillColor : "transparent"
                        strokeColor: Qt.rgba(root.colMuted.r, root.colMuted.g, root.colMuted.b, 0.5)
                        strokeWidth: 1
                        strokeStyle: ShapePath.DashLine
                        dashPattern: [4, 3]

                        PathRectangle {
                            x: 0.5
                            y: 0.5
                            width: Math.max(0, addRow.width - 1)
                            height: Math.max(0, addRow.height - 1)
                            radius: theme ? theme.panelRadius : appTheme.panelRadius
                        }
                    }
                }

                Row {
                    anchors.centerIn: parent
                    spacing: appTheme.spaceXs

                    ColorImage {
                        anchors.verticalCenter: parent.verticalCenter
                        width: appTheme.layerIconGlyphSize - 3
                        height: appTheme.layerIconGlyphSize - 3
                        source: "qrc:/panel_icons/plus.svg"
                        sourceSize.width: appTheme.layerIconGlyphSize
                        sourceSize.height: appTheme.layerIconGlyphSize
                        color: addArea.containsMouse ? root.colText : root.colMuted
                    }

                    Label {
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("Add")
                        color: addArea.containsMouse ? root.colText : root.colMuted
                        font.family: theme ? theme.uiFontFamily : appTheme.uiFontFamily
                        font.pixelSize: appTheme.fontSizeBody
                    }
                }

                MouseArea {
                    id: addArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: addMenu.popup(addRow, 0, addRow.height)
                }

                AppContextMenu {
                    id: addMenu
                    objectName: "editorInspectAddCardMenu"
                    z: 1100

                    Instantiator {
                        model: root.cardsModel ? root.cardsModel.availableTypes : []
                        delegate: AppMenuItem {
                            required property string modelData
                            text: root.typeLabel(modelData)
                            enabled: !root.cardsModel
                                     || root.cardsModel.openTypes.indexOf(modelData) < 0
                            onTriggered: {
                                if (root.cardsModel)
                                    root.cardsModel.addCard(modelData)
                            }
                        }
                        onObjectAdded: function (index, object) {
                            addMenu.insertItem(index, object)
                        }
                        onObjectRemoved: function (index, object) {
                            addMenu.removeItem(object)
                        }
                    }
                }
            }
        }

        Rectangle {
            id: dropIndicator
            objectName: "editorInspectDropIndicator"
            visible: root.dragFrom >= 0 && root.dragTarget >= 0 && root.dragTarget !== root.dragFrom
            x: appTheme.spaceSm
            y: visible ? Math.max(0, root.dropIndicatorY()) : 0
            width: cardColumn.width - 2 * appTheme.spaceSm
            height: 2
            radius: 1
            color: root.colText
            z: 3
        }
    }
}
