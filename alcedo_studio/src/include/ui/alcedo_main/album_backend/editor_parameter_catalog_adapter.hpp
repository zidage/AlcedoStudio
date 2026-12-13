//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QObject>
#include <QString>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>

namespace alcedo::ui {

/**
 * @brief QML view over EditorParameterCatalog (QML type `EditorParameterCatalog`).
 *
 * The RAW Decode, Geometry, and Display Transform panels and the white balance sliders read
 * their option lists, ranges, and defaults here and build their parameter writes with the
 * catalog conversions. Labels are the English catalog
 * text; the panels translate them with qsTr in their own translation context.
 */
class EditorParameterCatalogAdapter : public QObject {
  Q_OBJECT

 public:
  explicit EditorParameterCatalogAdapter(QObject* parent = nullptr);

  /// The `editor.catalog` form of @p field. An empty map for a field that is not in the catalog.
  Q_INVOKABLE QVariantMap  entry(const QString& field) const;

  /// The `editor.catalog` form of property @p name of object field @p field, or an empty map.
  Q_INVOKABLE QVariantMap  propertySpec(const QString& field, const QString& name) const;

  /// Position on the Kelvin white balance rail (EditorParameterSliderScale::KelvinPivot) of
  /// @p kelvin, and the Kelvin value of rail @p position.
  Q_INVOKABLE int    kelvinToSliderPosition(double kelvin) const;
  Q_INVOKABLE double sliderPositionToKelvin(int position) const;

  /// The `{value, label}` choices of option property @p name of @p field, in menu order.
  Q_INVOKABLE QVariantList options(const QString& field, const QString& name) const;

  /// True when the display transform reads the peak luminance for @p encodingEotf (the EOTF class
  /// HDR). The panel enables Peak Luminance for such an EOTF only.
  Q_INVOKABLE bool         odtEotfReadsPeakLuminance(const QString& encodingEotf) const;

  /// True when @p film is a colour reversal film: the film print then has no print material, and
  /// its flare slider is the flare of the loupe.
  Q_INVOKABLE bool         filmIsReversal(const QString& film) const;

  /// True when @p film on @p printMaterial has the scan form (print material Negative Scan with a
  /// negative): the film print then has no enlarger, so it reads no Enlarger flare.
  Q_INVOKABLE bool filmIsNegativeScan(const QString& film, const QString& printMaterial) const;

  /**
   * @brief Entries of film print browser list @p list ("negative", "reversal", or "print"), in
   *        browser order.
   *
   * Each entry is `{value, label, list, brand, family, shortLabel, shape, colors}`. `label` is the
   * catalog name, `colors` holds 1 to 3 `#rrggbb` swatch colours. See FilmPresentation.
   */
  Q_INVOKABLE QVariantList filmBrowserEntries(const QString& list) const;

  /// The browser entry of film or print material @p id, or an empty map.
  Q_INVOKABLE QVariantMap  filmBrowserEntry(const QString& id) const;

  /// The `{name, color}` brands of the film print browser, in browser order.
  Q_INVOKABLE QVariantList filmBrands() const;

  /// The film that a change to film list @p list ("negative" or "reversal") selects first.
  Q_INVOKABLE QString      filmDefault(const QString& list) const;

  /// The Film Grain value (UI percent) that a change of the display transform method from
  /// @p previousMethod to @p method writes after the method, or undefined when the rule writes
  /// nothing. See EditorParameterCatalog::FilmGrainAfterMethodChange.
  Q_INVOKABLE QVariant     filmGrainAfterMethodChange(const QString& previousMethod,
                                                      const QString& method, double filmGrain) const;

  /// UI value of the default of object field @p field.
  Q_INVOKABLE QVariantMap  uiDefault(const QString& field) const;

  /// UI value of object field @p field from its snapshot entry (Model JSON or the panel
  /// projection form). An empty map (and a warning) when the entry is not valid.
  Q_INVOKABLE QVariantMap  uiValue(const QString& field, const QVariant& snapshotEntry) const;

  /**
   * @brief Parameter JSON from the panel state, or from the changed manual geometry fields.
   *
   * @return The compact JSON for submitPatch, or an empty string when the state is not valid.
   *         The failure detail goes to the warning log; submitPatch rejects the empty string.
   */
  Q_INVOKABLE QString      modelParamsJson(const QString& field, const QVariantMap& uiState) const;

  /**
   * @brief Apply the Geometry panel constraint to the crop state after the change @p driver.
   *
   * @param driver `none`, `position`, `width`, `height`, `rotation`, `aspect_preset`, or
   *        `aspect_size`.
   * @param sourceWidth,sourceHeight Presented source size, zero when no frame is presented.
   * @return The complete constrained state, or an empty map (and a warning) when @p cropState
   *         is not valid.
   */
  Q_INVOKABLE QVariantMap  constrainCrop(const QVariantMap& cropState, const QString& driver,
                                         int sourceWidth, int sourceHeight,
                                         bool useProjectiveCrop = false) const;

  /// Map a complete crop value between stored and displayed axes for the given orientation.
  Q_INVOKABLE QVariantMap  projectCrop(const QVariantMap& cropState, const QString& orientation,
                                       bool toDisplayed) const;

  /// Constrain a displayed crop in the stored axes, then project the accepted value back.
  Q_INVOKABLE QVariantMap  constrainDisplayedCrop(const QVariantMap& cropState,
                                                  const QString& driver, int sourceWidth,
                                                  int            sourceHeight,
                                                  const QString& orientation,
                                                  bool useProjectiveCrop = false) const;

  /// Convert a complete or partial manual transform between stored and displayed axes.
  Q_INVOKABLE QVariantMap projectTransform(QVariantMap values, const QString& orientation,
                                          bool toDisplayed) const;

  /// Restore saved crop controls in displayed axes, resolving a legacy ratio when source size is
  /// known.
  Q_INVOKABLE QVariantMap  restoreCrop(const QVariantMap& entry, int sourceWidth,
                                       int sourceHeight) const;

  /// Effective aspect ratio in the given crop axes, or undefined for Free.
  Q_INVOKABLE QVariant     cropLockedAspectRatio(const QVariantMap& cropState) const;
};

}  // namespace alcedo::ui
