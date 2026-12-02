import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Effects
import QtQuick.Layouts

// The backend error dialog (#1299, #1300, DESIGN.md "Backend error dialog"). An error record with
// the backend scope opens it from each path that reports it; ErrorRecordService shows one dialog
// for each category in a session. The title is one sentence that names the condition; Show Details
// opens the original error text. The dialog blocks the application: Use <backend> and Restart
// writes the Vulkan start override and restarts on the fallback backend of Settings, Retry (a
// category with a possible retry) closes the dialog, Copy Details copies the text, Quit closes the
// main window. A record of a start that already runs on the fallback backend (#1302) has Continue,
// which closes the dialog, and Try Vulkan Again, which removes the override and restarts.
Popup {
    id: root
    objectName: "backendErrorDialog"

    property Item blurSource: null
    property var records: appModules.errorRecords
    property var backendStart: appModules.backendStart
    property bool detailsOpen: false

    readonly property string title: records ? records.backendErrorTitle : ""
    readonly property string detail: records ? records.backendErrorDetail : ""
    readonly property bool retryPossible: records ? records.backendErrorRetryPossible : false
    readonly property string otherBackend: backendStart ? backendStart.otherBackendName : ""
    // A record of a start that runs on the fallback backend (#1302, #1303): Continue and Try Vulkan
    // Again instead of Quit and Use <backend> and Restart.
    readonly property bool atStart: records ? records.backendErrorAtStart : false

    // The host closes the main window; restartRequested restarts the application after the close.
    signal quitRequested()
    signal restartRequested()

    function copyDetail() {
        clipboardText.selectAll()
        clipboardText.copy()
        clipboardText.deselect()
        copiedTimer.restart()
    }

    visible: records ? records.backendErrorVisible : false
    modal: true
    focus: true
    closePolicy: Popup.NoAutoClose
    parent: Overlay.overlay
    width: Math.min(parent ? parent.width - 2 * appTheme.spaceLg : appTheme.viewportAlertWidth,
                    appTheme.viewportAlertWidth + 2 * appTheme.spaceLg)
    x: parent ? Math.round((parent.width - width) / 2) : 0
    y: parent ? Math.round((parent.height - height) / 2) : 0
    padding: appTheme.spaceLg
    // Each new record starts with its detail closed.
    onDetailChanged: detailsOpen = false

    Overlay.modal: Item {
        anchors.fill: parent

        MultiEffect {
            anchors.fill: parent
            source: root.blurSource
            blurEnabled: root.blurSource !== null
            blur: 0.6
            blurMax: 64
            saturation: -0.2
        }

        Rectangle {
            anchors.fill: parent
            color: appTheme.overlayColor
        }

        MouseArea { anchors.fill: parent; hoverEnabled: true }
    }

    background: Rectangle {
        radius: appTheme.panelRadius
        color: appTheme.bgPanelColor
    }

    contentItem: ColumnLayout {
        spacing: 0
        Accessible.role: Accessible.AlertMessage
        Accessible.name: root.title

        Label {
            objectName: "backendErrorDialogTitle"
            Layout.fillWidth: true
            text: root.title
            color: appTheme.textColor
            wrapMode: Text.Wrap
            font.family: appTheme.headlineFontFamily
            font.pixelSize: appTheme.fontSizeHeadline
            font.weight: appTheme.fontWeightHeading
        }

        AbstractButton {
            id: detailsToggle
            objectName: "backendErrorDialogDetailsToggle"
            Layout.topMargin: appTheme.spaceMd
            visible: root.detail.length > 0
            hoverEnabled: true
            padding: 0
            text: root.detailsOpen ? qsTr("Hide Details") : qsTr("Show Details")
            Accessible.name: text
            onClicked: root.detailsOpen = !root.detailsOpen

            readonly property color inkColor: hovered || visualFocus
                                              ? appTheme.textColor
                                              : appTheme.viewportAlertSecondaryTextColor

            contentItem: Row {
                spacing: appTheme.spaceXs

                Label {
                    anchors.verticalCenter: parent.verticalCenter
                    text: detailsToggle.text
                    color: detailsToggle.inkColor
                    font.family: appTheme.uiFontFamily
                    font.pixelSize: appTheme.fontSizeBody
                }

                IconImage {
                    anchors.verticalCenter: parent.verticalCenter
                    width: appTheme.layerIconGlyphSize
                    height: appTheme.layerIconGlyphSize
                    sourceSize: Qt.size(appTheme.iconSourceSizeCompact, appTheme.iconSourceSizeCompact)
                    source: "qrc:/panel_icons/chevron-right.svg"
                    color: detailsToggle.inkColor
                    rotation: root.detailsOpen ? 90 : 0
                    Behavior on rotation {
                        enabled: !appTheme.reduceMotion
                        NumberAnimation { duration: appTheme.motionFadeMs; easing.type: Easing.OutCubic }
                    }
                }
            }
        }

        Rectangle {
            objectName: "backendErrorDialogDetail"
            Layout.fillWidth: true
            Layout.topMargin: appTheme.spaceSm
            Layout.preferredHeight: detailFlick.height + 2 * appTheme.spaceSm
            visible: root.detailsOpen && root.detail.length > 0
            radius: appTheme.controlRadius
            color: appTheme.viewportAlertDetailFillColor
            border.width: 1
            border.color: appTheme.glassStrokeColor

            Flickable {
                id: detailFlick
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: appTheme.spaceMd
                anchors.rightMargin: appTheme.spaceXs
                anchors.topMargin: appTheme.spaceSm
                readonly property real lineHeight: detailText.lineCount > 0
                                                   ? detailText.contentHeight / detailText.lineCount
                                                   : detailText.font.pixelSize
                height: Math.min(detailText.implicitHeight,
                                 Math.ceil(lineHeight * appTheme.viewportAlertDetailMaxLines))
                contentWidth: width
                contentHeight: detailText.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                readonly property bool overflows: contentHeight > height + 1

                ScrollBar.vertical: AlcedoScrollBar {
                    policy: detailFlick.overflows ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                }

                TextEdit {
                    id: detailText
                    width: detailFlick.width - (detailFlick.overflows ? appTheme.spaceMd : 0)
                    text: root.detail
                    textFormat: TextEdit.PlainText
                    readOnly: true
                    selectByMouse: true
                    wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
                    color: appTheme.textColor
                    selectedTextColor: appTheme.bgCanvasColor
                    selectionColor: appTheme.textColor
                    font.family: appTheme.monoFontFamily
                    font.pixelSize: appTheme.fontSizeCaption
                }
            }
        }

        // The source of Copy Details: the whole detail, also while the well is closed.
        TextEdit {
            id: clipboardText
            visible: false
            text: root.detail
            textFormat: TextEdit.PlainText
            readOnly: true
        }

        Timer {
            id: copiedTimer
            interval: appTheme.viewportAlertCopiedMs
        }

        RowLayout {
            Layout.alignment: Qt.AlignRight
            Layout.topMargin: appTheme.spaceLg
            spacing: appTheme.spaceSm

            DialogActionButton {
                objectName: "backendErrorDialogCopyButton"
                kind: "normal"
                text: copiedTimer.running ? qsTr("Copied") : qsTr("Copy Details")
                enabled: root.detail.length > 0
                buttonWidth: contentItem.implicitWidth + 2 * appTheme.spaceMd
                buttonHeight: appTheme.viewportAlertButtonHeight
                buttonRadius: appTheme.controlRadiusSmall
                font.pixelSize: appTheme.fontSizeBody
                onClicked: root.copyDetail()
            }

            DialogActionButton {
                objectName: "backendErrorDialogRetryButton"
                kind: "normal"
                visible: root.retryPossible
                text: qsTr("Retry")
                buttonWidth: contentItem.implicitWidth + 2 * appTheme.spaceMd
                buttonHeight: appTheme.viewportAlertButtonHeight
                buttonRadius: appTheme.controlRadiusSmall
                font.pixelSize: appTheme.fontSizeBody
                onClicked: {
                    if (root.records) {
                        root.records.retryBackendError()
                    }
                }
            }

            DialogActionButton {
                objectName: "backendErrorDialogTryVulkanAgainButton"
                kind: "normal"
                visible: root.atStart
                text: qsTr("Try Vulkan Again")
                buttonWidth: contentItem.implicitWidth + 2 * appTheme.spaceMd
                buttonHeight: appTheme.viewportAlertButtonHeight
                buttonRadius: appTheme.controlRadiusSmall
                font.pixelSize: appTheme.fontSizeBody
                onClicked: {
                    if (root.backendStart) {
                        root.backendStart.tryVulkanAgain()
                        root.restartRequested()
                    }
                }
            }

            DialogActionButton {
                objectName: "backendErrorDialogContinueButton"
                kind: "light"
                visible: root.atStart
                text: qsTr("Continue")
                buttonWidth: contentItem.implicitWidth + 2 * appTheme.spaceMd
                buttonHeight: appTheme.viewportAlertButtonHeight
                buttonRadius: appTheme.controlRadiusSmall
                font.pixelSize: appTheme.fontSizeBody
                onClicked: {
                    if (root.records) {
                        root.records.dismissBackendError()
                    }
                }
            }

            DialogActionButton {
                objectName: "backendErrorDialogQuitButton"
                kind: root.otherBackend.length > 0 ? "normal" : "light"
                visible: !root.atStart
                text: qsTr("Quit")
                buttonWidth: contentItem.implicitWidth + 2 * appTheme.spaceMd
                buttonHeight: appTheme.viewportAlertButtonHeight
                buttonRadius: appTheme.controlRadiusSmall
                font.pixelSize: appTheme.fontSizeBody
                onClicked: root.quitRequested()
            }

            DialogActionButton {
                objectName: "backendErrorDialogUseOtherBackendButton"
                kind: "light"
                visible: root.otherBackend.length > 0 && !root.atStart
                text: qsTr("Use %1 and Restart").arg(root.otherBackend)
                buttonWidth: contentItem.implicitWidth + 2 * appTheme.spaceMd
                buttonHeight: appTheme.viewportAlertButtonHeight
                buttonRadius: appTheme.controlRadiusSmall
                font.pixelSize: appTheme.fontSizeBody
                onClicked: {
                    if (root.backendStart && root.backendStart.useOtherBackend()) {
                        root.restartRequested()
                    }
                }
            }
        }
    }
}
