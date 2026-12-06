//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The markers of the color probe on the Inspect cards (#1388 step 2): a sample lands on the
// histogram bin, the waveform and RGB Parade cell, and the Vectorscope cell where the scope
// kernels count it, and the plots take the samples in the order and with the values of the
// probe model.

#include "ui/alcedo_main/album_backend/editor_scope_probe_markers.hpp"

#include <gtest/gtest.h>

#include <QPointF>
#include <QRectF>
#include <vector>

#include "edit/scope/scope_analyzer.hpp"
#include "ui/alcedo_main/album_backend/editor_color_probe_model.hpp"

namespace alcedo::ui::test {
namespace {

auto Reading(int number, float u, float v, float red, float green, float blue, float column)
    -> ColorProbeReading {
  ColorProbeReading reading;
  reading.point  = {number, u, v};
  reading.inside = true;
  reading.value  = {red, green, blue};
  reading.column = column;
  return reading;
}

}  // namespace

// The bin of the kernels: rounded to the nearest of bins - 1 steps, the value clamped to [0, 1].
TEST(ScopeProbeMarkersTest, BinOfRoundsAndClampsLikeTheKernels) {
  EXPECT_EQ(ScopeBinOf(0.0f, 256), 0);
  EXPECT_EQ(ScopeBinOf(1.0f, 256), 255);
  EXPECT_EQ(ScopeBinOf(0.5f, 256), 128);
  EXPECT_EQ(ScopeBinOf(100.0f / 255.0f, 256), 100);
  EXPECT_EQ(ScopeBinOf(-0.2f, 256), 0);
  EXPECT_EQ(ScopeBinOf(1.5f, 256), 255);
  EXPECT_EQ(ScopeBinOf(0.5f, 0), 0);
  // The Vectorscope cell is the bin of Cb + 0.5 and, from the top, of Cr + 0.5.
  EXPECT_EQ(ScopeVectorscopeCell(0.0f, 0.0f, 256), (std::array<int, 2>{128, 127}));
}

// Histogram: the plot draws bin b at left + b / (bins - 1) * width; a sample's channel sits on
// the bin of its value.
TEST(ScopeProbeMarkersTest, HistogramMarkerSitsOnTheBinOfTheValue) {
  const QRectF plot(10.0, 20.0, 255.0, 100.0);
  EXPECT_DOUBLE_EQ(scope_probe::HistogramX(plot, 0.0f, 256), 10.0);
  EXPECT_DOUBLE_EQ(scope_probe::HistogramX(plot, 1.0f, 256), 265.0);
  EXPECT_DOUBLE_EQ(scope_probe::HistogramX(plot, 100.0f / 255.0f, 256), 110.0);
  EXPECT_DOUBLE_EQ(scope_probe::HistogramX(plot, 0.5f, 256), 138.0);
  // The bracket rows stack up from the baseline.
  EXPECT_DOUBLE_EQ(scope_probe::HistogramRowY(plot, 0), 114.0);
  EXPECT_DOUBLE_EQ(scope_probe::HistogramRowY(plot, 1), 100.0);
}

// Waveform: the column is the bin of the reading's column, the level the bin of the value
// counted from the bottom; the marker is the center of that cell of the drawn image.
TEST(ScopeProbeMarkersTest, WaveformMarkerSitsOnTheCellOfColumnAndLevel) {
  const QRectF plot(0.0, 0.0, 100.0, 50.0);
  EXPECT_EQ(scope_probe::WaveformPoint(plot, 0.0f, 1.0f, 100, 50), QPointF(0.5, 0.5));
  EXPECT_EQ(scope_probe::WaveformPoint(plot, 1.0f, 0.0f, 100, 50), QPointF(99.5, 49.5));
  // Column bin int(0.5 * 99 + 0.5) = 50; level bin int(0.5 * 49 + 0.5) = 25, row 24.
  EXPECT_EQ(scope_probe::WaveformPoint(plot, 0.5f, 0.5f, 100, 50), QPointF(50.5, 24.5));
  // A plot wider than the image: the cell is scaled with the image.
  const QRectF wide(8.0, 4.0, 200.0, 100.0);
  EXPECT_EQ(scope_probe::WaveformPoint(wide, 0.0f, 1.0f, 100, 50), QPointF(9.0, 5.0));
}

// RGB Parade: each channel has its third of the columns; within it the column and the level
// are those of the waveform.
TEST(ScopeProbeMarkersTest, ParadeMarkerSitsInTheThirdOfItsChannel) {
  const QRectF plot(0.0, 0.0, 300.0, 60.0);
  EXPECT_EQ(scope_probe::ParadePoint(plot, 0, 0.0f, 1.0f, 100, 60), QPointF(0.5, 0.5));
  EXPECT_EQ(scope_probe::ParadePoint(plot, 1, 0.0f, 1.0f, 100, 60), QPointF(100.5, 0.5));
  EXPECT_EQ(scope_probe::ParadePoint(plot, 2, 1.0f, 0.0f, 100, 60), QPointF(299.5, 59.5));
  // Level bin int(0.5 * 59 + 0.5) = 30, row 29.
  EXPECT_EQ(scope_probe::ParadePoint(plot, 1, 0.5f, 0.5f, 100, 60), QPointF(150.5, 29.5));
}

// Vectorscope: the marker is the center of the cell the kernels count the sample in
// (ScopeVectorscopeCell), drawn over the square; a gain of 2 shows the middle half of the cells.
TEST(ScopeProbeMarkersTest, VectorscopeMarkerSitsOnTheCellOfTheChroma) {
  constexpr int size = 256;
  const QRectF  square(0.0, 0.0, 512.0, 512.0);
  const auto    red  = ScopeVectorscopeChroma(0.75f, 0.0f, 0.0f, ScopeVectorscopeLuma{});
  const auto    cell = ScopeVectorscopeCell(red[0], red[1], size);
  EXPECT_EQ(scope_probe::VectorscopePoint(square, red[0], red[1], size, 1),
            QPointF((cell[0] + 0.5) * 2.0, (cell[1] + 0.5) * 2.0));
  // Neutral: cell {128, 127}. At a gain of 2 the square shows cells 64 to 191, 4 px each.
  EXPECT_EQ(scope_probe::VectorscopePoint(square, 0.0f, 0.0f, size, 1), QPointF(257.0, 255.0));
  EXPECT_EQ(scope_probe::VectorscopePoint(square, 0.0f, 0.0f, size, 2), QPointF(258.0, 254.0));
  // A chroma past the middle half lands outside the square at a gain of 2.
  const QPointF far = scope_probe::VectorscopePoint(square, red[0], red[1], size, 2);
  EXPECT_FALSE(square.contains(far));
}

// Navigator: the Overview is the whole image, so image UV maps straight onto its rectangle.
TEST(ScopeProbeMarkersTest, NavigatorMarkerSitsAtTheImageUvOfTheOverview) {
  const QRectF image(10.0, 20.0, 200.0, 100.0);
  EXPECT_EQ(scope_probe::NavigatorPoint(image, 0.0f, 0.0f), QPointF(10.0, 20.0));
  EXPECT_EQ(scope_probe::NavigatorPoint(image, 0.25f, 0.5f), QPointF(60.0, 70.0));
  EXPECT_EQ(scope_probe::NavigatorPoint(image, 1.0f, 1.0f), QPointF(210.0, 120.0));
}

// The plots take the pins by number and then the live sample; a scope takes only the samples
// with a value in its slot, the Navigator all the points.
TEST(ScopeProbeMarkersTest, MarkersFollowTheSamplesOfTheModel) {
  EditorColorProbeModel model;
  model.SetAvailable(true);
  model.setLivePoint(0.2, 0.3);
  model.ApplyReadings(0, {Reading(0, 0.2f, 0.3f, 0.1f, 0.2f, 0.3f, 0.25f)});
  ASSERT_EQ(model.pinLivePoint(), 1);
  // The live sample moves on; it keeps the values of its last point until a reading arrives.
  model.setLivePoint(0.6, 0.7);
  model.setLivePoint(0.8, 0.9);
  ASSERT_EQ(model.pinLivePoint(), 2);
  model.ApplyReadings(0, {Reading(2, 0.8f, 0.9f, 0.4f, 0.5f, 0.6f, 0.75f)});
  model.setLivePoint(0.5, 0.5);

  const auto markers = scope_probe::MarkersWithValue(model, 0);
  ASSERT_EQ(markers.size(), 3U);
  EXPECT_EQ(markers[0].number, 1);
  EXPECT_FALSE(markers[0].live);
  EXPECT_FLOAT_EQ(markers[0].value.red, 0.1f);
  EXPECT_FLOAT_EQ(markers[0].column, 0.25f);
  EXPECT_EQ(markers[1].number, 2);
  EXPECT_FLOAT_EQ(markers[1].value.blue, 0.6f);
  EXPECT_FLOAT_EQ(markers[1].column, 0.75f);
  EXPECT_TRUE(markers[2].live);
  EXPECT_FLOAT_EQ(markers[2].u, 0.5f);

  // A pin outside the frame keeps its value and is marked.
  ColorProbeReading outside;
  outside.point = {1, 0.2f, 0.3f};
  model.ApplyReadings(0, {outside});
  const auto dimmed = scope_probe::MarkersWithValue(model, 0);
  ASSERT_EQ(dimmed.size(), 3U);
  EXPECT_TRUE(dimmed[0].outside);
  EXPECT_FLOAT_EQ(dimmed[0].value.red, 0.1f);

  // Slot 1 has no readings: no scope marks a sample, the Navigator still places the points.
  EXPECT_TRUE(scope_probe::MarkersWithValue(model, 1).empty());
  const auto points = scope_probe::MarkersOfPoints(model, 1);
  ASSERT_EQ(points.size(), 3U);
  EXPECT_FLOAT_EQ(points[1].u, 0.8f);
  EXPECT_FLOAT_EQ(points[1].v, 0.9f);
  EXPECT_TRUE(scope_probe::MarkersWithValue(model, 2).empty());
}

}  // namespace alcedo::ui::test
