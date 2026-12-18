import QtQuick
import QtQuick.Controls.Basic
import Alcedo.Main 1.0

// Body of a histogram, waveform, RGB Parade, or Vectorscope Inspect card (#1379): the
// plot well of the scope. The scope controller owns cadence, identity filtering, and the
// mask; the cards model (EditorInspectCardsModel) sets its visualActive. This file owns only
// the plot type, the gain, the photo slot, and the theme-token wiring.
Item {
    id: root
    objectName: "editorInspectScopeBody"

    property var theme: null
    property var editorSession: null
    // "histogram", "waveform", "rgbParade", or "vectorscope" (EditorInspectCardsModel card types).
    property string plotType: "histogram"
    // Vectorscope magnification, 1 or 2 (the card's gain).
    property int gain: 1
    // Photo slot of the scope tap the plot shows: 0 (the editor, or side A) or 1 (side B).
    property int slot: 0
    readonly property var scopeController: editorSession ? editorSession.scopeController : null
    readonly property bool hasData: scopePlot.hasData
    readonly property color colBase: theme ? theme.colBgBase : appTheme.bgBaseColor
    readonly property color colMuted: theme ? theme.colTextMuted : appTheme.textMutedColor
    readonly property color colGrid: theme ? theme.colScopeGrid : appTheme.scopeGridColor
    readonly property color colPlotBorder: theme
                                              ? theme.colScopePlotBorder
                                              : appTheme.scopePlotBorderColor
    readonly property color colHistogramRed: theme
                                               ? theme.colScopeHistogramRed
                                               : appTheme.scopeHistogramRedColor
    readonly property color colHistogramGreen: theme
                                                 ? theme.colScopeHistogramGreen
                                                 : appTheme.scopeHistogramGreenColor
    readonly property color colHistogramBlue: theme
                                                ? theme.colScopeHistogramBlue
                                                : appTheme.scopeHistogramBlueColor
    readonly property color colMarker: theme ? theme.colScopeMarker : appTheme.scopeMarkerColor

    Rectangle {
        id: scopePlotWell
        objectName: "editorScopePlotWell"
        anchors.fill: parent
        radius: appTheme.controlRadiusSmall
        color: root.colBase
        clip: true

        // The plot item paints a square opaque surface. Its margin keeps
        // the corners inside the rounded well; plotPadding adds the rest
        // of the inset, so the plot sits spaceSm inside the well.
        EditorScopeItem {
            id: scopePlot
            objectName: "editorScopePlot"
            anchors.fill: parent
            anchors.margins: appTheme.spaceXs
            plotPadding: appTheme.spaceSm - appTheme.spaceXs
            plotType: root.plotType
            gain: root.gain
            slot: root.slot
            controller: root.scopeController
            backgroundColor: root.colBase
            gridColor: root.colGrid
            borderColor: root.colPlotBorder
            markerColor: root.colMarker
            labelColor: root.colMuted
            labelFont: Qt.font({ family: appTheme.dataFontFamily,
                                 pixelSize: appTheme.fontSizeMicro })
            histogramRedColor: root.colHistogramRed
            histogramGreenColor: root.colHistogramGreen
            histogramBlueColor: root.colHistogramBlue
            // Color probe markers (#1388), in the colors of the viewport markers.
            probeModel: root.editorSession ? root.editorSession.colorProbe : null
            probeRingColor: appTheme.maskOverlayControlColor
            probeOutlineColor: appTheme.maskOverlayControlOutlineColor
            probeRedColor: appTheme.plotChannelRedColor
            probeGreenColor: appTheme.plotChannelGreenColor
            probeBlueColor: appTheme.plotChannelBlueColor
            probeFont: Qt.font({ family: appTheme.dataFontFamily,
                                 pixelSize: appTheme.fontSizeMicro,
                                 weight: Font.Bold })
            Accessible.ignored: true
        }

        Label {
            id: scopeEmptyLabel
            objectName: "editorScopeEmptyLabel"
            anchors.centerIn: parent
            width: parent.width - 2 * appTheme.spaceSm
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
            text: root.editorSession && root.editorSession.hasImage
                  ? qsTr("Reading display scope")
                  : qsTr("Select an image to view scopes")
            color: root.colMuted
            font.family: theme ? theme.uiFontFamily : appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeCaption
            visible: !root.hasData
            Accessible.role: Accessible.StaticText
            Accessible.name: text
        }
    }
}
