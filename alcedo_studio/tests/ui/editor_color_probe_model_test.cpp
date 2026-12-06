//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The samples of the color probe (#1388): the numbering of the pins, the replacement of the
// oldest pin, and which readings land on which sample.

#include "ui/alcedo_main/album_backend/editor_color_probe_model.hpp"

#include <gtest/gtest.h>

#include <QVariantMap>
#include <memory>
#include <vector>

namespace alcedo::ui::test {
namespace {

auto PinNumbers(const EditorColorProbeModel& model) -> std::vector<int> {
  std::vector<int> numbers;
  for (const auto& pin : model.pins()) {
    numbers.push_back(pin.point.number);
  }
  return numbers;
}

auto MakeModel() -> std::unique_ptr<EditorColorProbeModel> {
  auto model = std::make_unique<EditorColorProbeModel>();
  model->SetAvailable(true);
  return model;
}

auto Reading(int number, float u, float v, float red, float green, float blue)
    -> ColorProbeReading {
  return ColorProbeReading{ColorProbePoint{number, u, v}, true, {red, green, blue}};
}

}  // namespace

TEST(EditorColorProbeModelTest, PinTakesTheLowestFreeNumber) {
  auto model = MakeModel();
  EXPECT_EQ(model->pinLivePoint(), 0);  // no live sample

  model->setLivePoint(0.1, 0.1);
  EXPECT_EQ(model->pinLivePoint(), 1);
  model->setLivePoint(0.2, 0.2);
  EXPECT_EQ(model->pinLivePoint(), 2);
  model->setLivePoint(0.3, 0.3);
  EXPECT_EQ(model->pinLivePoint(), 3);
  model->removePin(1);
  EXPECT_EQ(PinNumbers(*model), (std::vector<int>{2, 3}));

  model->setLivePoint(0.4, 0.4);
  EXPECT_EQ(model->pinLivePoint(), 1);
  EXPECT_EQ(PinNumbers(*model), (std::vector<int>{1, 2, 3}));
  EXPECT_FLOAT_EQ(model->pins().front().point.u, 0.4f);
  // Pinning keeps the live sample.
  EXPECT_TRUE(model->has_live_sample());
}

TEST(EditorColorProbeModelTest, PinWithFourPinsReplacesTheOldest) {
  auto model = MakeModel();
  for (int i = 0; i < EditorColorProbeModel::kMaxPins; ++i) {
    model->setLivePoint(0.1 * (i + 1), 0.5);
    ASSERT_EQ(model->pinLivePoint(), i + 1);
  }
  // Pin 2 is removed and pinned again, so pin 1 is now the oldest.
  model->removePin(2);
  model->setLivePoint(0.9, 0.9);
  EXPECT_EQ(model->pinLivePoint(), 2);

  model->setLivePoint(0.05, 0.95);
  EXPECT_EQ(model->pinLivePoint(), 1);
  EXPECT_EQ(PinNumbers(*model), (std::vector<int>{1, 2, 3, 4}));
  EXPECT_FLOAT_EQ(model->pins()[0].point.u, 0.05f);
  EXPECT_FLOAT_EQ(model->pins()[0].point.v, 0.95f);

  // Then pin 3, the oldest left.
  model->setLivePoint(0.5, 0.5);
  EXPECT_EQ(model->pinLivePoint(), 3);
  EXPECT_EQ(model->pin_count(), EditorColorProbeModel::kMaxPins);
}

TEST(EditorColorProbeModelTest, ClearPinsKeepsTheLiveSampleAndClearRemovesBoth) {
  auto model = MakeModel();
  model->setLivePoint(0.2, 0.3);
  model->pinLivePoint();
  model->pinLivePoint();
  int points_changed = 0;
  QObject::connect(model.get(), &EditorColorProbeModel::PointsChanged, model.get(),
                   [&points_changed]() { ++points_changed; });

  model->clearPins();
  EXPECT_EQ(model->pin_count(), 0);
  EXPECT_TRUE(model->has_live_sample());
  EXPECT_EQ(points_changed, 1);

  model->pinLivePoint();
  model->Clear();
  EXPECT_EQ(model->pin_count(), 0);
  EXPECT_FALSE(model->has_live_sample());
  EXPECT_TRUE(model->ProbePoints().empty());
}

TEST(EditorColorProbeModelTest, ProbePointsListThePinsByNumberThenTheLiveSample) {
  auto model = MakeModel();
  model->setLivePoint(0.1, 0.2);
  model->pinLivePoint();
  model->setLivePoint(0.3, 0.4);
  model->pinLivePoint();
  model->removePin(1);
  model->setLivePoint(0.5, 0.6);
  model->pinLivePoint();
  model->setLivePoint(1.5, -0.5);  // clamped to the image

  EXPECT_EQ(
      model->ProbePoints(),
      (std::vector<ColorProbePoint>{
          {1, 0.5f, 0.6f}, {2, 0.3f, 0.4f}, {EditorColorProbeModel::kLiveNumber, 1.0f, 0.0f}}));
}

TEST(EditorColorProbeModelTest, ReadingAppliesOnlyWhileTheSampleIsAtItsPoint) {
  auto model = MakeModel();
  model->setLivePoint(0.25, 0.5);
  model->ApplyReadings(0, {Reading(0, 0.25f, 0.5f, 0.2f, 0.4f, 0.6f)});
  ASSERT_TRUE(model->live_sample()->values[0].valid);
  EXPECT_FLOAT_EQ(model->live_sample()->values[0].value.green, 0.4f);

  // The pointer moved on: a reading of the earlier point does not land on the new one.
  model->setLivePoint(0.75, 0.5);
  model->ApplyReadings(0, {Reading(0, 0.25f, 0.5f, 0.9f, 0.9f, 0.9f)});
  EXPECT_FLOAT_EQ(model->live_sample()->values[0].value.green, 0.4f);
  model->ApplyReadings(0, {Reading(0, 0.75f, 0.5f, 0.1f, 0.1f, 0.1f)});
  EXPECT_FLOAT_EQ(model->live_sample()->values[0].value.green, 0.1f);

  // Slot 1 is apart from slot 0.
  EXPECT_FALSE(model->live_sample()->values[1].valid);
}

TEST(EditorColorProbeModelTest, PinStartsWithTheLiveValueAndKeepsItOutsideTheFrame) {
  auto model = MakeModel();
  model->setLivePoint(0.25, 0.5);
  model->ApplyReadings(0, {Reading(0, 0.25f, 0.5f, 1.0f, 0.5f, 0.0f)});
  ASSERT_EQ(model->pinLivePoint(), 1);
  const auto& pin = model->pins().front();
  EXPECT_TRUE(pin.values[0].valid);
  EXPECT_FLOAT_EQ(pin.values[0].value.red, 1.0f);

  // Zoomed in, the pin is outside the frame: it keeps its value and is marked.
  ColorProbeReading outside{ColorProbePoint{1, 0.25f, 0.5f}, false, {}};
  model->ApplyReadings(0, {outside});
  EXPECT_TRUE(model->pins().front().values[0].valid);
  EXPECT_TRUE(model->pins().front().values[0].outside);
  EXPECT_FLOAT_EQ(model->pins().front().values[0].value.red, 1.0f);

  const QVariantMap entry = model->samples().front().toMap();
  EXPECT_EQ(entry.value(QStringLiteral("number")).toInt(), 1);
  EXPECT_TRUE(entry.value(QStringLiteral("outside")).toBool());
  EXPECT_EQ(entry.value(QStringLiteral("red")).toInt(), 255);
  EXPECT_EQ(entry.value(QStringLiteral("green")).toInt(), 128);
  EXPECT_EQ(entry.value(QStringLiteral("blue")).toInt(), 0);
}

TEST(EditorColorProbeModelTest, UnavailableProbeTakesNoPoints) {
  EditorColorProbeModel model;
  model.setLivePoint(0.5, 0.5);
  EXPECT_FALSE(model.has_live_sample());
  model.SetAvailable(true);
  model.setLivePoint(0.5, 0.5);
  model.pinLivePoint();
  model.SetAvailable(false);
  EXPECT_FALSE(model.has_live_sample());
  EXPECT_EQ(model.pin_count(), 0);
}

}  // namespace alcedo::ui::test
