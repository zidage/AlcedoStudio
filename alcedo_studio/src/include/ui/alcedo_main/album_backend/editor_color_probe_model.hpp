//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QObject>
#include <QVariantList>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "edit/runtime/curve_input_histogram.hpp"
#include "edit/scope/scope_analyzer.hpp"

namespace alcedo::ui {

/// A point of the color probe (#1388): its number (kLiveNumber for the live sample, 1 to
/// kMaxPins for a pin) and its image UV (0..1 over the render reference).
struct ColorProbePoint {
  int   number                                                 = 0;
  float u                                                      = 0.0f;
  float v                                                      = 0.0f;

  auto  operator==(const ColorProbePoint& other) const -> bool = default;
};

/// The reading of one point from the staged frame of a photo slot: the value, or `inside` false
/// when the point lies outside the region of that frame.
struct ColorProbeReading {
  ColorProbePoint         point  = {};
  bool                    inside = false;
  alcedo::ScopeProbeValue value  = {};
  /// Where the pixel of the point lies across the frame, 0 (left column) to 1 (right column):
  /// x / (frame width - 1), as the waveform kernels place a pixel in their columns.
  float                   column = 0.0f;
};

/**
 * @brief The samples of the color probe of the editor (#1388).
 *
 * Owns the live sample, which follows the pointer over the photograph, and up to kMaxPins
 * pinned samples, numbered 1 to kMaxPins, with the display-encoded R, G, B of each photo slot.
 * The scopes and the viewport read the samples from here; the session sends the points to the
 * scope controller (`PointsChanged`, ProbePoints) and gives the readings back
 * (ApplyReadings).
 *
 * Pins: pinLivePoint pins the live sample at the lowest free number; with kMaxPins pins it
 * replaces the oldest pin, which keeps its number. The pin starts with the values of the live
 * sample. Pins belong to the open image: they are not saved, and Clear (a change of image)
 * removes them with the live sample.
 *
 * Values: a reading applies to the sample of its number only while the sample is still at the
 * reading's point, so a reading of an earlier pointer position never lands on the current one.
 * A point outside the frame of a slot keeps its last value there and is marked `outside`.
 *
 * Comparison: while a comparison is shown (SetComparisonActive) each sample has the values of
 * photo slot 1 (side B) beside those of slot 0 (side A). When the comparison ends the values of
 * slot 1 are dropped, and readings of slot 1 no longer apply.
 *
 * Curve inputs: with a curve input map (SetCurveInputMap, the map of the Tone Curve histogram)
 * each sample also has the red, green, and blue at the input of the Curve, on the curve axis
 * (SampleCurveInputMap at its point). The model reads them when a point moves or the map
 * changes, so they always belong to the current points. Without a map no sample has them.
 *
 * Threading: GUI thread only.
 */
class EditorColorProbeModel final : public QObject {
  Q_OBJECT
  /// Whether the scope analyzer can read probe values; without it the editor shows no probe.
  Q_PROPERTY(bool available READ available NOTIFY AvailableChanged)
  /// The samples, pins by number and then the live sample. Each entry: number (0 for the live
  /// sample), live, order (the order of pinning, 0 for the live sample), u, v, valid, outside,
  /// red, green, blue (0 to 255 codes), color (these of photo slot 0), slots (per photo slot a
  /// map of valid, outside, red, green, blue, color), and curveValid with curveRed, curveGreen,
  /// curveBlue (the curve inputs, ACEScc).
  Q_PROPERTY(QVariantList samples READ samples NOTIFY SamplesChanged)
  /// Whether a comparison is shown: the samples then have values of photo slot 1 (side B).
  Q_PROPERTY(bool comparisonActive READ comparison_active NOTIFY ComparisonActiveChanged)
  Q_PROPERTY(bool hasLiveSample READ has_live_sample NOTIFY SamplesChanged)
  Q_PROPERTY(int pinCount READ pin_count NOTIFY SamplesChanged)

 public:
  static constexpr int kMaxPins        = 4;
  static constexpr int kLiveNumber     = 0;
  /// Photo slot 0 (the editor, side A of a comparison) and photo slot 1 (side B).
  static constexpr int kPhotoSlotCount = 2;

  /// The value of a sample in one photo slot.
  struct SlotValue {
    alcedo::ScopeProbeValue value   = {};
    /// A reading has set `value`.
    bool                    valid   = false;
    /// The last reading found the point outside the frame of the slot; `value` is older.
    bool                    outside = false;
    /// The column of the point across the frame of `value` (ColorProbeReading::column).
    float                   column  = 0.0f;
  };

  struct Sample {
    ColorProbePoint                        point     = {};
    /// The order of pinning; the oldest pin has the smallest. 0 for the live sample.
    std::uint64_t                          pin_order = 0;
    std::array<SlotValue, kPhotoSlotCount> values    = {};
    /// Red, green, and blue at the input of the Curve (ACEScc); unset without a curve input map.
    std::optional<std::array<float, 3>>    curve_input;
  };

  explicit EditorColorProbeModel(QObject* parent = nullptr);

  [[nodiscard]] auto available() const -> bool { return available_; }
  void               SetAvailable(bool available);
  [[nodiscard]] auto samples() const -> QVariantList;
  [[nodiscard]] auto has_live_sample() const -> bool { return live_.has_value(); }
  [[nodiscard]] auto pin_count() const -> int { return static_cast<int>(pins_.size()); }

  /// The live sample, if the pointer is over the photograph.
  [[nodiscard]] auto live_sample() const -> const std::optional<Sample>& { return live_; }
  /// The pins in order of number.
  [[nodiscard]] auto pins() const -> const std::vector<Sample>& { return pins_; }
  /// The points to read: the pins in order of number, then the live sample.
  [[nodiscard]] auto ProbePoints() const -> std::vector<ColorProbePoint>;

  /// Moves the live sample to image UV @p u, @p v (each clamped to [0, 1]).
  Q_INVOKABLE void   setLivePoint(qreal u, qreal v);
  Q_INVOKABLE void   clearLivePoint();
  /// Pins the live sample; returns the number of the pin, or 0 without a live sample.
  Q_INVOKABLE int    pinLivePoint();
  Q_INVOKABLE void   removePin(int number);
  Q_INVOKABLE void   clearPins();
  /// Removes the pins and the live sample (a change of image).
  void               Clear();

  [[nodiscard]] auto comparison_active() const -> bool { return comparison_active_; }
  /// Shows or ends a comparison; ending it drops the values of photo slot 1.
  void               SetComparisonActive(bool active);

  /// Applies the readings of photo slot @p slot. Readings of slot 1 apply only during a
  /// comparison.
  void               ApplyReadings(int slot, const std::vector<ColorProbeReading>& readings);

  /// The map that the curve inputs of the samples come from; null removes them.
  void               SetCurveInputMap(std::shared_ptr<const alcedo::CurveInputMap> map);

 signals:
  void AvailableChanged();
  void ComparisonActiveChanged();
  /// The set of points changed: the session asks for new readings.
  void PointsChanged();
  void SamplesChanged();

 private:
  [[nodiscard]] auto FindSample(int number) -> Sample*;
  [[nodiscard]] auto LowestFreePinNumber() const -> int;
  /// The curve input at @p point, or unset without a map.
  [[nodiscard]] auto CurveInputAt(const ColorProbePoint& point) const
      -> std::optional<std::array<float, 3>>;

  std::optional<Sample>                        live_;
  std::vector<Sample>                          pins_;
  std::shared_ptr<const alcedo::CurveInputMap> curve_map_;
  std::uint64_t                                next_pin_order_    = 1;
  bool                                         available_         = false;
  bool                                         comparison_active_ = false;
};

}  // namespace alcedo::ui
