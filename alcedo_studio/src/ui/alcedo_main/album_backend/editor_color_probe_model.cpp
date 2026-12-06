//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/editor_color_probe_model.hpp"

#include <QColor>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <utility>

namespace alcedo::ui {
namespace {

/// The 0 to 255 code of a display-encoded value.
auto Code(float value) -> int {
  return static_cast<int>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
}

/// The value of a sample in one photo slot: valid, outside, red, green, blue (0 to 255 codes),
/// and color.
auto SlotEntry(const EditorColorProbeModel::SlotValue& slot) -> QVariantMap {
  const int   red   = Code(slot.value.red);
  const int   green = Code(slot.value.green);
  const int   blue  = Code(slot.value.blue);
  QVariantMap entry;
  entry.insert(QStringLiteral("valid"), slot.valid);
  entry.insert(QStringLiteral("outside"), slot.outside);
  entry.insert(QStringLiteral("red"), red);
  entry.insert(QStringLiteral("green"), green);
  entry.insert(QStringLiteral("blue"), blue);
  entry.insert(QStringLiteral("color"), QColor(red, green, blue));
  return entry;
}

auto SampleEntry(const EditorColorProbeModel::Sample& sample) -> QVariantMap {
  QVariantList slot_entries;
  for (const auto& slot : sample.values) {
    slot_entries.push_back(SlotEntry(slot));
  }
  // The top-level values are those of photo slot 0: the editor, or side A of a comparison.
  QVariantMap entry = slot_entries.front().toMap();
  entry.insert(QStringLiteral("number"), sample.point.number);
  entry.insert(QStringLiteral("live"), sample.point.number == EditorColorProbeModel::kLiveNumber);
  entry.insert(QStringLiteral("order"), static_cast<qulonglong>(sample.pin_order));
  entry.insert(QStringLiteral("u"), static_cast<double>(sample.point.u));
  entry.insert(QStringLiteral("v"), static_cast<double>(sample.point.v));
  entry.insert(QStringLiteral("slots"), slot_entries);
  const auto curve = sample.curve_input.value_or(std::array<float, 3>{});
  entry.insert(QStringLiteral("curveValid"), sample.curve_input.has_value());
  entry.insert(QStringLiteral("curveRed"), static_cast<double>(curve[0]));
  entry.insert(QStringLiteral("curveGreen"), static_cast<double>(curve[1]));
  entry.insert(QStringLiteral("curveBlue"), static_cast<double>(curve[2]));
  return entry;
}

}  // namespace

EditorColorProbeModel::EditorColorProbeModel(QObject* parent) : QObject(parent) {}

void EditorColorProbeModel::SetAvailable(bool available) {
  if (available_ == available) {
    return;
  }
  available_ = available;
  if (!available_) {
    Clear();
  }
  emit AvailableChanged();
}

auto EditorColorProbeModel::samples() const -> QVariantList {
  QVariantList list;
  for (const auto& pin : pins_) {
    list.push_back(SampleEntry(pin));
  }
  if (live_) {
    list.push_back(SampleEntry(*live_));
  }
  return list;
}

auto EditorColorProbeModel::ProbePoints() const -> std::vector<ColorProbePoint> {
  std::vector<ColorProbePoint> points;
  points.reserve(pins_.size() + 1);
  for (const auto& pin : pins_) {
    points.push_back(pin.point);
  }
  if (live_) {
    points.push_back(live_->point);
  }
  return points;
}

void EditorColorProbeModel::setLivePoint(qreal u, qreal v) {
  if (!available_ || !std::isfinite(u) || !std::isfinite(v)) {
    return;
  }
  const ColorProbePoint point{kLiveNumber, static_cast<float>(std::clamp(u, 0.0, 1.0)),
                              static_cast<float>(std::clamp(v, 0.0, 1.0))};
  if (live_ && live_->point == point) {
    return;
  }
  if (!live_) {
    live_.emplace();
  }
  // The values of the previous point stay until the reading of this point arrives. The curve
  // input comes from the host map at once.
  live_->point       = point;
  live_->curve_input = CurveInputAt(point);
  emit PointsChanged();
  emit SamplesChanged();
}

void EditorColorProbeModel::clearLivePoint() {
  if (!live_) {
    return;
  }
  live_.reset();
  emit PointsChanged();
  emit SamplesChanged();
}

int EditorColorProbeModel::pinLivePoint() {
  if (!live_) {
    return 0;
  }
  Sample pin    = *live_;
  pin.pin_order = next_pin_order_++;
  int number    = LowestFreePinNumber();
  if (number == 0) {
    // All numbers are taken: the oldest pin gives its place and its number.
    const auto oldest = std::min_element(
        pins_.begin(), pins_.end(),
        [](const Sample& lhs, const Sample& rhs) { return lhs.pin_order < rhs.pin_order; });
    number = oldest->point.number;
    pins_.erase(oldest);
  }
  pin.point.number = number;
  const auto at =
      std::lower_bound(pins_.begin(), pins_.end(), number,
                       [](const Sample& sample, int value) { return sample.point.number < value; });
  pins_.insert(at, pin);
  emit PointsChanged();
  emit SamplesChanged();
  return number;
}

void EditorColorProbeModel::removePin(int number) {
  const auto it = std::find_if(pins_.begin(), pins_.end(), [number](const Sample& sample) {
    return sample.point.number == number;
  });
  if (it == pins_.end()) {
    return;
  }
  pins_.erase(it);
  emit PointsChanged();
  emit SamplesChanged();
}

void EditorColorProbeModel::clearPins() {
  if (pins_.empty()) {
    return;
  }
  pins_.clear();
  emit PointsChanged();
  emit SamplesChanged();
}

void EditorColorProbeModel::Clear() {
  if (pins_.empty() && !live_) {
    return;
  }
  pins_.clear();
  live_.reset();
  emit PointsChanged();
  emit SamplesChanged();
}

void EditorColorProbeModel::ApplyReadings(int                                   slot,
                                          const std::vector<ColorProbeReading>& readings) {
  if (slot < 0 || slot >= kPhotoSlotCount || (slot > 0 && !comparison_active_)) {
    return;
  }
  bool changed = false;
  for (const auto& reading : readings) {
    Sample* sample = FindSample(reading.point.number);
    if (sample == nullptr || !(sample->point == reading.point)) {
      continue;
    }
    SlotValue& target = sample->values[static_cast<std::size_t>(slot)];
    if (reading.inside) {
      const bool same = target.valid && !target.outside && target.value.red == reading.value.red &&
                        target.value.green == reading.value.green &&
                        target.value.blue == reading.value.blue && target.column == reading.column;
      if (!same) {
        target.value   = reading.value;
        target.valid   = true;
        target.outside = false;
        target.column  = reading.column;
        changed        = true;
      }
    } else if (!target.outside) {
      target.outside = true;
      changed        = true;
    }
  }
  if (changed) {
    emit SamplesChanged();
  }
}

void EditorColorProbeModel::SetComparisonActive(bool active) {
  if (comparison_active_ == active) {
    return;
  }
  comparison_active_ = active;
  bool changed       = false;
  if (!active) {
    // Side B is gone: its values would describe the next comparison's side B.
    const auto drop = [&changed](Sample& sample) {
      for (std::size_t slot = 1; slot < sample.values.size(); ++slot) {
        if (sample.values[slot].valid || sample.values[slot].outside) {
          sample.values[slot] = {};
          changed             = true;
        }
      }
    };
    for (auto& pin : pins_) {
      drop(pin);
    }
    if (live_) {
      drop(*live_);
    }
  }
  emit ComparisonActiveChanged();
  if (changed) {
    emit SamplesChanged();
  }
}

void EditorColorProbeModel::SetCurveInputMap(std::shared_ptr<const alcedo::CurveInputMap> map) {
  if (map == curve_map_) {
    return;
  }
  curve_map_         = std::move(map);
  bool       changed = false;
  const auto update  = [this, &changed](Sample& sample) {
    auto input = CurveInputAt(sample.point);
    if (input != sample.curve_input) {
      sample.curve_input = input;
      changed            = true;
    }
  };
  for (auto& pin : pins_) {
    update(pin);
  }
  if (live_) {
    update(*live_);
  }
  if (changed) {
    emit SamplesChanged();
  }
}

auto EditorColorProbeModel::CurveInputAt(const ColorProbePoint& point) const
    -> std::optional<std::array<float, 3>> {
  if (curve_map_ == nullptr) {
    return std::nullopt;
  }
  return alcedo::SampleCurveInputMap(*curve_map_, point.u, point.v);
}

auto EditorColorProbeModel::FindSample(int number) -> Sample* {
  if (number == kLiveNumber) {
    return live_ ? &*live_ : nullptr;
  }
  for (auto& pin : pins_) {
    if (pin.point.number == number) {
      return &pin;
    }
  }
  return nullptr;
}

auto EditorColorProbeModel::LowestFreePinNumber() const -> int {
  for (int number = 1; number <= kMaxPins; ++number) {
    const bool taken = std::any_of(pins_.begin(), pins_.end(), [number](const Sample& sample) {
      return sample.point.number == number;
    });
    if (!taken) {
      return number;
    }
  }
  return 0;
}

}  // namespace alcedo::ui
