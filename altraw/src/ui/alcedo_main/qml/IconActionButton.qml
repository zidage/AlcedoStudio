import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts

// Shared structural SVG action used by editor rails, nav segments, and compact
// tool rows. Canonical geometry and a11y rules: DESIGN.md.
//
// Geometry (AppTheme tokens — do not hardcode px here):
//   hit:     iconButtonHitSize / iconButtonHitSizeCompact   (44 / 40)
//   chrome:  hit minus 8                                    (36 / 32)
//   optical: iconOpticalSize / iconOpticalSizeCompact       (22 / 18)
//   source:  iconSourceSize / iconSourceSizeCompact         (24 / 20)
// Compact mode is for rails and dense segmented navigation.
//
// Root is an Item (not a Controls Button). Material Button applies its own
// minimum padding and implicit sizing and stretches icon-only chrome into a
// rectangle — only the SVG stays correct. Explicit square geometry keeps the
// hit target, fill, and radius square in both Column and Layout contexts.
//
// SVG tint uses ColorImage (Button.icon.color engine) so monochrome stroke
// icons pick up theme colors without MultiEffect colorization failures or
// solid-rect alpha-mask stroke thickening.
Item {
    id: control

    property bool compact: false
    // When true, the control fills its parent RowLayout/column cell instead of
    // forcing a square hitSize (legacy segmented rows; default false).
    property bool stretchInLayout: false
    property bool selected: false
    // History/version rails use an outline-only selected state so the active
    // tool stays quiet against the card surface. Other callers retain the
    // existing filled selected state by leaving this disabled.
    property bool selectedOutline: false
    property color selectedOutlineColor: appTheme.textColor
    property bool showHoverFill: true
    // True for a button that opens a menu: a small chevron marks the well (#1324).
    property bool menuIndicator: false
    property bool showFocusRing: true
    // Immediate toolbar actions may opt out of retaining pointer focus while
    // remaining keyboard reachable through activeFocusOnTab.
    property bool focusOnPointerPress: true
    property string actionName: ""
    property string toolTipText: actionName
    // A ShortcutRegistry command: the tooltip shows its key caps after the text (#1458).
    property string toolTipCommandId: ""
    property url iconSrc: ""
    // Optional palette overrides when the parent shell uses a local theme mirror.
    property color iconColorDefault: appTheme.iconColor
    property color iconColorMuted: appTheme.textMutedColor
    // Kept for call-site compatibility. Selection is fill-only (see DESIGN.md);
    // icon color no longer flips to accent when selected — that recolor path
    // used a solid alpha mask and made stroke icons look over-bold.
    property color iconColorSelected: iconColorDefault
    // Phase 4D: opaque idle fill (was "transparent").
    property color fillIdle: appTheme.buttonIdleFillColor
    property color fillHover: appTheme.buttonHoveredFillColor
    property color fillPressed: appTheme.buttonPressedFillColor
    property color fillSelected: appTheme.buttonSelectedFillColor
    // Keyboard focus without selection: a quiet neutral ring (DESIGN.md), never the accent.
    property color focusRingColor: appTheme.textMutedColor

    // Dense strips (EditorLayerIconButton) paint a smaller glyph than the
    // compact token; 0 keeps the shared optical and source sizes.
    property int glyphSizeOverride: 0

    readonly property int hitSize: compact
                                   ? appTheme.iconButtonHitSizeCompact
                                   : appTheme.iconButtonHitSize
    readonly property int opticalSize: glyphSizeOverride > 0
                                       ? glyphSizeOverride
                                       : (compact ? appTheme.iconOpticalSizeCompact
                                                  : appTheme.iconOpticalSize)
    readonly property int sourceSize: glyphSizeOverride > 0
                                      ? glyphSizeOverride
                                      : (compact ? appTheme.iconSourceSizeCompact
                                                 : appTheme.iconSourceSize)

    // Effective square side: callers may still provide an explicit square;
    // otherwise the shared hit token owns pointer and keyboard geometry.
    readonly property real squareSide: {
        if (stretchInLayout) {
            return Math.max(0, Math.min(width, height))
        }
        if (width > 0 && height > 0) {
            return Math.min(width, height)
        }
        if (width > 0) {
            return width
        }
        if (height > 0) {
            return height
        }
        return hitSize
    }
    // The pointer/focus target stays comfortably large while the painted well
    // remains visually quiet. This separation prevents a 40–44 px hit target
    // from reading as a wall of oversized square buttons.
    readonly property real chromeSize: Math.min(
                                           squareSide,
                                           Math.max(opticalSize + 8, squareSide - 8))

    // Selected vs idle is communicated by fillSelected / fillIdle only.
    // Keep a single stroke tint so native SVG weight stays consistent.
    readonly property color _resolvedIconColor: {
        if (!control.enabled) {
            return iconColorMuted
        }
        return iconColorDefault
    }

    readonly property color _fillColor: {
        if (!control.enabled) {
            return control.fillIdle
        }
        if (control.selected) {
            if (control.selectedOutline) {
                return control.fillIdle
            }
            return control.fillSelected
        }
        if (!control.showHoverFill) {
            return control.fillIdle
        }
        if (pressArea.pressed) {
            return control.fillPressed
        }
        if (hover.hovered || pressArea.containsMouse) {
            return control.fillHover
        }
        return control.fillIdle
    }

    signal clicked()

    implicitWidth: stretchInLayout ? 0 : hitSize
    implicitHeight: stretchInLayout ? 0 : hitSize
    Layout.preferredWidth: stretchInLayout ? -1 : hitSize
    Layout.preferredHeight: stretchInLayout ? -1 : hitSize
    Layout.minimumWidth: stretchInLayout ? 0 : hitSize
    Layout.minimumHeight: stretchInLayout ? 0 : hitSize
    Layout.fillWidth: stretchInLayout
    Layout.fillHeight: stretchInLayout

    // Column parents use implicit size when width/height are not set. Pin both
    // axes so the control never paints as a Material-style rectangle.
    Component.onCompleted: {
        if (stretchInLayout) {
            return
        }
        if (width <= 0 && height <= 0) {
            width = hitSize
            height = hitSize
        } else if (width > 0 && height <= 0) {
            height = width
        } else if (height > 0 && width <= 0) {
            width = height
        } else if (Math.abs(width - height) > 0.5) {
            // Both set but not square — force square from the smaller edge so we
            // never exceed a tight rail or nav track.
            const side = Math.min(width, height)
            width = side
            height = side
        }
    }

    activeFocusOnTab: true
    Accessible.role: Accessible.Button
    Accessible.name: control.actionName
    Accessible.description: control.actionName
    Accessible.onPressAction: {
        if (control.enabled) {
            control.clicked()
        }
    }

    Keys.onPressed: function (event) {
        if (!control.enabled) {
            return
        }
        if (event.key === Qt.Key_Space || event.key === Qt.Key_Return
                || event.key === Qt.Key_Enter) {
            control.clicked()
            event.accepted = true
        }
    }

    Rectangle {
        id: bg
        // Center compact chrome inside the larger square hit target.
        width: control.chromeSize
        height: control.chromeSize
        anchors.centerIn: parent
        radius: appTheme.controlRadiusSmall
        color: control._fillColor
        border.width: control.selected && control.selectedOutline
                      ? 1
                      : ((control.showFocusRing && control.enabled && control.activeFocus) ? 1 : 0)
        border.color: control.selected && control.selectedOutline
                      ? control.selectedOutlineColor
                      : Qt.rgba(control.focusRingColor.r, control.focusRingColor.g,
                                control.focusRingColor.b, 0.60)
    }

    ColorImage {
        anchors.centerIn: parent
        width: control.opticalSize
        height: control.opticalSize
        source: control.iconSrc
        sourceSize.width: control.sourceSize
        sourceSize.height: control.sourceSize
        fillMode: Image.PreserveAspectFit
        smooth: true
        visible: control.iconSrc.toString().length > 0
        color: control._resolvedIconColor
        opacity: control.enabled ? 1.0 : 0.55
    }

    // A small chevron in the lower right corner of the well: the button opens a menu.
    ColorImage {
        visible: control.menuIndicator
        anchors.right: bg.right
        anchors.bottom: bg.bottom
        anchors.rightMargin: 1
        anchors.bottomMargin: 1
        width: 8
        height: 8
        source: "qrc:/panel_icons/chevron-down.svg"
        sourceSize.width: 8
        sourceSize.height: 8
        fillMode: Image.PreserveAspectFit
        smooth: true
        color: control._resolvedIconColor
        opacity: control.enabled ? 1.0 : 0.55
    }

    HoverHandler {
        id: hover
    }

    MouseArea {
        id: pressArea
        objectName: control.objectName.length > 0 ? control.objectName + "Input" : ""
        anchors.fill: parent
        hoverEnabled: true
        enabled: control.enabled
        cursorShape: control.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        onPressed: {
            if (control.focusOnPointerPress) {
                control.forceActiveFocus(Qt.MouseFocusReason)
            }
        }
        onClicked: control.clicked()
    }

    readonly property bool _toolTipHovered: (hover.hovered || pressArea.containsMouse)
                                            && control.toolTipText.length > 0

    ToolTip.visible: control._toolTipHovered && control.toolTipCommandId.length === 0
    ToolTip.text: control.toolTipText
    ToolTip.delay: 400

    // The tooltip of an action with a shortcut: the text and the key caps of the command.
    ToolTip {
        id: shortcutTip
        visible: control._toolTipHovered && control.toolTipCommandId.length > 0
        delay: 400
        text: control.toolTipText
        contentItem: Row {
            spacing: appTheme.spaceSm

            Label {
                anchors.verticalCenter: parent.verticalCenter
                text: shortcutTip.text
                color: shortcutTip.palette.toolTipText
                font: shortcutTip.font
            }

            KeyCapCombo {
                anchors.verticalCenter: parent.verticalCenter
                commandId: control.toolTipCommandId
                textColor: shortcutTip.palette.toolTipText
            }
        }
    }
}
