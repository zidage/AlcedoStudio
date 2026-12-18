import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Shapes
import Alcedo.Main 1.0

// One area of Inspect cards (#1379; DESIGN.md "Inspect cards"): the card area at
// the top of the editor's left panel (dock "rail", up to three cards) or the top
// of the adjustment panel (dock "adjustments", up to two cards, #1588). Both
// areas show the rows of one EditorInspectCardsModel (editorSession.inspectCards,
// a global setting); each shows the cards of its dock.
//
// Heights: the area takes the full height of its cards; nothing shrinks. A scope
// well is editorInspectScopeHeight high, the Vectorscope well is square, and the
// Navigator well takes the photograph's aspect. All follow the area width.
//
// Drag: the grip reorders a card inside its area. Past the area, a ghost of the
// header follows the pointer, and over the other area (peer) the card lands
// there. Each area tells the model whether it is on screen (shown); the model
// computes the expanded cards of the shown areas and runs the scope while one is.
Item {
    id: root
    objectName: "editorInspectCards"

    property var theme: null
    property var editorSession: null
    // The viewport's EditorInteractionController and the comparison, for the Navigator.
    property var viewInteraction: null
    property var comparison: null
    // Whether the card area is on screen; its host sets it.
    property bool shown: false
    // "rail" or "adjustments" (EditorInspectCardsModel::kDockRail / kDockAdjustments).
    property string dock: "rail"
    // The card area of the other dock; a card dragged over it moves there.
    property Item peer: null
    // A card of the peer is being dragged (the empty area then shows its drop slot), and
    // the position among this area's cards where it lands; -1 when it is not over the area.
    property bool incomingDrag: false
    property int incomingDropPosition: -1

    readonly property var cardsModel: editorSession && editorSession.inspectCards
                                      ? editorSession.inspectCards : null
    readonly property bool railDock: root.dock === "rail"
    readonly property int cardGap: appTheme.spaceSm
    readonly property bool canAddCard: root.railDock && root.cardsModel
                                       ? root.cardsModel.canAddCard : false
    readonly property int dockCount: root.cardsModel
                                     ? (root.railDock ? root.cardsModel.railCount
                                                      : root.cardsModel.dockedCount) : 0
    readonly property int dockCapacity: root.cardsModel ? root.cardsModel.dockCapacity(root.dock)
                                                        : 0
    // A card of the peer may land here: the dock has room.
    readonly property bool acceptsIncoming: root.dockCount < root.dockCapacity
    // The dashed slot an empty area shows while a card of the peer is dragged.
    readonly property bool dropSlotShown: root.incomingDrag && root.acceptsIncoming
                                          && root.dockCount === 0

    readonly property color colText: theme ? theme.colText : appTheme.textColor
    readonly property color colMuted: theme ? theme.colTextMuted : appTheme.textMutedColor

    // Height of the cards of this dock, their gaps, the Add row, and the drop slot.
    readonly property real contentHeight: {
        var total = 0
        var shownCards = 0
        for (var i = 0; i < cardRepeater.count; ++i) {
            var card = cardRepeater.itemAt(i)
            if (card && card.visible) {
                total += card.implicitHeight
                ++shownCards
            }
        }
        var rows = shownCards + (root.canAddCard ? 1 : 0) + (root.dropSlotShown ? 1 : 0)
        if (root.canAddCard)
            total += appTheme.editorInspectHeaderHeight
        if (root.dropSlotShown)
            total += appTheme.editorInspectHeaderHeight
        if (rows > 1)
            total += (rows - 1) * root.cardGap
        return total
    }
    // The Vectorscope well is square: its plot circle spans the width of the card.
    readonly property real vectorscopeBodyHeight: Math.max(appTheme.editorInspectScopeHeight,
                                                           root.width - 2 * appTheme.spaceSm)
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

    // Grip drag in flight: the model row of the card being moved, its type, the position
    // among this area's cards where it lands (-1 outside the area), whether the pointer
    // left the area, and the pointer in scene coordinates.
    property int dragFrom: -1
    property int dragTarget: -1
    property string dragType: ""
    property bool dragOutside: false
    property point dragScenePosition: Qt.point(0, 0)

    implicitHeight: root.contentHeight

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

    function syncAreaShown() {
        if (root.cardsModel)
            root.cardsModel.setAreaShown(root.dock, root.shown)
    }

    // The cards of this dock in their order, leaving out the model row skipRow.
    function dockCards(skipRow) {
        var cards = []
        for (var i = 0; i < cardRepeater.count; ++i) {
            var card = cardRepeater.itemAt(i)
            if (i !== skipRow && card && card.visible)
                cards.push(card)
        }
        return cards
    }

    // The position of the model row among the cards of this dock.
    function dockPositionOf(row) {
        var position = 0
        for (var i = 0; i < row && i < cardRepeater.count; ++i) {
            var card = cardRepeater.itemAt(i)
            if (card && card.visible)
                ++position
        }
        return position
    }

    // The position a card lands at: the count of the other cards of this dock whose
    // center is above centerY.
    function dropTargetFor(fromRow, centerY) {
        var target = 0
        var cards = root.dockCards(fromRow)
        for (var i = 0; i < cards.length; ++i) {
            if (cards[i].y + cards[i].height / 2 < centerY)
                ++target
        }
        return target
    }

    // Where a card of the peer dragged to scenePosition lands here; -1 when the area
    // is not on screen, is full, or the pointer is not over it.
    function incomingPositionAt(scenePosition) {
        if (!root.visible || !root.shown || !root.acceptsIncoming)
            return -1
        var local = root.mapFromItem(null, scenePosition.x, scenePosition.y)
        var slack = appTheme.editorInspectHeaderHeight
        if (local.x < 0 || local.x > root.width || local.y < -root.cardGap
                || local.y > Math.max(root.height, appTheme.editorInspectHeaderHeight) + slack)
            return -1
        return root.dropTargetFor(-1, local.y)
    }

    function containsScenePoint(scenePosition) {
        var local = root.mapFromItem(null, scenePosition.x, scenePosition.y)
        return local.x >= 0 && local.x <= root.width
    }

    function dropIndicatorY(target, skipRow) {
        var others = root.dockCards(skipRow)
        if (others.length === 0)
            return 0
        if (target < others.length)
            return others[target].y - root.cardGap / 2 - 1
        var last = others[others.length - 1]
        return last.y + last.height + root.cardGap / 2 - 1
    }

    function moveDrag(card, row, offset, scenePosition) {
        root.dragFrom = row
        root.dragType = card.cardType
        root.dragScenePosition = scenePosition
        // Past the area the other dock shows where the card can land; the two areas
        // never share a column, so the pointer is over one of them at most.
        const outside = !root.containsScenePoint(scenePosition)
        var peerPosition = -1
        if (root.peer) {
            root.peer.incomingDrag = outside
            peerPosition = outside ? root.peer.incomingPositionAt(scenePosition) : -1
            root.peer.incomingDropPosition = peerPosition
        }
        root.dragOutside = outside
        card.dragOutside = root.dragOutside
        card.dragOffset = root.dragOutside ? 0 : offset
        root.dragTarget = root.dragOutside
                          ? -1 : root.dropTargetFor(row, card.y + offset + card.height / 2)
    }

    function endDrag(card) {
        const from = root.dragFrom
        const to = root.dragTarget
        const peerPosition = root.peer ? root.peer.incomingDropPosition : -1
        card.dragOffset = 0
        card.dragOutside = false
        root.dragFrom = -1
        root.dragTarget = -1
        root.dragType = ""
        root.dragOutside = false
        if (root.peer) {
            root.peer.incomingDrag = false
            root.peer.incomingDropPosition = -1
        }
        if (!root.cardsModel || from < 0)
            return
        if (root.peer && peerPosition >= 0)
            root.cardsModel.moveCardTo(from, root.peer.dock, peerPosition)
        else if (to >= 0 && to !== root.dockPositionOf(from))
            root.cardsModel.moveCardTo(from, root.dock, to)
    }

    onShownChanged: root.syncAreaShown()
    onCardsModelChanged: root.syncAreaShown()
    Component.onCompleted: root.syncAreaShown()
    Component.onDestruction: {
        if (root.cardsModel)
            root.cardsModel.setAreaShown(root.dock, false)
    }

    Item {
        id: cardsContent
        objectName: "editorInspectCardsContent"
        anchors.fill: parent

        Column {
            id: cardColumn
            width: cardsContent.width
            spacing: root.cardGap

            Repeater {
                id: cardRepeater
                model: root.cardsModel

                delegate: EditorInspectCard {
                    id: cardDelegate
                    required property int index
                    // The roles of the row: cardType, collapsed, gain, source, scopeSlot, dock.
                    required property var model

                    // Both areas show the rows of one model; this one shows its dock. The row
                    // of a card in the other dock is a hidden header without a body, so each
                    // plot exists once.
                    readonly property bool inDock: cardDelegate.model.dock === root.dock
                    visible: cardDelegate.inDock
                    bodyLoaded: cardDelegate.inDock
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
                    bodyHeight: cardDelegate.cardType === "vectorscope"
                                ? root.vectorscopeBodyHeight
                                : (cardDelegate.scopeCard ? appTheme.editorInspectScopeHeight
                                                          : root.navigatorBodyHeight)

                    onDragMoved: function (offset, scenePosition) {
                        root.moveDrag(cardDelegate, cardDelegate.index, offset, scenePosition)
                    }
                    onDragReleased: root.endDrag(cardDelegate)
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

            // Where a card of the other dock lands while this area has no card (#1588):
            // the dashed outline of the Add row, filled while the pointer is over it.
            Shape {
                id: dropSlot
                objectName: "editorInspectDropSlot"
                visible: root.dropSlotShown
                width: cardColumn.width
                height: appTheme.editorInspectHeaderHeight
                preferredRendererType: Shape.CurveRenderer

                ShapePath {
                    fillColor: root.incomingDropPosition >= 0
                               ? appTheme.buttonHoveredFillColor : "transparent"
                    strokeColor: root.incomingDropPosition >= 0
                                 ? root.colText
                                 : Qt.rgba(root.colMuted.r, root.colMuted.g, root.colMuted.b, 0.5)
                    strokeWidth: 1
                    strokeStyle: ShapePath.DashLine
                    dashPattern: [4, 3]

                    PathRectangle {
                        x: 0.5
                        y: 0.5
                        width: Math.max(0, dropSlot.width - 1)
                        height: Math.max(0, dropSlot.height - 1)
                        radius: theme ? theme.panelRadius : appTheme.panelRadius
                    }
                }
            }
        }

        // Where the dragged card lands: a card of this area moved inside it, or a card
        // of the other dock over it.
        Rectangle {
            id: dropIndicator
            objectName: "editorInspectDropIndicator"
            readonly property bool localTarget: root.dragFrom >= 0 && root.dragTarget >= 0
                                                && root.dragTarget
                                                   !== root.dockPositionOf(root.dragFrom)
            readonly property bool incomingTarget: root.incomingDropPosition >= 0
                                                   && root.dockCount > 0
            visible: dropIndicator.localTarget || dropIndicator.incomingTarget
            x: appTheme.spaceSm
            y: !visible ? 0
                        : Math.max(0, dropIndicator.localTarget
                                      ? root.dropIndicatorY(root.dragTarget, root.dragFrom)
                                      : root.dropIndicatorY(root.incomingDropPosition, -1))
            width: cardColumn.width - 2 * appTheme.spaceSm
            height: 2
            radius: 1
            color: root.colText
            z: 3
        }
    }

    // The header of the dragged card, at the pointer, while the drag is past the area.
    // It sits in the window overlay so the clipped panels do not cut it.
    Rectangle {
        id: dragGhost
        objectName: "editorInspectDragGhost"
        parent: root.Overlay.overlay
        visible: root.dragFrom >= 0 && root.dragOutside && parent !== null
        enabled: false
        x: root.dragScenePosition.x - appTheme.spaceLg
        y: root.dragScenePosition.y - height / 2
        z: 1000
        width: Math.min(cardColumn.width, ghostRow.implicitWidth + 2 * appTheme.spaceSm)
        height: appTheme.editorInspectHeaderHeight
        radius: theme ? theme.panelRadius : appTheme.panelRadius
        color: theme ? theme.colCardSurface : appTheme.cardSurfaceColor
        border.width: 1
        border.color: root.colMuted

        Row {
            id: ghostRow
            anchors.left: parent.left
            anchors.leftMargin: appTheme.spaceXs
            anchors.verticalCenter: parent.verticalCenter
            spacing: appTheme.spaceXs

            ColorImage {
                anchors.verticalCenter: parent.verticalCenter
                width: appTheme.layerIconGlyphSize
                height: appTheme.layerIconGlyphSize
                source: "qrc:/panel_icons/grip-vertical.svg"
                sourceSize.width: appTheme.layerIconGlyphSize
                sourceSize.height: appTheme.layerIconGlyphSize
                color: root.colText
            }

            Label {
                anchors.verticalCenter: parent.verticalCenter
                text: root.typeLabel(root.dragType)
                color: root.colText
                font.family: theme ? theme.uiFontFamily : appTheme.uiFontFamily
                font.pixelSize: appTheme.fontSizeBody
                font.weight: appTheme.fontWeightStrong
            }
        }
    }
}
