import QtQuick
import QtQuick.Controls

// Photo strip at the top of the Inspect area of the editor's left panel (#1399;
// DESIGN.md "Photo strip"). It is not a card: no surface, no border, no header
// controls. Line 1: the file name (the extension muted) and the camera. Line 2:
// focal length, aperture, shutter, and ISO, and the lens. The height is fixed, so
// the cards under it do not move from one photo to the next.
//
// The session publishes the values when the open image changes (ImageExifChanged).
Item {
    id: root
    objectName: "editorInspectPhotoStrip"

    property var theme: null
    property var editorSession: null

    readonly property color colText: theme ? theme.colText : appTheme.textColor
    readonly property color colMuted: theme ? theme.colTextMuted : appTheme.textMutedColor
    readonly property color colDivider: theme ? theme.colCardBorder : appTheme.cardBorderColor
    readonly property string dash: "—"

    readonly property string fileName: root.sessionText("imageFileName")
    // The extension starts at the last dot; a name that starts with its only dot has none.
    readonly property int extensionIndex: {
        const dot = root.fileName.lastIndexOf(".")
        return dot > 0 ? dot : root.fileName.length
    }
    readonly property string fileStem: root.fileName.substring(0, root.extensionIndex)
    readonly property string fileExtension: root.fileName.substring(root.extensionIndex)
    // The make goes before the model unless the model already starts with it.
    readonly property string cameraText: {
        const make = root.sessionText("cameraMake")
        const model = root.sessionText("cameraModel")
        if (make.length === 0)
            return model
        if (model.length === 0)
            return make
        if (model.toLowerCase().indexOf(make.toLowerCase()) === 0)
            return model
        return make + " " + model
    }
    readonly property string lensText: root.sessionText("exifLensText")
    readonly property var exposureTokens: [
        root.exposureText("exifFocalText"),
        root.exposureText("exifApertureText"),
        root.exposureText("exifShutterText"),
        root.exposureText("exifIsoText")
    ]

    // Gear text keeps at least this width before the file name elides.
    readonly property real gearMinWidth: 64
    readonly property real lineGap: appTheme.spaceMd

    function sessionText(name) {
        if (!root.editorSession)
            return ""
        const value = root.editorSession[name]
        return value === undefined || value === null ? "" : String(value).trim()
    }

    function exposureText(name) {
        const text = root.sessionText(name)
        return text.length > 0 ? text : root.dash
    }

    implicitHeight: appTheme.editorInspectPhotoStripHeight
    implicitWidth: 200

    Accessible.role: Accessible.Grouping
    Accessible.name: root.fileName
    Accessible.description: [root.cameraText, root.exposureTokens.join(" "), root.lensText]
                            .filter(function (part) { return part.length > 0 }).join(", ")

    Item {
        id: nameLine
        objectName: "editorInspectPhotoStripNameLine"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: appTheme.spaceSm
        anchors.rightMargin: appTheme.spaceSm
        anchors.topMargin: 6
        height: appTheme.lineHeightTitle

        // The file name takes the width it needs; the camera gets the rest, at least
        // gearMinWidth while it has text.
        readonly property real gearReserve: root.cameraText.length > 0
                                            ? Math.min(cameraLabel.implicitWidth, root.gearMinWidth)
                                              + root.lineGap
                                            : 0

        Label {
            id: stemLabel
            objectName: "editorInspectPhotoStripFileName"
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            width: Math.max(0, Math.min(implicitWidth, nameLine.width - extensionLabel.implicitWidth
                                                       - nameLine.gearReserve))
            text: root.fileStem
            color: root.colText
            font.family: theme ? theme.uiFontFamily : appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeTitle
            font.weight: appTheme.fontWeightStrong
            elide: Text.ElideMiddle
            maximumLineCount: 1
            wrapMode: Text.NoWrap

            HoverHandler {
                id: nameHover
            }

            ToolTip.visible: stemLabel.truncated && nameHover.hovered
            ToolTip.delay: 400
            ToolTip.text: root.fileName
        }

        Label {
            id: extensionLabel
            objectName: "editorInspectPhotoStripExtension"
            // The end of the drawn name: a cut name draws narrower than its label.
            x: stemLabel.x + Math.min(stemLabel.width, stemLabel.contentWidth)
            anchors.baseline: stemLabel.baseline
            text: root.fileExtension
            color: root.colMuted
            font.family: theme ? theme.uiFontFamily : appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeTitle
            font.weight: appTheme.fontWeightRegular
        }

        Label {
            id: cameraLabel
            objectName: "editorInspectPhotoStripCamera"
            anchors.right: parent.right
            anchors.baseline: stemLabel.baseline
            width: Math.max(0, nameLine.width - stemLabel.width - extensionLabel.width - root.lineGap)
            text: root.cameraText
            color: root.colMuted
            font.family: theme ? theme.uiFontFamily : appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeCaption
            horizontalAlignment: Text.AlignRight
            elide: Text.ElideRight
            maximumLineCount: 1
            wrapMode: Text.NoWrap
        }
    }

    Item {
        id: exposureLine
        objectName: "editorInspectPhotoStripExposureLine"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: nameLine.bottom
        anchors.leftMargin: appTheme.spaceSm
        anchors.rightMargin: appTheme.spaceSm
        anchors.topMargin: 3
        height: appTheme.lineHeightBody

        Row {
            id: exposureRow
            objectName: "editorInspectPhotoStripExposure"
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            spacing: 10

            Repeater {
                model: root.exposureTokens

                delegate: Label {
                    required property string modelData
                    text: modelData
                    color: modelData === root.dash ? root.colMuted : root.colText
                    font: exposureFontProbe.font
                }
            }
        }

        // Same font and top as the exposure values; the lens takes its baseline.
        Label {
            id: exposureFontProbe
            anchors.top: exposureRow.top
            anchors.left: parent.left
            visible: false
            text: "0"
            font.family: appTheme.headlineFontFamily
            font.features: { "tnum": 1 }
            font.pixelSize: appTheme.fontSizeBody
        }

        Label {
            id: lensLabel
            objectName: "editorInspectPhotoStripLens"
            anchors.right: parent.right
            anchors.baseline: exposureFontProbe.baseline
            width: Math.max(0, exposureLine.width - exposureRow.width - root.lineGap)
            text: root.lensText
            color: root.colMuted
            font.family: theme ? theme.uiFontFamily : appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeCaption
            horizontalAlignment: Text.AlignRight
            elide: Text.ElideRight
            maximumLineCount: 1
            wrapMode: Text.NoWrap
        }
    }

    Rectangle {
        objectName: "editorInspectPhotoStripDivider"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: root.colDivider
    }
}
