import QtQuick

// Rail gradient of a Selective Color slider (EY4, #1460) from the nine stops
// [{position, color}] of an EditorHlsModel rail (hueShiftRail, lightnessRail, chromaRail):
// the active band color with each slider value after the adjustments of the model.
Gradient {
    id: gradient

    property var colorStops: []

    orientation: Gradient.Horizontal
    GradientStop { position: 0.0; color: gradient.colorStops.length > 0 ? gradient.colorStops[0].color : "transparent" }
    GradientStop { position: 0.125; color: gradient.colorStops.length > 1 ? gradient.colorStops[1].color : "transparent" }
    GradientStop { position: 0.25; color: gradient.colorStops.length > 2 ? gradient.colorStops[2].color : "transparent" }
    GradientStop { position: 0.375; color: gradient.colorStops.length > 3 ? gradient.colorStops[3].color : "transparent" }
    GradientStop { position: 0.5; color: gradient.colorStops.length > 4 ? gradient.colorStops[4].color : "transparent" }
    GradientStop { position: 0.625; color: gradient.colorStops.length > 5 ? gradient.colorStops[5].color : "transparent" }
    GradientStop { position: 0.75; color: gradient.colorStops.length > 6 ? gradient.colorStops[6].color : "transparent" }
    GradientStop { position: 0.875; color: gradient.colorStops.length > 7 ? gradient.colorStops[7].color : "transparent" }
    GradientStop { position: 1.0; color: gradient.colorStops.length > 8 ? gradient.colorStops[8].color : "transparent" }
}
