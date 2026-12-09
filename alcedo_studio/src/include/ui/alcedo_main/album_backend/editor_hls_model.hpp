//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QColor>
#include <QVariantList>
#include <QVariantMap>
#include <array>
#include <vector>

#include "edit/operators/models/hls_model.hpp"
#include "ui/alcedo_main/album_backend/editor_adjustment_models.hpp"
#include "ui/alcedo_main/editor_support/modules/hls.hpp"

namespace alcedo::ui {

/// Phase 6D selective HSL model (named bands: EY4, #1460). Owns the eight bands of the HLS that
/// the panel shows (centers, widths, adjustments) and the active band. Submits operator-shaped
/// params matching pipeline_io / ParamsForField(Hls):
///   {"HLS":{"hue_bins":[…],"hls_adj_table":[[h,l,s],…],"h_range_table":[…],
///            "target_hls":[h,0.5,0.5],"hls_adj":[h,l,s],"h_range":…, …}}
/// `hue_bins` are the centers that the model holds (the named bands, or the stored centers of an
/// older HLS with adjustments). Selecting a band only switches the active profile (no submit).
/// Slider edits submit interactive previews and one settled commit on release.
///
/// The display properties (swatches, hue map, rails) are Rec.709 colors from the HLS kernel
/// formula (`hls_band_display.hpp`); they change with each value of the model.
class EditorHlsModel : public EditorAdjustmentModelBase {
  Q_OBJECT
  Q_PROPERTY(
      int activeHueIndex READ activeHueIndex WRITE setActiveHueIndex NOTIFY activeHueIndexChanged)
  Q_PROPERTY(double targetHue READ targetHue NOTIFY activeHueIndexChanged)
  Q_PROPERTY(bool namedLayout READ namedLayout NOTIFY activeHueIndexChanged)
  Q_PROPERTY(double defaultHueSmoothness READ defaultHueSmoothness NOTIFY activeHueIndexChanged)
  Q_PROPERTY(double hueShift READ hueShift WRITE setHueShift NOTIFY activeProfileChanged)
  Q_PROPERTY(double lightness READ lightness WRITE setLightness NOTIFY activeProfileChanged)
  Q_PROPERTY(double chroma READ chroma WRITE setChroma NOTIFY activeProfileChanged)
  Q_PROPERTY(
      double hueSmoothness READ hueSmoothness WRITE setHueSmoothness NOTIFY activeProfileChanged)
  Q_PROPERTY(QVariantList hueSwatches READ hueSwatches NOTIFY previewChanged)
  Q_PROPERTY(QVariantMap hueMap READ hueMap NOTIFY previewChanged)
  Q_PROPERTY(QVariantList hueShiftRail READ hueShiftRail NOTIFY previewChanged)
  Q_PROPERTY(QVariantList lightnessRail READ lightnessRail NOTIFY previewChanged)
  Q_PROPERTY(QVariantList chromaRail READ chromaRail NOTIFY previewChanged)
  Q_PROPERTY(bool dragActive READ dragActive NOTIFY dragActiveChanged)

 public:
  /// Samples of the hue map from its left end to its right end.
  static constexpr int kHueMapSampleCount = 181;
  /// Stops of each slider rail.
  static constexpr int kRailStopCount     = 9;

  explicit EditorHlsModel(QObject* parent = nullptr);

  [[nodiscard]] auto                activeHueIndex() const -> int { return activeHueIndex_; }
  /// Plain load setter: switches active bin and loads that profile into the
  /// active sliders. Does not submit.
  void                              setActiveHueIndex(int index);

  /// Center of the active band on the kernel hue.
  [[nodiscard]] auto                targetHue() const -> double;
  /// The model holds the named bands (the panel shows names); false for the stored centers of an
  /// older HLS (the panel shows degrees).
  [[nodiscard]] auto                namedLayout() const -> bool { return namedLayout_; }
  /// Width that a reset gives the active band: its named width, or 45 for an older HLS.
  [[nodiscard]] auto                defaultHueSmoothness() const -> double;
  [[nodiscard]] auto                hueShift() const -> double { return hueShift_; }
  /// Plain load setter for the active profile. Does not submit.
  void                              setHueShift(double value);
  [[nodiscard]] auto                lightness() const -> double { return lightness_; }
  void                              setLightness(double value);
  [[nodiscard]] auto                chroma() const -> double { return chroma_; }
  void                              setChroma(double value);
  [[nodiscard]] auto                hueSmoothness() const -> double { return hueSmoothness_; }
  void                              setHueSmoothness(double value);

  /// One entry per band: {index, hue (center), color (band color), outputColor (the band color
  /// after the adjustments)}.
  [[nodiscard]] auto                hueSwatches() const -> QVariantList;
  /// The hue map, from display hue 330 to 330 (hls::kHueMapStartDisplayHue):
  /// {inputStops, outputStops: [{position, color}], shares: eight lists of
  /// kHueMapSampleCount band shares (alcedo::HlsBandShares, the formula of the kernel) at the
  /// same positions, activeEdges: [left, right] positions of the width marks of the active band:
  /// its reach on each side for the Reach formula, its weight 0.5 for the weighted mean}.
  [[nodiscard]] auto                hueMap() const -> QVariantMap;
  /// Rail stops [{position, color}]: the active band color with each slider value, after every
  /// adjustment of the model.
  [[nodiscard]] auto                hueShiftRail() const -> QVariantList;
  [[nodiscard]] auto                lightnessRail() const -> QVariantList;
  [[nodiscard]] auto                chromaRail() const -> QVariantList;

  [[nodiscard]] auto                dragActive() const -> bool { return dragActive_; }

  /// Band with the largest share at the map position @p position in [0, 1]
  /// (alcedo::HlsDominantBandIndex).
  [[nodiscard]] Q_INVOKABLE int     bandIndexAtMapPosition(double position) const;
  /// Hue Smoothness that puts the width mark of the active band at @p position: the hue
  /// distance from its center. A Reach mark stops at the center of the neighbor band.
  [[nodiscard]] Q_INVOKABLE double  hueSmoothnessAtMapPosition(double position) const;
  /// {inputHue, outputHue}: the display hue at @p position and the display hue after the
  /// adjustments (negative for a gray result).
  Q_INVOKABLE QVariantMap           hueMapReadout(double position) const;

  /// User swatch click: save current profile, switch bin, load profile (no submit).
  Q_INVOKABLE void                  selectHueIndex(int index);
  /// The HSL eyedropper (#1461): select the band of the model with the largest share at the
  /// kernel hue @p hue (degrees), as @ref selectHueIndex does. The stored HLS does not change.
  Q_INVOKABLE void                  selectBandAtKernelHue(double hue);

  Q_INVOKABLE void                  beginHueShiftDrag();
  Q_INVOKABLE void                  updateHueShiftDrag(double value);
  Q_INVOKABLE void                  finishHueShiftDrag();

  Q_INVOKABLE void                  beginLightnessDrag();
  Q_INVOKABLE void                  updateLightnessDrag(double value);
  Q_INVOKABLE void                  finishLightnessDrag();

  Q_INVOKABLE void                  beginChromaDrag();
  Q_INVOKABLE void                  updateChromaDrag(double value);
  Q_INVOKABLE void                  finishChromaDrag();

  Q_INVOKABLE void                  beginHueSmoothnessDrag();
  Q_INVOKABLE void                  updateHueSmoothnessDrag(double value);
  Q_INVOKABLE void                  finishHueSmoothnessDrag();

  Q_INVOKABLE void                  editHueShift(double value);
  Q_INVOKABLE void                  editLightness(double value);
  Q_INVOKABLE void                  editChroma(double value);
  Q_INVOKABLE void                  editHueSmoothness(double value);
  Q_INVOKABLE void                  commitImmediately();

  /// Reset the active profile field (or all four when field is empty) and settle.
  Q_INVOKABLE void                  resetActiveField(const QString& field);
  /// Reset every band: the named layout with no adjustment, in one settled write.
  Q_INVOKABLE void                  resetAllProfiles();
  [[nodiscard]] Q_INVOKABLE QString paramsJson() const;

  /// Load the bands of the node from the catalog UI value without submitting: @p bandCenters
  /// (`bands`), @p hueAdjTable ([hue shift, lightness, chroma] rows in panel units),
  /// @p hueRangeTable (`hue_smoothness`), @p targetHue (`hue`, selects the nearest band), and
  /// @p bandFormula (`band_formula`, alcedo::HlsBandFormula; another value loads Reach).
  Q_INVOKABLE void loadFromTables(const QVariantList& bandCenters, const QVariantList& hueAdjTable,
                                  const QVariantList& hueRangeTable, double targetHue,
                                  int bandFormula);

 signals:
  void activeHueIndexChanged();
  void activeProfileChanged();
  void previewChanged();
  void dragActiveChanged();
  void settledCommitted();

 private:
  enum class DragTarget { None, HueShift, Lightness, Chroma, HueSmoothness };

  void                 saveActiveProfile();
  void                 loadActiveProfile();
  auto                 applyHueShift(double value) -> bool;
  auto                 applyLightness(double value) -> bool;
  auto                 applyChroma(double value) -> bool;
  auto                 applyHueSmoothness(double value) -> bool;
  void                 beginDrag(DragTarget target);
  void                 finishDrag();
  void                 submitInteractive();
  void                 submitSettled();
  /// The HLS values that the model holds, in Model units.
  [[nodiscard]] auto   currentPayload() const -> alcedo::HlsPayload;
  [[nodiscard]] auto   currentHlsWrite() const -> alcedo::HlsUpdate;
  [[nodiscard]] auto   buildParamsJson() const -> QString;
  [[nodiscard]] auto   activeBandColorAcescc() const -> alcedo::HlsRgb;
  /// Rail stops of the active band with the field @p field (0 hue, 1 lightness, 2 chroma) from
  /// @p minimum to @p maximum in panel units.
  [[nodiscard]] auto   railStops(int field, float minimum, float maximum) const -> QVariantList;

  int                  activeHueIndex_ = 0;
  float                hueShift_       = 0.0f;
  float                lightness_      = 0.0f;
  float                chroma_         = 0.0f;
  float                hueSmoothness_  = alcedo::kHlsNamedBandWidths[0];

  HlsBandValues        bandCenters_    = alcedo::kHlsNamedBandHues;
  bool                 namedLayout_    = true;
  /// The formula of the HLS of the node; the panel writes it with every value.
  alcedo::HlsBandFormula bandFormula_  = alcedo::HlsBandFormula::Reach;

  hls::HlsProfileArray hueShiftTable_{};
  hls::HlsProfileArray lightnessTable_{};
  hls::HlsProfileArray chromaTable_{};
  hls::HlsProfileArray hueRangeTable_ = alcedo::kHlsNamedBandWidths;

  bool                 dragActive_    = false;
  DragTarget           dragTarget_    = DragTarget::None;
};

}  // namespace alcedo::ui
