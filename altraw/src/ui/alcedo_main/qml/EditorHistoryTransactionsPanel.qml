import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts
import Alcedo.Main 1.0

// Transaction timeline for the editor's active Version, drawn as a Git graph:
// a continuous commit-graph rail with state-driven nodes and flat, airy rows
// (EditorHistoryTransactionEntry + EditorHistoryCommitGraphNode). The rail
// owns the typed model and only supplies the panel with the session-facing
// actions. List scroll is restorable from the rail across Loader teardown
// (Phase 7A R6).
//
// Root (#1324): the toolbar's root menu offers "Back to root" (a head move to the
// state with no adjustments; no commit is written, the later commits become redo
// rows) and "Fork new version from root". The list footer is the root row,
// "No Adjustments", which a click also moves the head to.
Item {
    id: root
    objectName: "editorHistoryPageBody"

    property var theme: null
    property var editorSession: null
    property var historyModel: null
    property string statusMessage: ""
    property Item blurSource: null
    // False while Version changes are refused (recovery pending, or the policy
    // refuses checkout); the rail passes its own value.
    property bool versionCheckoutEnabled: true

    readonly property color colText: theme ? theme.colText : appTheme.textColor
    readonly property color colMuted: theme ? theme.colTextMuted : appTheme.textMutedColor
    readonly property color colCardSurface: theme ? theme.colCardSurface : appTheme.cardSurfaceColor
    readonly property color colCardBorder: theme ? theme.colCardBorder : appTheme.cardBorderColor

    // Git-graph rows breathe: entries own their height; the list supplies the
    // inter-row gap the graph rail paints through.
    readonly property int listRowGap: appTheme.spaceMd

    readonly property bool headAtRoot: !root.historyModel
                                       || String(root.historyModel.activeVersionHeadCommit || "")
                                          .length === 0
    readonly property bool canMoveHeadToRoot: !root.headAtRoot && !!root.editorSession
                                              && root.editorSession.actions.canMoveHead === true
    // Same condition as the Versions panel's fork-from-root action.
    readonly property bool canForkFromRoot: root.versionCheckoutEnabled && !!root.editorSession
                                            && root.editorSession.actions.canCheckoutVersion === true
                                            && root.editorSession.actions.canCreateRootVersion === true
    // One text for the root menu item and the root row: the move and its warning.
    readonly property string backToRootText:
        qsTr("Moves this Version back to the state with no adjustments. Redo brings the later edits back.")
    readonly property string backToRootWarning:
        qsTr("After a new change, a Version switch, or closing the photo, the earlier edits cannot be restored.")

    function forkFromRoot() {
        if (!root.historyModel || !root.canForkFromRoot)
            return
        root.historyModel.createRootVersion(
            root.historyModel.defaultVersionName(qsTr("Version %1")))
    }

    // Exposed for the rail: scroll lives on the ListView; the rail stores the
    // value outside this body so reactivation restores the prior viewport.
    readonly property real listContentY: historyList ? historyList.contentY : 0

    function restoreListContentY(y) {
        if (!historyList)
            return
        historyList.restoringContentY = true
        historyList.preservedContentY = Math.max(0, Number(y || 0))
        Qt.callLater(function () {
            if (!historyList)
                return
            var maxY = Math.max(0, historyList.contentHeight - historyList.height)
            historyList.contentY = Math.max(0, Math.min(historyList.preservedContentY, maxY))
            historyList.restoringContentY = false
        })
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: appTheme.spaceLg
        spacing: appTheme.spaceMd

        RowLayout {
            objectName: "editorHistoryPanelHeader"
            Layout.fillWidth: true
            spacing: appTheme.spaceSm

            ColumnLayout {
                Layout.fillWidth: true
                spacing: appTheme.spaceXs

                Label {
                    objectName: "editorHistoryVersionsPanelTitle"
                    Layout.fillWidth: true
                    text: qsTr("Edit History")
                    color: root.colText
                    font.family: appTheme.uiFontFamily
                    font.pixelSize: appTheme.fontSizeSection
                    font.weight: appTheme.fontWeightHeading
                }

                Label {
                    objectName: "editorHistoryActiveVersionLabel"
                    Layout.fillWidth: true
                    // Checked-out Version identity only — no transaction count.
                    text: {
                        var name = root.historyModel
                                   ? String(root.historyModel.activeVersionDisplayName || "")
                                   : ""
                        return name.length > 0 ? qsTr("Version: %1").arg(name)
                                               : qsTr("Version: —")
                    }
                    color: root.colMuted
                    wrapMode: Text.Wrap
                    font.family: appTheme.uiFontFamily
                    font.pixelSize: appTheme.fontSizeCaption
                }
            }
        }

        RowLayout {
            objectName: "editorHistoryToolbar"
            Layout.fillWidth: true
            spacing: appTheme.spaceXs

            IconActionButton {
                objectName: "editorHistoryUndoButton"
                compact: true
                enabled: root.editorSession && root.editorSession.actions.canUndo
                iconSrc: "qrc:/panel_icons/reset.svg"
                iconColorDefault: root.colMuted
                iconColorMuted: root.colMuted
                fillIdle: root.colCardSurface
                fillHover: appTheme.buttonHoveredFillColor
                fillPressed: appTheme.buttonPressedFillColor
                fillSelected: appTheme.buttonSelectedFillColor
                focusRingColor: root.colText
                actionName: qsTr("Undo edit")
                toolTipText: ShortcutRegistry.decorateTooltip(qsTr("Undo edit"),
                                                              "editor.undo")
                onClicked: root.historyModel.undo()
            }

            IconActionButton {
                objectName: "editorHistoryRedoButton"
                compact: true
                enabled: root.editorSession && root.editorSession.actions.canRedo
                iconSrc: "qrc:/panel_icons/retry.svg"
                iconColorDefault: root.colMuted
                iconColorMuted: root.colMuted
                fillIdle: root.colCardSurface
                fillHover: appTheme.buttonHoveredFillColor
                fillPressed: appTheme.buttonPressedFillColor
                fillSelected: appTheme.buttonSelectedFillColor
                focusRingColor: root.colText
                actionName: qsTr("Redo edit")
                toolTipText: ShortcutRegistry.decorateTooltip(qsTr("Redo edit"),
                                                              "editor.redo")
                onClicked: root.historyModel.redo()
            }

            Item { Layout.fillWidth: true }

            IconActionButton {
                id: rootMenuButton
                objectName: "editorHistoryRootMenuButton"
                compact: true
                enabled: root.canMoveHeadToRoot || root.canForkFromRoot
                iconSrc: "qrc:/panel_icons/arrow-back-up-double.svg"
                iconColorDefault: root.colMuted
                iconColorMuted: root.colMuted
                fillIdle: root.colCardSurface
                fillHover: appTheme.buttonHoveredFillColor
                fillPressed: appTheme.buttonPressedFillColor
                fillSelected: appTheme.buttonSelectedFillColor
                focusRingColor: root.colText
                selected: rootMenu.visible
                actionName: qsTr("Root")
                onClicked: rootMenu.open()
            }
        }

        AppContextMenu {
            id: rootMenu
            objectName: "editorHistoryRootMenu"
            fitRowWidth: true
            parent: rootMenuButton
            x: rootMenuButton.width - width
            y: rootMenuButton.height + appTheme.spaceXs

            AppIconMenuItem {
                objectName: "editorHistoryBackToRootMenuItem"
                text: qsTr("Back to root")
                iconSrc: "qrc:/panel_icons/arrow-back-up-double.svg"
                enabled: root.canMoveHeadToRoot
                toolTipText: root.backToRootText
                toolTipWarning: root.backToRootWarning
                onTriggered: root.historyModel.moveHeadToRoot()
            }

            AppIconMenuItem {
                objectName: "editorHistoryForkFromRootMenuItem"
                text: qsTr("Fork new version from root")
                iconSrc: "qrc:/panel_icons/fork-root.svg"
                enabled: root.canForkFromRoot
                toolTipText: qsTr("Creates a new Version with no adjustments. The current Version keeps its edits.")
                onTriggered: root.forkFromRoot()
            }
        }

        Row {
            objectName: "editorHistoryRedoCount"
            Layout.fillWidth: true
            visible: root.historyModel !== null && root.historyModel.redoCount > 0
            spacing: appTheme.spaceXs

            ColorImage {
                anchors.verticalCenter: parent.verticalCenter
                width: 13
                height: 13
                source: "qrc:/panel_icons/alert-triangle.svg"
                sourceSize.width: 13
                sourceSize.height: 13
                color: appTheme.dangerColor
            }

            Label {
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("%n edit(s) to redo", "", root.historyModel ? root.historyModel.redoCount : 0)
                color: root.colMuted
                font.family: appTheme.uiFontFamily
                font.pixelSize: appTheme.fontSizeCaption
            }
        }

        Label {
            objectName: "editorHistoryRecoveryNotice"
            Layout.fillWidth: true
            visible: root.historyModel && root.historyModel.recoveredHead
            text: qsTr("Recovered edits are available in this Version.")
            color: root.colMuted
            wrapMode: Text.WordWrap
            font.family: appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeCaption
        }

        Label {
            objectName: "editorHistoryStatus"
            Layout.fillWidth: true
            visible: text.length > 0
            // Only a failed history action shows its message; an accepted or queued
            // action shows nothing (its backend message is not product copy).
            text: {
                if (root.statusMessage.length > 0) return root.statusMessage
                if (root.editorSession && root.editorSession.lastHistoryFailed
                        && root.editorSession.lastHistoryMessage
                        && root.editorSession.lastHistoryMessage.length > 0) {
                    return root.editorSession.lastHistoryMessage
                }
                return ""
            }
            color: (root.editorSession && root.editorSession.lastHistoryFailed)
                   ? appTheme.dangerColor : root.colMuted
            wrapMode: Text.Wrap
            font.family: appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeCaption
        }

        Item {
            objectName: "editorHistoryTimelineWell"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            Rectangle {
                anchors.fill: parent
                radius: appTheme.controlRadiusSmall
                color: appTheme.bgBaseColor
                border.width: 1
                border.color: root.colCardBorder
            }

            ListView {
                id: historyList
                objectName: "editorHistoryList"
                anchors.fill: parent
                anchors.margins: appTheme.spaceSm
                clip: true
                model: root.historyModel
                spacing: root.listRowGap
                boundsBehavior: Flickable.StopAtBounds
                reuseItems: true
                // Data-only head moves and checkout-driven model refreshes must
                // not pin the viewport to index 0 when the selection is still
                // on-screen. Capture contentY *before* reset (modelAboutToBeReset)
                // and freeze so a synchronous contentY jump cannot clobber it.
                property real preservedContentY: 0
                property bool restoringContentY: false

                onContentYChanged: {
                    if (!restoringContentY)
                        preservedContentY = contentY
                }

                function captureScrollBeforeReset() {
                    if (!restoringContentY)
                        preservedContentY = contentY
                    restoringContentY = true
                }

                function restoreScrollAfterReset() {
                    restoringContentY = true
                    Qt.callLater(function () {
                        if (!historyList)
                            return
                        var maxY = Math.max(0, historyList.contentHeight - historyList.height)
                        historyList.contentY = Math.max(
                            0, Math.min(historyList.preservedContentY, maxY))
                        historyList.restoringContentY = false
                    })
                }

                Connections {
                    target: root.historyModel
                    ignoreUnknownSignals: true
                    function onModelAboutToBeReset() {
                        historyList.captureScrollBeforeReset()
                    }
                    function onModelReset() {
                        historyList.restoreScrollAfterReset()
                    }
                    // count NOTIFY StateChanged; a handler for StateChanged itself
                    // does not run (upper-case name).
                    function onCountChanged() {
                        if (historyList.restoringContentY)
                            historyList.restoreScrollAfterReset()
                    }
                }

                // Git-graph timeline: each entry draws its graph cell and flat
                // commit row; stacked cells form the continuous rail.
                delegate: EditorHistoryTransactionEntry {
                    theme: root.theme
                    editorSession: root.editorSession
                    historyModel: root.historyModel
                }

                // The graph root below the oldest commit. ListView puts no spacing
                // before the footer, so the row carries the gap itself.
                footer: EditorHistoryRootEntry {
                    width: historyList.width
                    theme: root.theme
                    editorSession: root.editorSession
                    historyModel: root.historyModel
                    topGap: historyList.count > 0 ? root.listRowGap : 0
                    connectAbove: historyList.count > 0
                    moveText: root.backToRootText
                    moveWarning: root.backToRootWarning
                }
            }
        }
    }
}
