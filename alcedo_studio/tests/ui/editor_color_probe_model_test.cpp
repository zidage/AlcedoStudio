//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The samples of the color probe (#1388): the numbering of the pins, the replacement of the
// oldest pin, which readings land on which sample, and the curve inputs from the curve input map.

#include "ui/alcedo_main/album_backend/editor_color_probe_model.hpp"

#include <gtest/gtest.h>

#include <QAbstractItemModel>
#include <QVariantMap>
#include <array>
#include <cstdint>
#include <limits>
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

/// The curve input map of a @p source_width x @p source_height grade input whose grid sample
/// (column, row) holds red column / 1000, green row / 1000, and blue @p blue.
auto MakeCurveMap(std::uint32_t source_width, std::uint32_t source_height, float blue = 0.25f)
    -> std::shared_ptr<CurveInputMap> {
  auto map   = std::make_shared<CurveInputMap>();
  map->shape = CurveInputMapShapeOf(source_width, source_height);
  for (std::uint32_t row = 0; row < map->shape.height; ++row) {
    for (std::uint32_t column = 0; column < map->shape.width; ++column) {
      const auto red   = CurveInputMapCode(static_cast<float>(column) / 1000.0f);
      const auto green = CurveInputMapCode(static_cast<float>(row) / 1000.0f);
      map->words.push_back(red | (green << 16U));
      map->words.push_back(CurveInputMapCode(blue));
    }
  }
  return map;
}

/// One code of the map, the precision of a map value.
constexpr float kCode = 1.0f / kCurveInputMapCodeScale;

}  // namespace

TEST(CurveInputMapTest, CodesCoverTheCurveAxisAndLimitTheRest) {
  EXPECT_EQ(CurveInputMapCode(kCurveInputMapMinimum), 0U);
  EXPECT_EQ(CurveInputMapCode(kCurveInputMapMaximum), kCurveInputMapMaxCode);
  EXPECT_EQ(CurveInputMapCode(-3.0f), 0U);
  EXPECT_EQ(CurveInputMapCode(7.0f), kCurveInputMapMaxCode);
  EXPECT_EQ(CurveInputMapCode(std::numeric_limits<float>::quiet_NaN()), 0U);
  for (const float value : {0.0f, 0.0571f, 0.4135f, 0.5f, 0.999f, 1.0f, 1.2f, -0.1f}) {
    EXPECT_NEAR(CurveInputMapValue(CurveInputMapCode(value)), value, 0.5f * kCode) << value;
  }
}

TEST(CurveInputMapTest, ImageUvReadsTheNearestGridSampleOfItsPixel) {
  // 2000 x 1000: every second pixel is a sample, 1000 x 500 samples.
  const auto map = MakeCurveMap(2000, 1000);
  ASSERT_TRUE(map->Valid());
  ASSERT_EQ(map->shape.step, 2U);
  // Pixel 0 is sample 0; pixel 1 lies halfway between samples 0 and 1 and takes sample 1.
  EXPECT_EQ(CurveInputMapCellOf(*map, 0.0f, 0.0f), (std::array<std::uint32_t, 2>{0, 0}));
  EXPECT_EQ(CurveInputMapCellOf(*map, 1.5f / 2000.0f, 0.0f), (std::array<std::uint32_t, 2>{1, 0}));
  // Pixel (1000, 500) is sample (500, 250).
  EXPECT_EQ(CurveInputMapCellOf(*map, 1000.5f / 2000.0f, 500.5f / 1000.0f),
            (std::array<std::uint32_t, 2>{500, 250}));
  // The last pixel and points past the edge read the last sample.
  EXPECT_EQ(CurveInputMapCellOf(*map, 1.0f, 1.0f), (std::array<std::uint32_t, 2>{999, 499}));
  EXPECT_EQ(CurveInputMapCellOf(*map, 1.5f, -0.5f), (std::array<std::uint32_t, 2>{999, 0}));
}

TEST(CurveInputMapTest, SampleIsTheMeanOfTheGridAroundThePoint) {
  const auto map    = MakeCurveMap(2000, 1000, 0.6f);
  // Sample (500, 250): the 3 x 3 mean of a linear ramp is its center.
  const auto center = SampleCurveInputMap(*map, 1000.5f / 2000.0f, 500.5f / 1000.0f);
  ASSERT_TRUE(center.has_value());
  EXPECT_NEAR((*center)[0], 0.5f, kCode);
  EXPECT_NEAR((*center)[1], 0.25f, kCode);
  EXPECT_NEAR((*center)[2], 0.6f, kCode);
  // At the corner only the 2 x 2 samples inside the grid count: columns and rows 0 and 1.
  const auto corner = SampleCurveInputMap(*map, 0.0f, 0.0f);
  ASSERT_TRUE(corner.has_value());
  EXPECT_NEAR((*corner)[0], 0.0005f, kCode);
  EXPECT_NEAR((*corner)[1], 0.0005f, kCode);

  EXPECT_FALSE(SampleCurveInputMap(*map, std::numeric_limits<float>::quiet_NaN(), 0.5f));
  CurveInputMap empty;
  EXPECT_FALSE(SampleCurveInputMap(empty, 0.5f, 0.5f));
  auto short_map = *map;
  short_map.words.pop_back();
  EXPECT_FALSE(SampleCurveInputMap(short_map, 0.5f, 0.5f));
}

TEST(EditorColorProbeModelTest, SamplesReadTheirCurveInputsFromTheMap) {
  auto model = MakeModel();
  model->setLivePoint(0.25, 0.5);
  EXPECT_FALSE(model->live_sample()->curve_input.has_value());

  // A map gives the samples their inputs at once, with no reading of the scopes.
  model->SetCurveInputMap(MakeCurveMap(2000, 1000));
  ASSERT_TRUE(model->live_sample()->curve_input.has_value());
  EXPECT_NEAR((*model->live_sample()->curve_input)[0], 0.25f, kCode);
  EXPECT_NEAR((*model->live_sample()->curve_input)[1], 0.25f, kCode);

  // The live sample reads the map where it moves; a pin keeps the input of its point.
  ASSERT_EQ(model->pinLivePoint(), 1);
  model->setLivePoint(0.75, 0.1);
  EXPECT_NEAR((*model->live_sample()->curve_input)[0], 0.75f, kCode);
  EXPECT_NEAR((*model->pins().front().curve_input)[0], 0.25f, kCode);

  QVariantMap entry = model->samples().front().toMap();
  EXPECT_TRUE(entry.value(QStringLiteral("curveValid")).toBool());
  EXPECT_NEAR(entry.value(QStringLiteral("curveRed")).toDouble(), 0.25, kCode);
  EXPECT_NEAR(entry.value(QStringLiteral("curveBlue")).toDouble(), 0.25, kCode);
  EXPECT_EQ(entry.value(QStringLiteral("order")).toULongLong(), 1U);

  // A new map (a new render) moves the inputs of every sample.
  model->SetCurveInputMap(MakeCurveMap(2000, 1000, 0.9f));
  EXPECT_NEAR((*model->pins().front().curve_input)[2], 0.9f, kCode);
  EXPECT_NEAR((*model->live_sample()->curve_input)[2], 0.9f, kCode);

  // Without a map no sample has inputs.
  model->SetCurveInputMap(nullptr);
  EXPECT_FALSE(model->pins().front().curve_input.has_value());
  EXPECT_FALSE(model->live_sample()->curve_input.has_value());
  entry = model->samples().front().toMap();
  EXPECT_FALSE(entry.value(QStringLiteral("curveValid")).toBool());
}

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

// A comparison (#1388 step 4): each sample has the values of side A (slot 0) and side B (slot 1),
// each from the readings of its slot. Ending the comparison drops the values of side B.
TEST(EditorColorProbeModelTest, ComparisonKeepsTheValuesOfEachSlotApart) {
  auto model = MakeModel();
  model->setLivePoint(0.25, 0.5);
  // No comparison: a reading of slot 1 does not apply.
  model->ApplyReadings(1, {Reading(0, 0.25f, 0.5f, 0.9f, 0.9f, 0.9f)});
  EXPECT_FALSE(model->live_sample()->values[1].valid);

  model->SetComparisonActive(true);
  EXPECT_TRUE(model->comparison_active());
  model->ApplyReadings(0, {Reading(0, 0.25f, 0.5f, 1.0f, 0.0f, 0.0f)});
  model->ApplyReadings(1, {Reading(0, 0.25f, 0.5f, 0.0f, 0.0f, 1.0f)});
  ASSERT_EQ(model->pinLivePoint(), 1);
  const auto& pin = model->pins().front();
  EXPECT_FLOAT_EQ(pin.values[0].value.red, 1.0f);
  EXPECT_FLOAT_EQ(pin.values[1].value.blue, 1.0f);

  // Zoomed in, side B's frame no longer holds the pin; side A's still does.
  ColorProbeReading outside{ColorProbePoint{1, 0.25f, 0.5f}, false, {}};
  model->ApplyReadings(1, {outside});
  EXPECT_FALSE(model->pins().front().values[0].outside);
  EXPECT_TRUE(model->pins().front().values[1].outside);

  const QVariantMap  entry     = model->samples().front().toMap();
  const QVariantList slot_maps = entry.value(QStringLiteral("slots")).toList();
  ASSERT_EQ(slot_maps.size(), EditorColorProbeModel::kPhotoSlotCount);
  // The top-level values are side A's.
  EXPECT_EQ(entry.value(QStringLiteral("red")).toInt(), 255);
  EXPECT_EQ(slot_maps[0].toMap().value(QStringLiteral("red")).toInt(), 255);
  EXPECT_FALSE(slot_maps[0].toMap().value(QStringLiteral("outside")).toBool());
  EXPECT_EQ(slot_maps[1].toMap().value(QStringLiteral("blue")).toInt(), 255);
  EXPECT_EQ(slot_maps[1].toMap().value(QStringLiteral("red")).toInt(), 0);
  EXPECT_TRUE(slot_maps[1].toMap().value(QStringLiteral("outside")).toBool());

  int samples_changed = 0;
  QObject::connect(model.get(), &EditorColorProbeModel::SamplesChanged, model.get(),
                   [&samples_changed]() { ++samples_changed; });
  model->SetComparisonActive(false);
  EXPECT_EQ(samples_changed, 1);
  EXPECT_FALSE(model->pins().front().values[1].valid);
  EXPECT_FALSE(model->pins().front().values[1].outside);
  EXPECT_FALSE(model->live_sample()->values[1].valid);
  EXPECT_TRUE(model->pins().front().values[0].valid);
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

// Off (#1404): no live sample, no pins, no points to read; on brings the pins back, with their
// numbers, and asks for their readings again.
TEST(EditorColorProbeModelTest, OffSetsThePinsAsideAndOnBringsThemBack) {
  auto model = MakeModel();
  model->setLivePoint(0.25, 0.5);
  model->pinLivePoint();
  model->setLivePoint(0.75, 0.5);
  model->pinLivePoint();
  model->removePin(1);
  model->setLivePoint(0.5, 0.5);
  int points_changed = 0;
  QObject::connect(model.get(), &EditorColorProbeModel::PointsChanged, model.get(),
                   [&points_changed]() { ++points_changed; });

  model->SetEnabled(false);
  EXPECT_FALSE(model->enabled());
  EXPECT_FALSE(model->has_live_sample());
  EXPECT_EQ(model->pin_count(), 0);
  EXPECT_EQ(model->pin_list()->rowCount(), 0);
  EXPECT_TRUE(model->ProbePoints().empty());
  EXPECT_TRUE(model->samples().isEmpty());
  EXPECT_EQ(points_changed, 1);

  // Off, the pointer takes no sample and P finds nothing to pin.
  model->setLivePoint(0.4, 0.4);
  EXPECT_FALSE(model->has_live_sample());
  EXPECT_EQ(model->pinLivePoint(), 0);

  model->SetEnabled(true);
  EXPECT_EQ(PinNumbers(*model), (std::vector<int>{2}));
  EXPECT_EQ(model->pin_list()->rowCount(), 1);
  EXPECT_FALSE(model->has_live_sample());
  EXPECT_EQ(points_changed, 2);
  model->setLivePoint(0.4, 0.4);
  EXPECT_TRUE(model->has_live_sample());
}

// A change of image while the probe is off removes the pins set aside too.
TEST(EditorColorProbeModelTest, ClearWhileOffRemovesThePinsSetAside) {
  auto model = MakeModel();
  model->setLivePoint(0.25, 0.5);
  model->pinLivePoint();
  model->SetEnabled(false);
  model->Clear();
  model->SetEnabled(true);
  EXPECT_EQ(model->pin_count(), 0);
}

// A scope controller that reads at once gives the reading of a move while the points change: the
// move then emits its signals once, with the new value.
TEST(EditorColorProbeModelTest, ReadingDuringAMoveEmitsTheSignalsOnce) {
  auto model = MakeModel();
  QObject::connect(model.get(), &EditorColorProbeModel::PointsChanged, model.get(), [&model]() {
    const auto                     points = model->ProbePoints();
    std::vector<ColorProbeReading> readings;
    for (const auto& point : points) {
      readings.push_back(Reading(point.number, point.u, point.v, point.u, 0.5f, 0.5f));
    }
    model->ApplyReadings(0, readings);
  });
  int samples_changed = 0;
  int live_changed    = 0;
  QObject::connect(model.get(), &EditorColorProbeModel::SamplesChanged, model.get(),
                   [&samples_changed]() { ++samples_changed; });
  QObject::connect(model.get(), &EditorColorProbeModel::LiveSampleChanged, model.get(),
                   [&live_changed]() { ++live_changed; });

  model->setLivePoint(0.25, 0.5);
  EXPECT_EQ(samples_changed, 1);
  EXPECT_EQ(live_changed, 1);
  EXPECT_FLOAT_EQ(model->live_sample()->values[0].value.red, 0.25f);
  model->setLivePoint(0.75, 0.5);
  EXPECT_EQ(samples_changed, 2);
  EXPECT_EQ(live_changed, 2);
  const QVariantMap live = model->live_sample_entry();
  EXPECT_DOUBLE_EQ(live.value(QStringLiteral("u")).toDouble(), 0.75);
  EXPECT_EQ(live.value(QStringLiteral("red")).toInt(), 191);
}

// The pins list model keeps the row of a pin whose values change, and adds or removes only the
// row of a pin that comes or goes.
TEST(EditorColorProbeModelTest, PinListKeepsTheRowsOfPinsThatStay) {
  auto                model = MakeModel();
  QAbstractItemModel* pins  = model->pin_list();
  model->setLivePoint(0.25, 0.5);
  model->pinLivePoint();
  model->setLivePoint(0.75, 0.5);
  model->pinLivePoint();
  ASSERT_EQ(pins->rowCount(), 2);

  int              inserted = 0;
  int              removed  = 0;
  int              reset    = 0;
  std::vector<int> changed_rows;
  QObject::connect(pins, &QAbstractItemModel::rowsInserted, pins, [&inserted]() { ++inserted; });
  QObject::connect(pins, &QAbstractItemModel::rowsRemoved, pins, [&removed]() { ++removed; });
  QObject::connect(pins, &QAbstractItemModel::modelReset, pins, [&reset]() { ++reset; });
  QObject::connect(pins, &QAbstractItemModel::dataChanged, pins,
                   [&changed_rows](const QModelIndex& first, const QModelIndex& last) {
                     for (int row = first.row(); row <= last.row(); ++row) {
                       changed_rows.push_back(row);
                     }
                   });

  // Pin 2 has a new value; the live sample moves.
  model->ApplyReadings(0, {Reading(2, 0.75f, 0.5f, 1.0f, 0.0f, 0.0f)});
  model->setLivePoint(0.5, 0.5);
  EXPECT_EQ(changed_rows, (std::vector<int>{1}));
  EXPECT_EQ(inserted + removed + reset, 0);
  const QVariantMap entry =
      pins->data(pins->index(1, 0), EditorColorProbePinListModel::kEntryRole).toMap();
  EXPECT_EQ(entry.value(QStringLiteral("number")).toInt(), 2);
  EXPECT_EQ(entry.value(QStringLiteral("red")).toInt(), 255);

  model->removePin(1);
  EXPECT_EQ(removed, 1);
  EXPECT_EQ(pins->rowCount(), 1);
  EXPECT_EQ(pins->roleNames().value(EditorColorProbePinListModel::kEntryRole), "entry");
}

}  // namespace alcedo::ui::test
