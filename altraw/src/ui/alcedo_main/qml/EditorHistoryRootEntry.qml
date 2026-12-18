import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts

// The graph root of the transaction timeline (#1324): the state with no
// adjustments, below the oldest commit. It is the ListView footer, not a model
// row, because the root is not a commit. It is the checked-out row when the
// working head has no commit; otherwise a click moves the head back to it
// (EditorHistoryModel::moveHeadToRoot), and the later commits become redo rows.
// Same row language as EditorHistoryTransactionEntry (DESIGN.md, Git-graph
// timeline).
Item {
    id: root
    objectName: "editorHistoryRootEntry"

    property var theme: null
    property var editorSession: null
    property var historyModel: null
    // Space above the row; the rail continues through it from the oldest commit.
    property int topGap: 0
    property bool connectAbove: false
    // The tooltip of the move: what it does, and the warning line.
    property string moveText: ""
    property string moveWarning: ""

    readonly property color colText: theme ? theme.colText : appTheme.textColor
    readonly property color colMuted: theme ? theme.colTextMuted : appTheme.textMutedColor
    readonly property color colCardSurface: theme ? theme.colCardSurface : appTheme.cardSurfaceColor
    readonly property color colCardBorder: theme ? theme.colCardBorder : appTheme.cardBorderColor

    readonly property int rowTopPadding: appTheme.spaceXs
    readonly property int rowBottomPadding: appTheme.spaceSm
    readonly property real titleRowHeight: Math.max(appTheme.lineHeightTitle,
                                                    titleLabel.implicitHeight)

    readonly property bool current: !!root.historyModel
                                    && String(root.historyModel.activeVersionHeadCommit || "")
                                       .length === 0
    readonly property bool canMove: !root.current && !!root.editorSession
                                    && root.editorSession.actions.canMoveHead === true

    function activateMove() {
        if (root.canMove && root.historyModel)
            root.historyModel.moveHeadToRoot()
    }

    height: topGap + rowTopPadding + titleRowHeight + rowBottomPadding

    EditorHistoryCommitGraphNode {
        id: graphCell
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        current: root.current
        rootCommit: true
        future: false
        connectAbove: root.connectAbove
        connectBelow: false
        nodeCenterY: root.topGap + root.rowTopPadding + root.titleRowHeight / 2
        lineColor: root.colCardBorder
        inkColor: root.colText
        mutedInkColor: root.colMuted
    }

    Rectangle {
        id: rootCard
        objectName: "editorHistoryRootCard"
        anchors.left: graphCell.right
        anchors.leftMargin: appTheme.spaceXs
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.topMargin: root.topGap
        anchors.bottom: parent.bottom
        radius: appTheme.controlRadiusSmall
        color: root.current
               ? root.colCardSurface
               : (rootMouseArea.containsMouse && root.canMove ? appTheme.hoverColor
                                                               : "transparent")
        border.width: 1
        border.color: root.current ? root.colText : "transparent"
        activeFocusOnTab: true
        Accessible.role: Accessible.ListItem
        Accessible.name: titleLabel.text
        Accessible.description: root.canMove ? root.moveText + " " + root.moveWarning : ""
        Keys.onEnterPressed: function (event) {
            root.activateMove()
            event.accepted = true
        }
        Keys.onReturnPressed: function (event) {
            root.activateMove()
            event.accepted = true
        }
        Keys.onSpacePressed: function (event) {
            root.activateMove()
            event.accepted = true
        }

        MouseArea {
            id: rootMouseArea
            objectName: "editorHistoryRootMouseArea"
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: root.canMove ? Qt.PointingHandCursor : Qt.ArrowCursor
            onClicked: root.activateMove()
        }

        Label {
            id: titleLabel
            objectName: "editorHistoryRootTitle"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.leftMargin: appTheme.spaceSm
            anchors.rightMargin: appTheme.spaceSm
            anchors.topMargin: root.rowTopPadding
            height: root.titleRowHeight
            text: qsTr("No Adjustments")
            color: root.colText
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
            font.family: appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeBody
            font.weight: appTheme.fontWeightStrong
        }

        ToolTip {
            id: moveTip
            visible: rootMouseArea.containsMouse && root.canMove && root.moveText.length > 0
            delay: 500
            y: rootCard.height + appTheme.spaceXs
            contentItem: Column {
                spacing: appTheme.spaceXs

                Label {
                    width: Math.min(236, implicitWidth)
                    text: root.moveText
                    color: moveTip.palette.toolTipText
                    font: moveTip.font
                    wrapMode: Text.Wrap
                }

                Row {
                    visible: root.moveWarning.length > 0
                    spacing: appTheme.spaceXs

                    ColorImage {
                        y: 2
                        width: 14
                        height: 14
                        source: "qrc:/panel_icons/alert-triangle.svg"
                        sourceSize.width: 14
                        sourceSize.height: 14
                        color: appTheme.dangerColor
                    }

                    Label {
                        width: Math.min(218, implicitWidth)
                        text: root.moveWarning
                        color: appTheme.dangerColor
                        font: moveTip.font
                        wrapMode: Text.Wrap
                    }
                }
            }
        }
    }
}
