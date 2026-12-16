import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl

// One tile of the justified-rows layout of ThumbnailGridView (a delegate slot of its
// LibraryGridLayoutModel). The photo fills the photo area of the tile (the tile width follows the
// aspect ratio of the photo); the tile layer of the view (LibraryTileLayer, #1550) draws the
// photo, the selection outline, the Delete mark, and the loading, missing-source, and error
// marks. The caption below the photo shows the file name and the color label dots
// (ThumbnailColorLabelDots). While the pointer is over the tile, a details panel on the bottom
// of the photo shows the camera, ISO, aperture, capture date, labels, and the star rating; at
// the zoom levels where the stars are a control, a click on a star rates the photo. The edit mark
// and the stack control sit on the photo as on the classic cards.
//
// Pointer input reaches the tile through the input overlay of ThumbnailGridView: the overlay
// hit-tests with starAtOverlay and editMarkAtOverlay, and the view starts the zoom animation
// with startZoomLayoutAnim.
//
// The tile is a slot of LibraryGridLayoutModel: a scroll gives the tile another photo instead of a
// new tile, and a slot without a photo (photoIndex -1) is hidden. Parts that only some tiles show
// (the hover details, the text of a thumbnail problem) are made when they are shown.
Item {
    id: tile
    objectName: "thumbnailGridView_tile_" + photoIndex

    // The ThumbnailGridView that owns the tile.
    required property Item view
    required property string occurrenceKey
    required property int photoIndex
    required property real tileX
    required property real tileY
    required property real tileWidth
    required property real tileHeight
    required property int elementId
    required property int imageId
    required property string fileName
    required property string cameraModel
    required property int iso
    required property string aperture
    required property string captureDate
    required property int rating
    required property int colorLabels
    required property bool deleteMark
    required property bool isHdr
    required property bool isEdited
    required property var editedAt
    required property string editVersionName
    required property string tags
    required property string thumbUrl
    required property bool thumbLoading
    required property bool thumbMissingSource
    required property string thumbErrorText

    // The stack values change only with the pages, not with a thumbnail of the photo.
    readonly property var stackItem: { const revision = view.occurrences.pageRevision; return view.occurrences.getStackAt(photoIndex) }
    readonly property alias stackDisclosure: disclosure
    PhotoStackDisclosure {
        id: disclosure
        x: appTheme.spaceXs
        y: appTheme.spaceXs
        z: 4
        occurrenceKey: tile.occurrenceKey
        matchingCount: Number(tile.stackItem.fragmentMatchCount || 0)
        matchingPosition: Number(tile.stackItem.fragmentPosition || 1)
        filtered: appModules.library.hasActiveFilter
        queryCount: Number(tile.stackItem.queryMatchCount || 0)
        totalCount: Number(tile.stackItem.stackTotal || 0)
        expanded: tile.stackItem.stackExpanded === true
        temporaryCover: tile.stackItem.temporaryCover === true
        availableWidth: tile.width - appTheme.spaceXs * 2
        compact: view.compactText || availableWidth < fullTextWidth
        interactive: !appModules.library.queryUpdating
        pointerInside: view.hoveredCardIndex === photoIndex
            && view.inputOverlay.disclosureAt(photoIndex, view.inputOverlay.mouseX, view.inputOverlay.mouseY)
        onToggled: { view.captureChange(); appModules.library.ToggleStack(occurrenceKey) }
    }

    // Photo index of the tile; the view reads it from every delegate kind.
    readonly property int cardIndex: photoIndex
    readonly property bool isSelected: view.isImageSelected(elementId)
    readonly property bool isHovered: view.hoveredCardIndex === photoIndex
    readonly property bool detailsShown: isHovered && view.justifiedDetailsEnabled
    // The hover details panel exists: set when the details are first shown, cleared when the
    // tile gets another photo.
    property bool detailsMade: false
    onDetailsShownChanged: {
        if (detailsShown) {
            detailsMade = true
        }
    }
    readonly property real captionHeight: view.justifiedCaptionHeight
    readonly property int tileRadius: view.columns >= 11 ? 4 : 6
    readonly property string displayTags: view.semanticTagsDisplayText(tags)

    readonly property bool thumbnailReady: thumbUrl.length > 0
    readonly property bool thumbnailLoadingState: thumbLoading
    readonly property bool thumbnailMissingState: !thumbnailReady && !thumbnailLoadingState
                                                  && thumbMissingSource
    readonly property bool thumbnailErrorState: !thumbnailReady && !thumbnailLoadingState
                                                && thumbErrorText.length > 0
    readonly property bool thumbnailProblemState: thumbnailMissingState || thumbnailErrorState
    // A missing source shows one icon (drawn by the tile layer) and no text; another problem
    // shows its text.
    readonly property bool thumbnailShowsErrorText: thumbnailErrorState && !thumbnailMissingState
    readonly property string thumbnailProblemText: thumbErrorText

    x: tileX
    y: tileY
    width: tileWidth
    height: tileHeight
    visible: photoIndex >= 0
    // A slot that gets another photo shows it at its new place at once.
    onPhotoIndexChanged: {
        layoutAnimation.finish()
        detailsMade = detailsShown
    }

    // Star (1 to 5) under the overlay point @p x, @p y, or 0 (see ThumbnailStarRating).
    function starAtOverlay(x, y) {
        const stars = detailsLoader.item ? detailsLoader.item.stars : null
        if (!detailsShown || !stars || !stars.visible) {
            return 0
        }
        const p = tile.view.inputOverlay.mapToItem(stars, x, y)
        return stars.starAt(p.x, p.y)
    }

    function ratingForStar(star) {
        const stars = detailsLoader.item ? detailsLoader.item.stars : null
        return stars ? stars.ratingForStar(star) : 0
    }

    function editMarkAtOverlay(x, y) {
        if (!editMark.visible) {
            return false
        }
        const p = tile.view.inputOverlay.mapToItem(editMark, x, y)
        return p.x >= 0 && p.y >= 0 && p.x < editMark.width && p.y < editMark.height
    }

    // ── Zoom and change animation (see ThumbnailGridView.applyZoomTransition) ──
    // The tile is drawn at (x + zoomTranslateX, y + zoomTranslateY) with the size scaled by
    // zoomScaleX and zoomScaleY from its top-left corner; the animation moves these to 0 and 1.
    property real zoomTranslateX: 0
    property real zoomTranslateY: 0
    property real zoomScaleX: 1
    property real zoomScaleY: 1
    property real zoomOpacity: 1
    opacity: zoomOpacity
    transform: [
        Scale {
            xScale: tile.zoomScaleX
            yScale: tile.zoomScaleY
        },
        Translate {
            x: tile.zoomTranslateX
            y: tile.zoomTranslateY
        }
    ]

    ThumbnailLayoutAnimation {
        id: layoutAnimation
        card: tile
        duration: tile.view.delegateReflowDuration
    }

    function startZoomLayoutAnim(fromX, fromY, fromScaleX, fromScaleY, fromOpacity) {
        layoutAnimation.start(fromX, fromY, fromScaleX, fromScaleY, fromOpacity)
    }

    function finishZoomLayoutAnim() {
        layoutAnimation.finish()
    }

    Accessible.role: Accessible.ListItem
    Accessible.name: {
        const parts = [fileName,
                       rating > 0 ? qsTr("%n star(s)", "", rating) : qsTr("Unrated")]
        if (isEdited) {
            parts.push(qsTr("Edited"))
        }
        if (colorLabels !== 0) {
            parts.push(labelDots.Accessible.name)
        }
        if (deleteMark) {
            parts.push(qsTranslate("ThumbnailDeleteMark", "Marked for deletion"))
        }
        return parts.join(", ")
    }
    Accessible.selected: isSelected

    Item {
        id: photoArea
        objectName: "justifiedThumbnailTile_photo"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: Math.max(1, tile.height - tile.captionHeight)

        SourceChangedThumbnailIcon {
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.margins: appTheme.spaceXs
            visible: tile.view.sourceChangedEntries[String(tile.elementId >>> 0)] === true
        }
        // Edit mark: a chip on the top-right corner of the photo.
        ThumbnailEditMark {
            id: editMark
            compact: tile.view.columns >= 8
            x: photoArea.width - width
               - (tile.thumbnailShowsErrorText ? 30 : editMark.inset)
            y: editMark.inset
            edited: tile.isEdited
            editedAt: tile.editedAt
            versionName: tile.editVersionName
            pointerOver: tile.view.hoveredEditMarkIndex === tile.photoIndex
        }
        // The text of a thumbnail error, made only for a tile that shows one.
        Loader {
            anchors.centerIn: parent
            width: parent.width - 12
            active: tile.thumbnailShowsErrorText
            sourceComponent: Component {
                Column {
                    spacing: 2
                    Label {
                        anchors.horizontalCenter: parent.horizontalCenter
                        text: "!"
                        color: appTheme.dangerColor
                        font.family: appTheme.dataFontFamily
                        font.pixelSize: tile.view.columns >= 11 ? 24 : 30
                        font.weight: 700
                    }
                    Label {
                        width: parent.width
                        text: tile.thumbnailProblemText
                        color: appTheme.dangerColor
                        font.family: appTheme.dataFontFamily
                        font.pixelSize: tile.view.columns >= 11 ? 8 : 10
                        font.weight: tile.view.dataFontWeight
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                        elide: Text.ElideRight
                    }
                }
            }
        }

        // Hover details: the camera line, the date line, and the stars. The panel is made when
        // the pointer first enters the tile (detailsMade) and stays until the tile gets another
        // photo; it fades in and out with detailsShown.
        Loader {
            id: detailsLoader
            z: 4
            anchors.fill: parent
            active: tile.detailsMade
            sourceComponent: Component {
                Item {
                    readonly property alias stars: tileStars

                    Rectangle {
                        id: detailsPanel
                        objectName: "justifiedThumbnailTile_details"
                        // False until the panel is made, so that the first show fades in.
                        property bool shown: false
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: Math.min(parent.height,
                                         detailsColumn.implicitHeight + appTheme.spaceSm * 2)
                        visible: opacity > 0
                        opacity: shown ? 1 : 0
                        Behavior on opacity {
                            enabled: !appTheme.reduceMotion
                            NumberAnimation {
                                duration: appTheme.motionFadeMs
                                easing.type: Easing.OutCubic
                            }
                        }
                        color: appTheme.thumbnailDetailsScrimColor
                        bottomLeftRadius: tile.tileRadius
                        bottomRightRadius: tile.tileRadius
                        clip: true
                        Component.onCompleted: shown = Qt.binding(function() {
                            return tile.detailsShown
                        })

                        Column {
                            id: detailsColumn
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            anchors.margins: appTheme.spaceSm
                            spacing: 2

                            Label {
                                objectName: "justifiedThumbnailTile_camera"
                                width: parent.width
                                text: qsTr("%1 | ISO %2 | f/%3").arg(tile.cameraModel)
                                                                  .arg(tile.iso)
                                                                  .arg(tile.aperture)
                                color: appTheme.textColor
                                font.family: appTheme.dataFontFamily
                                font.pixelSize: tile.view.metadataFontSize
                                font.weight: tile.view.dataFontWeight
                                font.letterSpacing: tile.view.dataLetterSpacing
                                elide: Text.ElideRight
                            }
                            Label {
                                objectName: "justifiedThumbnailTile_date"
                                width: parent.width
                                text: tile.displayTags.length > 0
                                      ? qsTr("%1 | %2").arg(tile.captureDate)
                                                        .arg(tile.displayTags)
                                      : tile.captureDate
                                color: appTheme.textMutedColor
                                font.family: appTheme.dataFontFamily
                                font.pixelSize: tile.view.metadataFontSize
                                font.weight: tile.view.dataFontWeight
                                font.letterSpacing: tile.view.dataLetterSpacing
                                elide: Text.ElideRight
                            }
                            ThumbnailStarRating {
                                id: tileStars
                                objectName: "justifiedThumbnailTile_stars"
                                photoId: tile.elementId
                                rating: tile.rating
                                interactive: tile.view.starsInteractive
                                cardHovered: tile.isHovered
                                hoveredStar: tile.isHovered ? tile.view.hoveredCardStar : 0
                                pixelSize: tile.view.titleFontSize
                            }
                        }
                    }
                }
            }
        }
    }

    // Caption: the file name and the color label dots. The file name elides first.
    Item {
        objectName: "justifiedThumbnailTile_caption"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: tile.captionHeight
        visible: tile.captionHeight > 0

        Label {
            id: captionName
            objectName: "justifiedThumbnailTile_name"
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            width: Math.min(implicitWidth, Math.max(0, parent.width
                            - (labelDots.visible ? labelDots.width + labelDots.leadingGap : 0)))
            text: tile.fileName
            color: tile.deleteMark ? appTheme.textMutedColor : appTheme.textColor
            font.family: appTheme.dataFontFamily
            font.pixelSize: tile.view.titleFontSize
            font.weight: tile.view.dataFontWeight
            font.letterSpacing: tile.view.dataLetterSpacing
            elide: Text.ElideRight
        }
        ThumbnailColorLabelDots {
            id: labelDots
            objectName: "justifiedThumbnailTile_labelDots"
            anchors.left: captionName.right
            anchors.leftMargin: leadingGap
            anchors.verticalCenter: parent.verticalCenter
            labels: tile.colorLabels
            compact: tile.view.compactText
            ringColor: tile.view.justifiedCanvasColor
        }
    }
}
