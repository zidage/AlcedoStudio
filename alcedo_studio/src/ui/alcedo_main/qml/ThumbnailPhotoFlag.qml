import QtQuick
import QtQuick.Controls.impl
import "PhotoFlags.js" as PhotoFlags

// Display-only flag. The thumbnail supplies the accessible description and keeps its hit area.
Rectangle {
    id: root
    objectName: "thumbnailPhotoFlag"

    required property Item anchorMark
    property int flag: PhotoFlags.unflagged
    property bool showDeletion: false

    visible: flag === PhotoFlags.picked
             || (showDeletion && flag === PhotoFlags.markedForDeletion)
    width: anchorMark.width
    height: anchorMark.height
    radius: anchorMark.radius
    x: Math.max(0, anchorMark.x - (anchorMark.edited ? width + appTheme.spaceXs : 0))
    y: anchorMark.y
    z: anchorMark.z

    color: appTheme.thumbnailEditMarkFillColor
    Accessible.ignored: true

    ColorImage {
        anchors.centerIn: parent
        width: root.anchorMark.iconSize
        height: width
        sourceSize.width: appTheme.iconSourceSizeCompact
        sourceSize.height: appTheme.iconSourceSizeCompact
        source: root.flag === PhotoFlags.markedForDeletion ? "qrc:/panel_icons/trash.svg"
                                                            : "qrc:/panel_icons/pick-flag.svg"
        color: appTheme.textColor
    }
}
