import QtQuick
import Alcedo.Main 1.0

// The tile layer of a Library photo view (LibraryTileLayer, #1550) with the theme colors of the
// Library cards (DESIGN.md "Library thumbnail cards") and the shared wave clock of the loading
// mark. The view sets the geometry, the pins, and the look values of its layout.
//
// The loading mark of a tile reads appTheme.loadingWavePhase, which ticks only while a holder
// holds it: the layer holds it while a tile in the view shows the mark (hasLoadingTiles).
LibraryTileLayer {
    id: layer

    library: appModules.library
    cardColor: appTheme.cardSurfaceColor
    cardHoverColor: appTheme.hoverColor
    wellColor: appTheme.bgBaseColor
    wellBorderColor: appTheme.dividerColor
    outlineColor: appTheme.textColor
    focusColor: appTheme.textMutedColor
    badgeColor: appTheme.bgDeepColor
    badgeBorderColor: appTheme.controlBorderColor
    iconColor: appTheme.textColor
    mutedIconColor: appTheme.textMutedColor
    dangerColor: appTheme.dangerColor
    dangerTintColor: appTheme.dangerTintColor
    markTileColor: appTheme.bgBaseColor
    markWaveColor: appTheme.textColor
    loadingAnimated: !appTheme.reduceMotion

    readonly property bool holdsLoadingWave: hasLoadingTiles && loadingAnimated && visible
    loadingPhase: holdsLoadingWave ? appTheme.loadingWavePhase : 0

    // AppTheme lets go of a destroyed holder by itself.
    onHoldsLoadingWaveChanged: appTheme.setLoadingWaveHolder(layer, holdsLoadingWave)
}
