//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/editor_hls_model.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QVariantMap>
#include <algorithm>
#include <array>
#include <cmath>

#include "edit/operators/models/hls_band_display.hpp"

namespace alcedo::ui {
namespace {

static_assert(hls::kBandCount == alcedo::kHlsHueBinCount, "the panel shows every HLS hue bin");

auto ClampHueShift(float v) -> float {
  return std::clamp(v, -hls::kMaxHueShiftDegrees, hls::kMaxHueShiftDegrees);
}

auto ClampAdj(float v) -> float { return std::clamp(v, hls::kAdjUiMin, hls::kAdjUiMax); }

auto ClampHueRange(float v) -> float { return std::max(v, 1.0f); }

/// Position in [0, 1] of the hue map sample @p index.
auto SamplePosition(int index) -> float {
  return static_cast<float>(index) / static_cast<float>(EditorHlsModel::kHueMapSampleCount - 1);
}

/// The values of each hue map sample that do not depend on the bands: its display color, its
/// ACEScc AP1 color, and its kernel hue. Computed once.
struct HueMapSample {
  alcedo::HlsRgb display{};
  alcedo::HlsRgb acescc{};
  float          kernel_hue = 0.0f;
};

auto HueMapSamples() -> const std::array<HueMapSample, EditorHlsModel::kHueMapSampleCount>& {
  static const auto samples = [] {
    std::array<HueMapSample, EditorHlsModel::kHueMapSampleCount> out{};
    for (int i = 0; i < EditorHlsModel::kHueMapSampleCount; ++i) {
      const float display = hls::HueMapDisplayHue(SamplePosition(i));
      auto&       sample  = out[static_cast<std::size_t>(i)];
      sample.display      = alcedo::HlsDisplayColor(display);
      sample.acescc       = alcedo::HlsDisplayHueToAcescc(display);
      sample.kernel_hue   = alcedo::HlsKernelHueOfDisplayHue(display);
    }
    return out;
  }();
  return samples;
}

auto Stop(float position, const alcedo::HlsRgb& srgb) -> QVariantMap {
  QVariantMap stop;
  stop.insert(QStringLiteral("position"), position);
  stop.insert(QStringLiteral("color"), hls::DisplayQColor(srgb));
  return stop;
}

/// Kernel hue at the map position @p position.
auto KernelHueAtMapPosition(double position) -> float {
  return alcedo::HlsKernelHueOfDisplayHue(
      hls::HueMapDisplayHue(static_cast<float>(std::clamp(position, 0.0, 1.0))));
}

}  // namespace

EditorHlsModel::EditorHlsModel(QObject* parent) : EditorAdjustmentModelBase(parent) {
  setFieldKey(QStringLiteral("hls"));
  setLabel(QStringLiteral("Selective Color"));
  loadActiveProfile();
}

void EditorHlsModel::setActiveHueIndex(int index) {
  const int clamped = std::clamp(index, 0, hls::kBandCount - 1);
  if (activeHueIndex_ == clamped) {
    return;
  }
  saveActiveProfile();
  activeHueIndex_ = clamped;
  loadActiveProfile();
  emit activeHueIndexChanged();
  emit activeProfileChanged();
  emit previewChanged();
}

auto EditorHlsModel::targetHue() const -> double {
  return bandCenters_[static_cast<size_t>(activeHueIndex_)];
}

auto EditorHlsModel::defaultHueSmoothness() const -> double {
  return namedLayout_ ? alcedo::kHlsNamedBandWidths[static_cast<size_t>(activeHueIndex_)]
                      : alcedo::kHlsUniformBandWidth;
}

void EditorHlsModel::setHueShift(double value) { applyHueShift(value); }

void EditorHlsModel::setLightness(double value) { applyLightness(value); }

void EditorHlsModel::setChroma(double value) { applyChroma(value); }

void EditorHlsModel::setHueSmoothness(double value) { applyHueSmoothness(value); }

auto EditorHlsModel::hueSwatches() const -> QVariantList {
  const auto   payload = currentPayload();
  QVariantList list;
  list.reserve(hls::kBandCount);
  for (int i = 0; i < hls::kBandCount; ++i) {
    const float center  = bandCenters_[static_cast<size_t>(i)];
    const float display = alcedo::HlsDisplayHueOfKernelHue(center);
    QVariantMap entry;
    entry.insert(QStringLiteral("index"), i);
    entry.insert(QStringLiteral("hue"), center);
    entry.insert(QStringLiteral("color"), hls::DisplayQColor(alcedo::HlsDisplayColor(display)));
    entry.insert(QStringLiteral("outputColor"),
                 hls::DisplayQColor(alcedo::HlsAcesccToDisplay(
                     alcedo::ApplyHlsToAcescc(alcedo::HlsDisplayHueToAcescc(display), payload))));
    list.push_back(entry);
  }
  return list;
}

auto EditorHlsModel::hueMap() const -> QVariantMap {
  const auto&                                       samples = HueMapSamples();
  const auto                                        payload = currentPayload();
  QVariantList                                      input_stops;
  QVariantList                                      output_stops;
  std::array<QVariantList, alcedo::kHlsHueBinCount> shares;
  input_stops.reserve(kHueMapSampleCount);
  output_stops.reserve(kHueMapSampleCount);
  for (int i = 0; i < kHueMapSampleCount; ++i) {
    const auto& sample   = samples[static_cast<std::size_t>(i)];
    const float position = SamplePosition(i);
    input_stops.push_back(Stop(position, sample.display));
    output_stops.push_back(Stop(
        position, alcedo::HlsAcesccToDisplay(alcedo::ApplyHlsToAcescc(sample.acescc, payload))));
    const auto band_shares = alcedo::HlsBandShares(sample.kernel_hue, payload.hue_bins,
                                                   payload.h_range_table, payload.band_formula);
    for (std::size_t band = 0; band < band_shares.size(); ++band) {
      shares[band].push_back(band_shares[band]);
    }
  }
  QVariantList share_lists;
  for (auto& list : shares) {
    share_lists.push_back(list);
  }
  const auto  active = static_cast<size_t>(activeHueIndex_);
  const float center = bandCenters_[active];
  // The width marks: the reach on each side (Reach), or the weight 0.5 (weighted mean).
  float       lower  = ClampHueRange(hueRangeTable_[active]);
  float       upper  = lower;
  if (bandFormula_ == alcedo::HlsBandFormula::Reach) {
    const auto reach = alcedo::HlsBandReaches(payload.hue_bins, payload.h_range_table);
    lower            = reach.lower[active];
    upper            = reach.upper[active];
  }
  QVariantMap map;
  map.insert(QStringLiteral("inputStops"), input_stops);
  map.insert(QStringLiteral("outputStops"), output_stops);
  map.insert(QStringLiteral("shares"), share_lists);
  map.insert(QStringLiteral("activeEdges"),
             QVariantList{hls::HueMapPosition(alcedo::HlsDisplayHueOfKernelHue(center - lower)),
                          hls::HueMapPosition(alcedo::HlsDisplayHueOfKernelHue(center + upper))});
  return map;
}

auto EditorHlsModel::hueShiftRail() const -> QVariantList {
  return railStops(0, -hls::kMaxHueShiftDegrees, hls::kMaxHueShiftDegrees);
}

auto EditorHlsModel::lightnessRail() const -> QVariantList {
  return railStops(1, hls::kAdjUiMin, hls::kAdjUiMax);
}

auto EditorHlsModel::chromaRail() const -> QVariantList {
  return railStops(2, hls::kAdjUiMin, hls::kAdjUiMax);
}

auto EditorHlsModel::bandIndexAtMapPosition(double position) const -> int {
  return alcedo::HlsDominantBandIndex(KernelHueAtMapPosition(position), bandCenters_,
                                      hueRangeTable_, bandFormula_);
}

auto EditorHlsModel::hueSmoothnessAtMapPosition(double position) const -> double {
  const float distance = hls::HueDistanceDegrees(
      KernelHueAtMapPosition(position), bandCenters_[static_cast<size_t>(activeHueIndex_)]);
  return std::round(std::clamp(distance, hls::kHueRangeUiMin, hls::kHueRangeUiMax));
}

auto EditorHlsModel::hueMapReadout(double position) const -> QVariantMap {
  const float display = hls::HueMapDisplayHue(static_cast<float>(std::clamp(position, 0.0, 1.0)));
  const auto  output  = alcedo::HlsAcesccToDisplay(
      alcedo::ApplyHlsToAcescc(alcedo::HlsDisplayHueToAcescc(display), currentPayload()));
  QVariantMap readout;
  readout.insert(QStringLiteral("inputHue"), display);
  readout.insert(QStringLiteral("outputHue"), alcedo::HlsHueOfDisplayColor(output));
  return readout;
}

void EditorHlsModel::selectHueIndex(int index) { setActiveHueIndex(index); }

void EditorHlsModel::selectBandAtKernelHue(double hue) {
  if (!std::isfinite(hue)) {
    return;
  }
  setActiveHueIndex(alcedo::HlsDominantBandIndex(static_cast<float>(hue), bandCenters_,
                                                 hueRangeTable_, bandFormula_));
}

void EditorHlsModel::beginHueShiftDrag() { beginDrag(DragTarget::HueShift); }

void EditorHlsModel::updateHueShiftDrag(double value) {
  if (!dragActive_ || dragTarget_ != DragTarget::HueShift) {
    return;
  }
  if (!applyHueShift(value)) {
    return;
  }
  submitInteractive();
}

void EditorHlsModel::finishHueShiftDrag() { finishDrag(); }

void EditorHlsModel::beginLightnessDrag() { beginDrag(DragTarget::Lightness); }

void EditorHlsModel::updateLightnessDrag(double value) {
  if (!dragActive_ || dragTarget_ != DragTarget::Lightness) {
    return;
  }
  if (!applyLightness(value)) {
    return;
  }
  submitInteractive();
}

void EditorHlsModel::finishLightnessDrag() { finishDrag(); }

void EditorHlsModel::beginChromaDrag() { beginDrag(DragTarget::Chroma); }

void EditorHlsModel::updateChromaDrag(double value) {
  if (!dragActive_ || dragTarget_ != DragTarget::Chroma) {
    return;
  }
  if (!applyChroma(value)) {
    return;
  }
  submitInteractive();
}

void EditorHlsModel::finishChromaDrag() { finishDrag(); }

void EditorHlsModel::beginHueSmoothnessDrag() { beginDrag(DragTarget::HueSmoothness); }

void EditorHlsModel::updateHueSmoothnessDrag(double value) {
  if (!dragActive_ || dragTarget_ != DragTarget::HueSmoothness) {
    return;
  }
  if (!applyHueSmoothness(value)) {
    return;
  }
  submitInteractive();
}

void EditorHlsModel::finishHueSmoothnessDrag() { finishDrag(); }

void EditorHlsModel::editHueShift(double value) {
  applyHueShift(value);
  submitInteractive();
  submitSettled();
  emit settledCommitted();
}

void EditorHlsModel::editLightness(double value) {
  applyLightness(value);
  submitInteractive();
  submitSettled();
  emit settledCommitted();
}

void EditorHlsModel::editChroma(double value) {
  applyChroma(value);
  submitInteractive();
  submitSettled();
  emit settledCommitted();
}

void EditorHlsModel::editHueSmoothness(double value) {
  applyHueSmoothness(value);
  submitInteractive();
  submitSettled();
  emit settledCommitted();
}

void EditorHlsModel::commitImmediately() {
  if (dragActive_) {
    dragActive_ = false;
    dragTarget_ = DragTarget::None;
    emit dragActiveChanged();
  }
  saveActiveProfile();
  submitSettled();
  emit settledCommitted();
}

void EditorHlsModel::resetActiveField(const QString& field) {
  const double default_width = defaultHueSmoothness();
  if (field.compare(QStringLiteral("hueShift"), Qt::CaseInsensitive) == 0) {
    applyHueShift(0.0);
  } else if (field.compare(QStringLiteral("lightness"), Qt::CaseInsensitive) == 0) {
    applyLightness(0.0);
  } else if (field.compare(QStringLiteral("chroma"), Qt::CaseInsensitive) == 0) {
    applyChroma(0.0);
  } else if (field.compare(QStringLiteral("hueSmoothness"), Qt::CaseInsensitive) == 0) {
    applyHueSmoothness(default_width);
  } else {
    applyHueShift(0.0);
    applyLightness(0.0);
    applyChroma(0.0);
    applyHueSmoothness(default_width);
  }
  saveActiveProfile();
  submitSettled();
  emit settledCommitted();
}

void EditorHlsModel::resetAllProfiles() {
  bandCenters_    = alcedo::kHlsNamedBandHues;
  namedLayout_    = true;
  bandFormula_    = alcedo::HlsBandFormula::Reach;
  hueShiftTable_  = {};
  lightnessTable_ = {};
  chromaTable_    = {};
  hueRangeTable_  = alcedo::kHlsNamedBandWidths;
  loadActiveProfile();
  emit activeHueIndexChanged();
  emit activeProfileChanged();
  emit previewChanged();
  submitSettled();
  emit settledCommitted();
}

auto EditorHlsModel::paramsJson() const -> QString { return buildParamsJson(); }

void EditorHlsModel::loadFromTables(const QVariantList& bandCenters,
                                    const QVariantList& hueAdjTable,
                                    const QVariantList& hueRangeTable, double targetHue,
                                    int bandFormula) {
  if (bandCenters.size() == hls::kBandCount) {
    for (int i = 0; i < hls::kBandCount; ++i) {
      bandCenters_[static_cast<size_t>(i)] = bandCenters[i].toFloat();
    }
  }
  namedLayout_ = bandCenters_ == alcedo::kHlsNamedBandHues;
  bandFormula_ = bandFormula == static_cast<int>(alcedo::HlsBandFormula::WeightedMean)
                     ? alcedo::HlsBandFormula::WeightedMean
                     : alcedo::HlsBandFormula::Reach;
  for (int i = 0; i < hls::kBandCount; ++i) {
    if (i < hueAdjTable.size()) {
      const QVariant entry = hueAdjTable[i];
      if (entry.canConvert<QVariantList>()) {
        const QVariantList triple = entry.toList();
        if (triple.size() >= 3) {
          hueShiftTable_[static_cast<size_t>(i)]  = ClampHueShift(triple[0].toFloat());
          lightnessTable_[static_cast<size_t>(i)] = ClampAdj(triple[1].toFloat());
          chromaTable_[static_cast<size_t>(i)]    = ClampAdj(triple[2].toFloat());
        }
      }
    }
    if (i < hueRangeTable.size()) {
      hueRangeTable_[static_cast<size_t>(i)] = ClampHueRange(hueRangeTable[i].toFloat());
    }
  }
  int nearest = 0;
  for (int i = 1; i < hls::kBandCount; ++i) {
    if (hls::HueDistanceDegrees(static_cast<float>(targetHue),
                                bandCenters_[static_cast<size_t>(i)]) <
        hls::HueDistanceDegrees(static_cast<float>(targetHue),
                                bandCenters_[static_cast<size_t>(nearest)])) {
      nearest = i;
    }
  }
  activeHueIndex_ = nearest;
  loadActiveProfile();
  emit activeHueIndexChanged();
  emit activeProfileChanged();
  emit previewChanged();
}

void EditorHlsModel::saveActiveProfile() {
  const size_t idx     = static_cast<size_t>(activeHueIndex_);
  hueShiftTable_[idx]  = hueShift_;
  lightnessTable_[idx] = lightness_;
  chromaTable_[idx]    = chroma_;
  hueRangeTable_[idx]  = hueSmoothness_;
}

void EditorHlsModel::loadActiveProfile() {
  const size_t idx = static_cast<size_t>(activeHueIndex_);
  hueShift_        = hueShiftTable_[idx];
  lightness_       = lightnessTable_[idx];
  chroma_          = chromaTable_[idx];
  hueSmoothness_   = hueRangeTable_[idx];
}

auto EditorHlsModel::applyHueShift(double value) -> bool {
  const float next = ClampHueShift(static_cast<float>(value));
  if (std::abs(next - hueShift_) < 1e-6f) {
    return false;
  }
  hueShift_ = next;
  saveActiveProfile();
  emit activeProfileChanged();
  emit previewChanged();
  return true;
}

auto EditorHlsModel::applyLightness(double value) -> bool {
  const float next = ClampAdj(static_cast<float>(value));
  if (std::abs(next - lightness_) < 1e-6f) {
    return false;
  }
  lightness_ = next;
  saveActiveProfile();
  emit activeProfileChanged();
  emit previewChanged();
  return true;
}

auto EditorHlsModel::applyChroma(double value) -> bool {
  const float next = ClampAdj(static_cast<float>(value));
  if (std::abs(next - chroma_) < 1e-6f) {
    return false;
  }
  chroma_ = next;
  saveActiveProfile();
  emit activeProfileChanged();
  emit previewChanged();
  return true;
}

auto EditorHlsModel::applyHueSmoothness(double value) -> bool {
  const float next = ClampHueRange(static_cast<float>(value));
  if (std::abs(next - hueSmoothness_) < 1e-6f) {
    return false;
  }
  hueSmoothness_ = next;
  saveActiveProfile();
  emit activeProfileChanged();
  emit previewChanged();
  return true;
}

void EditorHlsModel::beginDrag(DragTarget target) {
  dragActive_ = true;
  dragTarget_ = target;
  emit dragActiveChanged();
}

void EditorHlsModel::finishDrag() {
  if (!dragActive_) {
    return;
  }
  dragActive_ = false;
  dragTarget_ = DragTarget::None;
  emit dragActiveChanged();
  saveActiveProfile();
  submitSettled();
  emit settledCommitted();
}

void EditorHlsModel::submitInteractive() { submitNow(currentHlsWrite(), false); }

void EditorHlsModel::submitSettled() { submitNow(currentHlsWrite(), true); }

auto EditorHlsModel::currentPayload() const -> alcedo::HlsPayload {
  alcedo::HlsPayload payload;
  payload.hue_bins     = bandCenters_;
  payload.band_formula = bandFormula_;
  for (size_t i = 0; i < payload.hls_adj_table.size(); ++i) {
    payload.hls_adj_table[i] = {ClampHueShift(hueShiftTable_[i]),
                                ClampAdj(lightnessTable_[i]) / hls::kAdjUiToParamScale,
                                ClampAdj(chromaTable_[i]) / hls::kAdjUiToParamScale};
    payload.h_range_table[i] = ClampHueRange(hueRangeTable_[i]);
  }
  return payload;
}

auto EditorHlsModel::currentHlsWrite() const -> alcedo::HlsUpdate {
  const auto        payload = currentPayload();
  const size_t      active  = static_cast<size_t>(activeHueIndex_);
  alcedo::HlsUpdate update;
  update.hue_bins      = payload.hue_bins;
  update.hls_adj_table = payload.hls_adj_table;
  update.h_range_table = payload.h_range_table;
  update.target_hls    = {hls::WrapHueDegrees(bandCenters_[active]), hls::kFixedTargetLightness,
                          hls::kFixedTargetSaturation};
  update.hls_adj       = payload.hls_adj_table[active];
  update.h_range       = payload.h_range_table[active];
  update.l_range       = hls::kFixedLightnessRange;
  update.s_range       = hls::kFixedSaturationRange;
  update.band_formula  = payload.band_formula;
  return update;
}

auto EditorHlsModel::buildParamsJson() const -> QString {
  const auto payload = currentPayload();
  QJsonArray hue_bins;
  QJsonArray hls_adj_table;
  QJsonArray h_range_table;
  for (size_t i = 0; i < payload.hue_bins.size(); ++i) {
    hue_bins.append(payload.hue_bins[i]);
    const auto& row = payload.hls_adj_table[i];
    hls_adj_table.append(QJsonArray{row.h, row.l, row.s});
    h_range_table.append(payload.h_range_table[i]);
  }

  const size_t active  = static_cast<size_t>(activeHueIndex_);
  const auto&  row     = payload.hls_adj_table[active];
  QJsonArray   hls_adj = {row.h, row.l, row.s};
  QJsonArray   target_hls{hls::WrapHueDegrees(bandCenters_[active]), hls::kFixedTargetLightness,
                        hls::kFixedTargetSaturation};

  QJsonObject  hls_obj;
  hls_obj.insert(QStringLiteral("hue_bins"), hue_bins);
  hls_obj.insert(QStringLiteral("hls_adj_table"), hls_adj_table);
  hls_obj.insert(QStringLiteral("h_range_table"), h_range_table);
  hls_obj.insert(QStringLiteral("target_hls"), target_hls);
  hls_obj.insert(QStringLiteral("hls_adj"), hls_adj);
  hls_obj.insert(QStringLiteral("h_range"), payload.h_range_table[active]);
  hls_obj.insert(QStringLiteral("l_range"), hls::kFixedLightnessRange);
  hls_obj.insert(QStringLiteral("s_range"), hls::kFixedSaturationRange);
  hls_obj.insert(QStringLiteral("band_formula"), static_cast<int>(payload.band_formula));

  QJsonObject root;
  root.insert(QStringLiteral("HLS"), hls_obj);
  return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact));
}

auto EditorHlsModel::activeBandColorAcescc() const -> alcedo::HlsRgb {
  return alcedo::HlsDisplayHueToAcescc(
      alcedo::HlsDisplayHueOfKernelHue(bandCenters_[static_cast<size_t>(activeHueIndex_)]));
}

auto EditorHlsModel::railStops(int field, float minimum, float maximum) const -> QVariantList {
  const auto   color   = activeBandColorAcescc();
  auto         payload = currentPayload();
  auto&        row     = payload.hls_adj_table[static_cast<size_t>(activeHueIndex_)];
  QVariantList stops;
  stops.reserve(kRailStopCount);
  for (int i = 0; i < kRailStopCount; ++i) {
    const float position = static_cast<float>(i) / static_cast<float>(kRailStopCount - 1);
    const float value    = minimum + (maximum - minimum) * position;
    if (field == 0) {
      row.h = value;
    } else if (field == 1) {
      row.l = value / hls::kAdjUiToParamScale;
    } else {
      row.s = value / hls::kAdjUiToParamScale;
    }
    stops.push_back(
        Stop(position, alcedo::HlsAcesccToDisplay(alcedo::ApplyHlsToAcescc(color, payload))));
  }
  return stops;
}

}  // namespace alcedo::ui
