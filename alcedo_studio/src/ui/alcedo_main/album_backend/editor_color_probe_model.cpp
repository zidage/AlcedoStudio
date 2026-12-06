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

EditorColorProbePinListModel::EditorColorProbePinListModel(EditorColorProbeModel& probe)
    : probe_(probe) {}

auto EditorColorProbePinListModel::rowCount(const QModelIndex& parent) const -> int {
  return parent.isValid() ? 0 : static_cast<int>(probe_.pins_.size());
}

auto EditorColorProbePinListModel::data(const QModelIndex& index, int role) const -> QVariant {
  if (role != kEntryRole || !index.isValid() || index.row() < 0 ||
      index.row() >= static_cast<int>(probe_.pins_.size())) {
    return {};
  }
  return SampleEntry(probe_.pins_[static_cast<std::size_t>(index.row())]);
}

auto EditorColorProbePinListModel::roleNames() const -> QHash<int, QByteArray> {
  return {{kEntryRole, QByteArrayLiteral("entry")}};
}

EditorColorProbeModel::EditorColorProbeModel(QObject* parent) : QObject(parent) {
  // A child, so QML never takes the list model; the member goes before the QObject base does.
  pin_list_.setParent(this);
}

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

void EditorColorProbeModel::SetEnabled(bool enabled) {
  if (enabled_ == enabled) {
    return;
  }
  ChangeGroup group(*this);
  enabled_ = enabled;
  if (!enabled_) {
    if (!pins_.empty()) {
      pin_list_.beginRemoveRows({}, 0, static_cast<int>(pins_.size()) - 1);
      pins_aside_ = std::move(pins_);
      pins_.clear();
      pin_list_.endRemoveRows();
    }
    if (live_) {
      live_.reset();
      live_changed_ = true;
    }
  } else if (!pins_aside_.empty()) {
    pin_list_.beginInsertRows({}, 0, static_cast<int>(pins_aside_.size()) - 1);
    pins_ = std::move(pins_aside_);
    pins_aside_.clear();
    pin_list_.endInsertRows();
    // The curve map may have changed while the pins were aside; their values come again with
    // the readings that PointsChanged asks for.
    for (auto& pin : pins_) {
      pin.curve_input = CurveInputAt(pin.point);
    }
  }
  samples_changed_ = true;
  NotifyPointsChanged();
  emit EnabledChanged();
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

auto EditorColorProbeModel::live_sample_entry() const -> QVariantMap {
  return live_ ? SampleEntry(*live_) : QVariantMap{};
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
  if (!available_ || !enabled_ || !std::isfinite(u) || !std::isfinite(v)) {
    return;
  }
  const ColorProbePoint point{kLiveNumber, static_cast<float>(std::clamp(u, 0.0, 1.0)),
                              static_cast<float>(std::clamp(v, 0.0, 1.0))};
  if (live_ && live_->point == point) {
    return;
  }
  ChangeGroup group(*this);
  if (!live_) {
    live_.emplace();
  }
  // The values of the previous point stay until the reading of this point arrives; a scope
  // controller that reads at once gives it during PointsChanged, in this group. The curve input
  // comes from the host map at once.
  live_->point       = point;
  live_->curve_input = CurveInputAt(point);
  MarkChanged(*live_);
  NotifyPointsChanged();
}

void EditorColorProbeModel::clearLivePoint() {
  if (!live_) {
    return;
  }
  ChangeGroup group(*this);
  live_.reset();
  live_changed_    = true;
  samples_changed_ = true;
  NotifyPointsChanged();
}

int EditorColorProbeModel::pinLivePoint() {
  if (!live_) {
    return 0;
  }
  ChangeGroup group(*this);
  Sample pin    = *live_;
  pin.pin_order = next_pin_order_++;
  int number    = LowestFreePinNumber();
  if (number == 0) {
    // All numbers are taken: the oldest pin gives its place and its number.
    const auto oldest = std::min_element(
        pins_.begin(), pins_.end(),
        [](const Sample& lhs, const Sample& rhs) { return lhs.pin_order < rhs.pin_order; });
    number         = oldest->point.number;
    const auto row = static_cast<int>(oldest - pins_.begin());
    pin_list_.beginRemoveRows({}, row, row);
    pins_.erase(oldest);
    pin_list_.endRemoveRows();
  }
  pin.point.number = number;
  const auto at =
      std::lower_bound(pins_.begin(), pins_.end(), number,
                       [](const Sample& sample, int value) { return sample.point.number < value; });
  const auto row = static_cast<int>(at - pins_.begin());
  pin_list_.beginInsertRows({}, row, row);
  pins_.insert(at, pin);
  pin_list_.endInsertRows();
  samples_changed_ = true;
  NotifyPointsChanged();
  return number;
}

void EditorColorProbeModel::removePin(int number) {
  const auto it = std::find_if(pins_.begin(), pins_.end(), [number](const Sample& sample) {
    return sample.point.number == number;
  });
  if (it == pins_.end()) {
    return;
  }
  ChangeGroup group(*this);
  const auto  row = static_cast<int>(it - pins_.begin());
  pin_list_.beginRemoveRows({}, row, row);
  pins_.erase(it);
  pin_list_.endRemoveRows();
  samples_changed_ = true;
  NotifyPointsChanged();
}

void EditorColorProbeModel::clearPins() {
  if (pins_.empty()) {
    return;
  }
  ChangeGroup group(*this);
  pin_list_.beginRemoveRows({}, 0, static_cast<int>(pins_.size()) - 1);
  pins_.clear();
  pin_list_.endRemoveRows();
  samples_changed_ = true;
  NotifyPointsChanged();
}

void EditorColorProbeModel::Clear() {
  // The pins set aside belong to the image too; nothing shows them, so no signal is due.
  pins_aside_.clear();
  if (pins_.empty() && !live_) {
    return;
  }
  ChangeGroup group(*this);
  if (!pins_.empty()) {
    pin_list_.beginRemoveRows({}, 0, static_cast<int>(pins_.size()) - 1);
    pins_.clear();
    pin_list_.endRemoveRows();
  }
  if (live_) {
    live_.reset();
    live_changed_ = true;
  }
  samples_changed_ = true;
  NotifyPointsChanged();
}

void EditorColorProbeModel::ApplyReadings(int                                   slot,
                                          const std::vector<ColorProbeReading>& readings) {
  if (slot < 0 || slot >= kPhotoSlotCount || (slot > 0 && !comparison_active_)) {
    return;
  }
  ChangeGroup group(*this);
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
        MarkChanged(*sample);
      }
    } else if (!target.outside) {
      target.outside = true;
      MarkChanged(*sample);
    }
  }
}

void EditorColorProbeModel::SetComparisonActive(bool active) {
  if (comparison_active_ == active) {
    return;
  }
  ChangeGroup group(*this);
  comparison_active_ = active;
  if (!active) {
    // Side B is gone: its values would describe the next comparison's side B.
    const auto drop = [this](Sample& sample) {
      for (std::size_t slot = 1; slot < sample.values.size(); ++slot) {
        if (sample.values[slot].valid || sample.values[slot].outside) {
          sample.values[slot] = {};
          MarkChanged(sample);
        }
      }
    };
    for (auto& pin : pins_) {
      drop(pin);
    }
    if (live_) {
      drop(*live_);
    }
    for (auto& pin : pins_aside_) {
      for (std::size_t slot = 1; slot < pin.values.size(); ++slot) {
        pin.values[slot] = {};
      }
    }
  }
  emit ComparisonActiveChanged();
}

void EditorColorProbeModel::SetCurveInputMap(std::shared_ptr<const alcedo::CurveInputMap> map) {
  if (map == curve_map_) {
    return;
  }
  ChangeGroup group(*this);
  curve_map_        = std::move(map);
  const auto update = [this](Sample& sample) {
    auto input = CurveInputAt(sample.point);
    if (input != sample.curve_input) {
      sample.curve_input = input;
      MarkChanged(sample);
    }
  };
  for (auto& pin : pins_) {
    update(pin);
  }
  if (live_) {
    update(*live_);
  }
}

void EditorColorProbeModel::MarkChanged(const Sample& sample) {
  samples_changed_ = true;
  if (sample.point.number == kLiveNumber) {
    live_changed_ = true;
  } else if (std::find(changed_pins_.begin(), changed_pins_.end(), sample.point.number) ==
             changed_pins_.end()) {
    changed_pins_.push_back(sample.point.number);
  }
}

void EditorColorProbeModel::NotifyPointsChanged() {
  ChangeGroup group(*this);
  emit        PointsChanged();
}

void EditorColorProbeModel::Flush() {
  if (!samples_changed_) {
    return;
  }
  // Reset first: a receiver may change the model again.
  const bool live_changed = live_changed_;
  const auto changed_pins = std::move(changed_pins_);
  changed_pins_.clear();
  live_changed_    = false;
  samples_changed_ = false;
  for (const int number : changed_pins) {
    const auto it = std::find_if(pins_.begin(), pins_.end(), [number](const Sample& sample) {
      return sample.point.number == number;
    });
    if (it != pins_.end()) {
      const QModelIndex index = pin_list_.index(static_cast<int>(it - pins_.begin()));
      emit pin_list_.dataChanged(index, index, {EditorColorProbePinListModel::kEntryRole});
    }
  }
  if (live_changed) {
    emit LiveSampleChanged();
  }
  if (had_live_sample_ != has_live_sample()) {
    had_live_sample_ = has_live_sample();
    emit HasLiveSampleChanged();
  }
  if (last_pin_count_ != pin_count()) {
    last_pin_count_ = pin_count();
    emit PinCountChanged();
  }
  emit SamplesChanged();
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
