import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import "ColorLabelNames.js" as ColorLabelNames

// One card of the classic layout of ThumbnailGridView (a delegate slot of its
// LibraryGridLayoutModel). The tile layer of the view (LibraryTileLayer, #1550) draws the card,
// the photo well, the photo, the selection outline, the Delete mark, and the loading,
// missing-source, and error marks. The card holds what QML keeps: the caption (file name, color
// label dots, camera, date, stars), the edit mark, the stack control, the source-changed mark,
// and the text of a thumbnail error.
//
// Pointer input reaches the card through the input overlay of ThumbnailGridView: the overlay
// hit-tests with starAtOverlay and editMarkAtOverlay.
//
// The card is a slot of LibraryGridLayoutModel: a scroll gives the card another photo instead of
// a new card, and a slot without a photo (photoIndex -1) is hidden.
Item {
    id: card
    // Stable automation ids: the first card is the canonical open-editor target.
    objectName: photoIndex === 0 ? "thumbnailGridView_firstCard"
                                 : ("thumbnailGridView_card_" + photoIndex)

    // The ThumbnailGridView that owns the card.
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
    required property real aspectRatio
    required property string thumbUrl
    required property bool thumbLoading
    required property bool thumbMissingSource
    required property string thumbErrorText

    // The stack values change only with the pages, not with a thumbnail of the photo.
    readonly property var stackItem: { const revision = view.occurrences.pageRevision; return view.occurrences.getStackAt(photoIndex) }
    readonly property alias stackDisclosure: stackDisclosure
    // Photo index of the card; the view reads it from every delegate kind.
    readonly property int cardIndex: photoIndex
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
    readonly property bool isSelected: view.isImageSelected(elementId)
    readonly property bool isHovered: view.hoveredCardIndex === photoIndex
    // The fill of the card that the tile layer draws: the ring of the color label dots.
    readonly property color cardFillColor: isHovered ? view.cardBgHover : view.cardBg

    x: tileX
    y: tileY
    width: tileWidth
    height: tileHeight
    visible: photoIndex >= 0
    // A slot that gets another photo shows it at its new place at once.
    onPhotoIndexChanged: layoutAnimation.finish()

    PhotoStackDisclosure {
        id: stackDisclosure
        x: card.view.cardInset
        y: card.view.cardInset
        z: 4
        occurrenceKey: card.stackItem.occurrenceKey || ""
        matchingCount: Number(card.stackItem.fragmentMatchCount || 0)
        matchingPosition: Number(card.stackItem.fragmentPosition || 1)
        filtered: appModules.library.hasActiveFilter
        queryCount: Number(card.stackItem.queryMatchCount || 0)
        totalCount: Number(card.stackItem.stackTotal || 0)
        expanded: card.stackItem.stackExpanded === true
        temporaryCover: card.stackItem.temporaryCover === true
        availableWidth: card.width - card.view.cardInset * 2
        compact: card.view.compactText || availableWidth < fullTextWidth
        interactive: !appModules.library.queryUpdating
        pointerInside: card.view.hoveredCardIndex === card.photoIndex
            && card.view.inputOverlay.disclosureAt(card.photoIndex, card.view.inputOverlay.mouseX,
                                                   card.view.inputOverlay.mouseY)
        onToggled: { card.view.captureChange(); appModules.library.ToggleStack(occurrenceKey) }
    }

    // Star (1 to 5) under the overlay point @p x, @p y, or 0 (see ThumbnailStarRating).
    function starAtOverlay(x, y) {
        const stars = starControl()
        if (!stars || !stars.visible) {
            return 0
        }
        const p = card.view.inputOverlay.mapToItem(stars, x, y)
        return stars.starAt(p.x, p.y)
    }

    function ratingForStar(star) {
        const stars = starControl()
        return stars ? stars.ratingForStar(star) : 0
    }

    // The star control of the card (2 to 6 columns); null at the other zoom levels.
    function starControl() {
        const caption = captionLoader.item
        return caption && caption.stars ? caption.stars : null
    }

    function editMarkAtOverlay(x, y) {
        if (!editMark.visible) {
            return false
        }
        const p = card.view.inputOverlay.mapToItem(editMark, x, y)
        return p.x >= 0 && p.y >= 0 && p.x < editMark.width && p.y < editMark.height
    }

    Accessible.role: Accessible.ListItem
    Accessible.name: {
        const parts = [fileName,
                       rating > 0 ? qsTranslate("ThumbnailGridView", "%n star(s)", "", rating)
                                  : qsTranslate("ThumbnailGridView", "Unrated")]
        if (isEdited) {
            parts.push(qsTranslate("ThumbnailGridView", "Edited"))
        }
        if (colorLabels !== 0) {
            parts.push(ColorLabelNames.shownNames(
                           colorLabels,
                           appModules.libraryView ? appModules.libraryView.colorLabelNames : [],
                           appTheme.colorLabelColors.length).join(", "))
        }
        if (deleteMark) {
            parts.push(qsTranslate("ThumbnailDeleteMark", "Marked for deletion"))
        }
        return parts.join(", ")
    }
    Accessible.selected: isSelected

    // ── Zoom and change animation (see ThumbnailGridView.applyZoomTransition) ──
    // The card is drawn at (x + zoomTranslateX, y + zoomTranslateY) with its size scaled by
    // zoomScaleX and zoomScaleY from its top-left corner; the tile layer moves the photo the
    // same way.
    property real zoomTranslateX: 0
    property real zoomTranslateY: 0
    property real zoomScaleX: 1
    property real zoomScaleY: 1
    property real zoomOpacity: 1
    opacity: zoomOpacity
    transform: [
        Scale {
            xScale: card.zoomScaleX
            yScale: card.zoomScaleY
        },
        Translate {
            x: card.zoomTranslateX
            y: card.zoomTranslateY
        }
    ]

    ThumbnailLayoutAnimation {
        id: layoutAnimation
        card: card
        duration: card.view.delegateReflowDuration
    }

    function startZoomLayoutAnim(fromX, fromY, fromScaleX, fromScaleY, fromOpacity) {
        layoutAnimation.start(fromX, fromY, fromScaleX, fromScaleY, fromOpacity)
    }

    function finishZoomLayoutAnim() {
        layoutAnimation.finish()
    }

    // The photo well, as the tile layer draws it (wellInset, textHeight, textGap, minWellHeight).
    Item {
        id: photoBox
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: card.view.cardInset
        height: Math.max(48, parent.height - card.view.textAreaHeight - card.view.cardInset * 2
                         - (card.view.textAreaHeight > 0 ? 4 : 0))

        // The photo frame, 2 px inside the well; the painted size is the photo fitted into it.
        Item {
            id: photoFrame
            anchors.fill: parent
            anchors.margins: 2
            readonly property bool wider: card.aspectRatio > 0 && width > 0 && height > 0
                                          && width / height > card.aspectRatio
            readonly property real paintedWidth: card.aspectRatio > 0 && wider
                                                 ? height * card.aspectRatio : width
            readonly property real paintedHeight: card.aspectRatio > 0 && !wider
                                                  ? width / card.aspectRatio : height
        }

        SourceChangedThumbnailIcon {
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.margins: appTheme.spaceXs
            visible: card.view.sourceChangedEntries[String(card.elementId >>> 0)] === true
        }
        // Edit mark: a chip on the top-right corner of the painted photo.
        ThumbnailEditMark {
            id: editMark
            image: photoFrame
            compact: card.view.columns >= 8
            // Left of the problem dot (8 px margin, 18 px) when the thumbnail has an error.
            rightInset: card.thumbnailShowsErrorText ? 30 : editMark.inset
            edited: card.isEdited
            editedAt: card.editedAt
            versionName: card.editVersionName
            pointerOver: card.view.hoveredEditMarkIndex === card.photoIndex
        }
        // The text of a thumbnail error, made only for a card that shows one.
        Loader {
            anchors.centerIn: parent
            width: parent.width - 12
            active: card.thumbnailShowsErrorText
            sourceComponent: Component {
                Column {
                    spacing: 2
                    Label {
                        anchors.horizontalCenter: parent.horizontalCenter
                        text: "!"
                        color: card.view.cardDanger
                        font.family: appTheme.dataFontFamily
                        font.pixelSize: card.view.columns >= 11 ? 24 : 30
                        font.weight: 700
                    }
                    Label {
                        width: parent.width
                        text: card.thumbnailProblemText
                        color: card.view.cardDanger
                        font.family: appTheme.dataFontFamily
                        font.pixelSize: card.view.columns >= 11 ? 8 : 10
                        font.weight: card.view.dataFontWeight
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                        elide: Text.ElideRight
                    }
                }
            }
        }
        HoverHandler {
            id: thumbHover
        }
        ToolTip.visible: card.thumbnailShowsErrorText && thumbHover.hovered
        ToolTip.text: card.thumbnailProblemText
        ToolTip.delay: 150
    }

    // Caption below the photo. Only the caption of the shown zoom level exists: one line at 8 and
    // 11 columns, three lines at 2 to 6 columns (at 14 columns no card exists for an unmarked
    // photo). The caption is made between frames (asynchronous), so a zoom that changes the
    // caption of every card and a page that fills the view do not stop the frames.
    Loader {
        id: captionLoader
        asynchronous: true
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: card.view.cardInset
        height: card.view.textAreaHeight
        active: !card.view.hideAllText
        sourceComponent: card.view.compactText ? compactCaption : fullCaption
    }

    // 8 and 11 columns: one line with the file name, the color label dots, and the filled
    // stars. The file name elides first.
    Component {
        id: compactCaption
        Item {
            Label {
                id: compactName
                objectName: "thumbnailGridCompactName"
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, Math.max(0, parent.width
                                - compactTrailing.width
                                - (compactTrailing.width > 0 ? 4 : 0)
                                - (compactLabelDots.visible
                                   ? compactLabelDots.width + compactLabelDots.leadingGap
                                   : 0)))
                text: card.fileName
                color: card.deleteMark ? card.view.cardMuted : card.view.cardText
                font.family: appTheme.dataFontFamily
                font.pixelSize: card.view.titleFontSize
                font.weight: card.view.dataFontWeight
                font.letterSpacing: card.view.dataLetterSpacing
                elide: Text.ElideRight
            }

            ThumbnailColorLabelDots {
                id: compactLabelDots
                objectName: "thumbnailGridCompactLabelDots"
                anchors.left: compactName.right
                anchors.leftMargin: leadingGap
                anchors.verticalCenter: parent.verticalCenter
                labels: card.colorLabels
                compact: true
                ringColor: card.cardFillColor
            }

            Row {
                id: compactTrailing
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                spacing: 3

                ThumbnailStarRating {
                    objectName: "thumbnailGridCompactStars"
                    anchors.verticalCenter: parent.verticalCenter
                    visible: card.rating > 0
                    photoId: card.elementId
                    rating: card.rating
                    interactive: false
                    pixelSize: card.view.titleFontSize
                }
            }
        }
    }

    // 2 to 6 columns: file name with the color label dots; camera line; date line with the
    // stars.
    Component {
        id: fullCaption
        Column {
            readonly property alias stars: cardStars
            spacing: 2

            Item {
                width: parent.width
                height: titleLabel.implicitHeight

                Label {
                    id: titleLabel
                    objectName: "thumbnailGridName"
                    anchors.left: parent.left
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, Math.max(0, parent.width
                                    - (cardLabelDots.visible
                                       ? cardLabelDots.width + cardLabelDots.leadingGap
                                       : 0)))
                    text: card.fileName
                    color: card.deleteMark ? card.view.cardMuted : card.view.cardText
                    font.family: appTheme.dataFontFamily
                    font.pixelSize: card.view.titleFontSize
                    font.weight: card.view.dataFontWeight
                    font.letterSpacing: card.view.dataLetterSpacing
                    elide: Text.ElideRight
                }
                ThumbnailColorLabelDots {
                    id: cardLabelDots
                    objectName: "thumbnailGridLabelDots"
                    anchors.left: titleLabel.right
                    anchors.leftMargin: leadingGap
                    anchors.verticalCenter: parent.verticalCenter
                    labels: card.colorLabels
                    ringColor: card.cardFillColor
                }
            }
            Label {
                text: qsTranslate("ThumbnailGridView", "%1 | ISO %2 | f/%3")
                          .arg(card.cameraModel).arg(card.iso).arg(card.aperture)
                color: card.view.cardMuted
                font.family: appTheme.dataFontFamily
                font.pixelSize: card.view.metadataFontSize
                font.weight: card.view.dataFontWeight
                font.letterSpacing: card.view.dataLetterSpacing
                elide: Text.ElideRight
                width: parent.width
            }
            Item {
                width: parent.width
                height: Math.max(dateLabel.implicitHeight, cardStars.implicitHeight,
                                 hdrGridTag.visible ? hdrGridTag.height : 0)

                Label {
                    id: dateLabel
                    anchors.left: parent.left
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.max(0, (hdrGridTag.visible ? hdrGridTag.x : cardStars.x) - 4)
                    text: card.displayTags.length > 0
                          ? qsTranslate("ThumbnailGridView", "%1 | %2").arg(card.captureDate)
                                                                       .arg(card.displayTags)
                          : card.captureDate
                    color: card.view.cardMuted
                    font.family: appTheme.dataFontFamily
                    font.pixelSize: card.view.metadataFontSize
                    font.weight: card.view.dataFontWeight
                    font.letterSpacing: card.view.dataLetterSpacing
                    elide: Text.ElideRight
                }

                // Neutral HDR mark: the Library has no accent color.
                Rectangle {
                    id: hdrGridTag
                    visible: card.isHdr
                    anchors.right: cardStars.left
                    anchors.rightMargin: 5
                    anchors.verticalCenter: parent.verticalCenter
                    width: appTheme.iconSourceSizeCompact + appTheme.spaceSm
                    height: appTheme.spaceLg
                    radius: 3
                    color: appTheme.bgBaseColor
                    border.width: 1
                    border.color: appTheme.textMutedColor
                    ColorImage {
                        anchors.centerIn: parent
                        width: appTheme.iconSourceSize
                        height: appTheme.iconSourceSize
                        sourceSize.width: appTheme.iconSourceSize
                        sourceSize.height: appTheme.iconSourceSize
                        source: "qrc:/panel_icons/hdr.svg"
                        color: appTheme.textColor
                    }
                }

                ThumbnailStarRating {
                    id: cardStars
                    objectName: "thumbnailGridStars"
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    photoId: card.elementId
                    rating: card.rating
                    interactive: card.view.starsInteractive
                    cardHovered: card.isHovered
                    hoveredStar: card.isHovered ? card.view.hoveredCardStar : 0
                    pixelSize: card.view.titleFontSize
                }
            }
        }
    }
}
