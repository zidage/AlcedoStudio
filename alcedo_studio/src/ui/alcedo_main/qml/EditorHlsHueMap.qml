import QtQuick

// Hue map of the Selective Color section (EY4, #1460). The x axis is the Rec.709 display hue from
// 330 to 330 degrees. From the top: the share of each band (its kernel weight divided by the sum
// of the weights; the active band filled in its color), the input colors, and the colors after
// every adjustment of the model. All values come from the EditorHlsModel (`hueMap`), which uses
// the formula of the HLS kernel. A press selects the band with the largest weight at that hue; a
// drag of one of the two marks of the active band (its weight 0.5) sets its Hue Smoothness. Over
// the map, a line follows the pointer and the display hue before and after the adjustments shows
// at the top left. Optional flickable must expose beginInputLock / endInputLock.
Item {
    id: map

    property var model: null
    property var flickable: null
    property string accessibleName: ""

    readonly property int curveHeight: appTheme.hlsHueMapCurveHeight
    readonly property int stripHeight: appTheme.hlsHueMapStripHeight
    readonly property real inputStripY: curveHeight + 1
    readonly property real outputStripY: inputStripY + stripHeight + 1
    // Pointer distance in px that grabs a width mark.
    readonly property real markHitRadius: appTheme.plotCurveHitRadius
    // Shares below this value draw no line: the lines would lie on the bottom of the area.
    readonly property real minimumDrawnShare: 0.02
    readonly property var mapData: model ? model.hueMap : null
    readonly property var swatches: model ? model.hueSwatches : []
    readonly property int activeIndex: model ? model.activeHueIndex : 0
    property real pointerPosition: -1
    property bool _draggingEdge: false
    property bool _scrollLocked: false

    implicitHeight: outputStripY + stripHeight

    Accessible.role: Accessible.Graphic
    Accessible.name: accessibleName

    onMapDataChanged: canvas.requestPaint()
    onPointerPositionChanged: canvas.requestPaint()

    function edgeX(index) {
        if (!mapData || !mapData.activeEdges)
            return -1
        return mapData.activeEdges[index] * width
    }

    function nearEdge(x, y) {
        if (y > curveHeight)
            return false
        return Math.abs(edgeX(0) - x) <= markHitRadius || Math.abs(edgeX(1) - x) <= markHitRadius
    }

    function setScrollLock(lock) {
        if (!flickable)
            return
        if (lock && !_scrollLocked && typeof flickable.beginInputLock === "function") {
            flickable.beginInputLock()
            _scrollLocked = true
        } else if (!lock && _scrollLocked) {
            if (typeof flickable.endInputLock === "function")
                flickable.endInputLock()
            _scrollLocked = false
        }
    }

    function readoutText(hue) {
        return hue < 0 ? "–" : Math.round(hue) + "°"
    }

    Canvas {
        id: canvas
        anchors.fill: parent
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            var ctx = getContext("2d")
            ctx.reset()
            var w = width
            var h = height
            var r = appTheme.controlRadiusSmall
            ctx.beginPath()
            ctx.roundedRect(0, 0, w, h, r, r)
            ctx.clip()
            ctx.fillStyle = appTheme.plotSurfaceColor
            ctx.fillRect(0, 0, w, h)
            var data = map.mapData
            if (!data || !data.shares)
                return

            var shares = data.shares
            var top = 4
            var bottom = map.curveHeight - 2
            function yOf(share) { return bottom - share * (bottom - top) }
            function tracePath(values) {
                var n = values.length
                for (var i = 0; i < n; ++i) {
                    var x = i / (n - 1) * w
                    if (i === 0)
                        ctx.moveTo(x, yOf(values[i]))
                    else
                        ctx.lineTo(x, yOf(values[i]))
                }
            }

            // A share line only where the band has a share, so the lines draw no baseline.
            function traceWhereShared(values) {
                var drawing = false
                for (var i = 0; i < values.length; ++i) {
                    if (values[i] < map.minimumDrawnShare) {
                        drawing = false
                        continue
                    }
                    var x = i / (values.length - 1) * w
                    if (drawing) {
                        ctx.lineTo(x, yOf(values[i]))
                    } else {
                        ctx.moveTo(x, yOf(values[i]))
                        drawing = true
                    }
                }
            }

            // Shares of the other bands: quiet lines.
            var label = appTheme.plotLabelColor
            ctx.lineWidth = 1
            ctx.strokeStyle = Qt.rgba(label.r, label.g, label.b, appTheme.plotInactiveLineOpacity)
            for (var band = 0; band < shares.length; ++band) {
                if (band === map.activeIndex)
                    continue
                ctx.beginPath()
                traceWhereShared(shares[band])
                ctx.stroke()
            }

            // The active band: filled in its color, outlined in the plot line color.
            var active = shares[map.activeIndex]
            if (active) {
                var swatch = map.swatches[map.activeIndex]
                var c = swatch ? swatch.color : appTheme.plotLineColor
                ctx.beginPath()
                tracePath(active)
                ctx.lineTo(w, bottom)
                ctx.lineTo(0, bottom)
                ctx.closePath()
                ctx.fillStyle = Qt.rgba(c.r, c.g, c.b, appTheme.hlsHueMapShareFillOpacity)
                ctx.fill()
                ctx.beginPath()
                traceWhereShared(active)
                ctx.lineWidth = appTheme.plotLineWidth
                ctx.strokeStyle = appTheme.plotLineColor
                ctx.stroke()
            }

            // Width marks of the active band.
            ctx.fillStyle = appTheme.plotLineColor
            for (var e = 0; e < 2; ++e) {
                var ex = Math.round(map.edgeX(e))
                ctx.fillRect(ex - 1, bottom - map.stripHeight + 1, 2, map.stripHeight - 1)
            }

            function strip(stops, y) {
                if (!stops || stops.length === 0)
                    return
                var g = ctx.createLinearGradient(0, 0, w, 0)
                for (var i = 0; i < stops.length; ++i)
                    g.addColorStop(stops[i].position, stops[i].color)
                ctx.fillStyle = g
                ctx.fillRect(0, y, w, map.stripHeight)
            }
            strip(data.inputStops, map.inputStripY)
            strip(data.outputStops, map.outputStripY)

            if (map.pointerPosition >= 0) {
                ctx.fillStyle = appTheme.plotPointerLineColor
                ctx.fillRect(Math.round(map.pointerPosition * w), 0, 1, h)
            }
        }
    }

    // In and Out display hues at the pointer, as the Tone Curve pointer readout.
    Row {
        id: readout
        objectName: "lookHlsHueMapReadout"
        x: appTheme.spaceXs + 2
        y: 2
        spacing: appTheme.spaceXs
        visible: map.pointerPosition >= 0 && map.model !== null
        // map.mapData changes with each value of the model, so the readout follows the edits.
        readonly property var values: visible && map.mapData
                                      ? map.model.hueMapReadout(map.pointerPosition) : null
        Text {
            text: qsTr("In")
            color: appTheme.plotLabelColor
            font.family: appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeMicro
        }
        Text {
            text: readout.values ? map.readoutText(readout.values.inputHue) : ""
            color: appTheme.textColor
            font.family: appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeMicro
        }
        Text {
            text: qsTr("Out")
            color: appTheme.plotLabelColor
            font.family: appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeMicro
        }
        Text {
            text: readout.values ? map.readoutText(readout.values.outputHue) : ""
            color: appTheme.textColor
            font.family: appTheme.uiFontFamily
            font.pixelSize: appTheme.fontSizeMicro
        }
    }

    MouseArea {
        anchors.fill: parent
        enabled: map.enabled && map.model !== null
        hoverEnabled: true
        cursorShape: map._draggingEdge || (containsMouse && map.nearEdge(mouseX, mouseY))
                     ? Qt.SizeHorCursor : Qt.PointingHandCursor
        function positionOf(x) { return Math.max(0, Math.min(1, x / Math.max(1, map.width))) }
        onPositionChanged: function (mouse) {
            map.pointerPosition = positionOf(mouse.x)
            if (map._draggingEdge)
                map.model.updateHueSmoothnessDrag(map.model.hueSmoothnessAtMapPosition(positionOf(mouse.x)))
        }
        onExited: {
            if (!map._draggingEdge)
                map.pointerPosition = -1
        }
        onPressed: function (mouse) {
            if (map.nearEdge(mouse.x, mouse.y)) {
                map._draggingEdge = true
                map.setScrollLock(true)
                map.model.beginHueSmoothnessDrag()
                return
            }
            map.model.selectHueIndex(map.model.bandIndexAtMapPosition(positionOf(mouse.x)))
        }
        onReleased: {
            if (!map._draggingEdge)
                return
            map._draggingEdge = false
            map.setScrollLock(false)
            map.model.finishHueSmoothnessDrag()
            if (!containsMouse)
                map.pointerPosition = -1
        }
        onCanceled: {
            if (!map._draggingEdge)
                return
            map._draggingEdge = false
            map.setScrollLock(false)
            map.model.finishHueSmoothnessDrag()
            map.pointerPosition = -1
        }
    }
}
