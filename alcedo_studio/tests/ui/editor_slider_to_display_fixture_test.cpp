//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

/// @file editor_slider_to_display_fixture_test.cpp
/// @brief The slider-to-display fixture on the current editor: a drag of the Exposure slider
///        reaches the main display, and the fixture names the value that each frame shows (#1489).

#include "support/editor_slider_to_display_fixture.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <optional>

#include "json.hpp"

namespace alcedo::ui::test {
namespace {

/// Stops that the drag adds to the exposure of the opened image.
constexpr double kExposureDragStops = 1.0;
constexpr double kExposureTolerance = 1e-4;

class EditorSliderToDisplayFixtureTest : public EditorSliderToDisplayFixture {
 protected:
  /// Exposure of the working document in EV.
  auto DocumentExposure() -> double {
    nlohmann::json exposure;
    EXPECT_TRUE(DocumentParameter("exposure", &exposure));
    return exposure.value("exposure_ev", 0.0);
  }

  /// A drag of the Exposure slider that ends kExposureDragStops above the document value.
  auto DragExposureUp() -> SliderDragTrace {
    SliderDragPlan plan;
    plan.field_key = QStringLiteral("exposure");
    plan.to        = DocumentExposure() + kExposureDragStops;
    plan.steps     = 20;
    return DragSlider(plan);
  }
};

TEST_F(EditorSliderToDisplayFixtureTest, ReleasedExposureDragEndsOnAFrameOfTheFinalValue) {
  ASSERT_TRUE(OpenImage(0));
  const auto before = main_display().last_frame();
  ASSERT_TRUE(before.has_value());
  ASSERT_TRUE(before->pixels.valid);
  const double exposure_before = DocumentExposure();

  const auto   trace           = DragExposureUp();
  ASSERT_TRUE(WaitForIdle());

  // The slider started on the document value, and the release is the last write.
  EXPECT_NEAR(trace.start_value, exposure_before, kExposureTolerance);
  ASSERT_GE(trace.writes.size(), 2U);
  EXPECT_TRUE(trace.writes.back().release);
  EXPECT_NEAR(trace.FinalValue(), exposure_before + kExposureDragStops, kExposureTolerance);

  // The edit is in the working document.
  EXPECT_NEAR(DocumentExposure(), trace.FinalValue(), kExposureTolerance);

  // The drag put frames on the display, and each frame that shows a write of the drag shows a
  // value that is not older than the value of the frame before it.
  const auto frames = main_display().frames();
  ASSERT_GT(frames.size(), trace.main_frames_before);
  double last_shown  = trace.start_value;
  int    drag_frames = 0;
  for (std::size_t index = trace.main_frames_before; index < frames.size(); ++index) {
    const auto& frame = frames[index];
    EXPECT_GT(frame.width, 0);
    EXPECT_GT(frame.height, 0);
    ASSERT_TRUE(frame.pixels.valid) << "frame " << index;
    for (const float channel : frame.pixels.mean_rgb) {
      EXPECT_TRUE(std::isfinite(channel));
      EXPECT_GE(channel, 0.0F);
      EXPECT_LE(channel, 1.0F);
    }
    const auto shown = ShownValue(frame, trace);
    if (!shown.has_value()) {
      continue;
    }
    ++drag_frames;
    EXPECT_GE(*shown, last_shown) << "frame " << index;
    last_shown = *shown;
  }
  EXPECT_GT(drag_frames, 0);

  // The last frame shows the released value on the whole image, and one stop more exposure
  // makes the picture lighter.
  const auto& last  = frames.back();
  const auto  shown = ShownValue(last, trace);
  ASSERT_TRUE(shown.has_value());
  EXPECT_DOUBLE_EQ(*shown, trace.FinalValue());
  EXPECT_NE(last.role, FrameRole::DetailPatch);
  EXPECT_GT(last.pixels.MeanLevel(), before->pixels.MeanLevel());
  EXPECT_GT(MaxCellDifference(last.pixels, before->pixels), 0.0F);
}

TEST_F(EditorSliderToDisplayFixtureTest, MeasurementCoversTheFramesOfTheDrag) {
  ASSERT_TRUE(OpenImage(0));
  const auto trace = DragExposureUp();
  ASSERT_TRUE(WaitForIdle());

  const auto measurement = Measure(main_display(), trace.main_frames_before);

  ASSERT_GT(measurement.displayed_frames, 0U);
  EXPECT_EQ(measurement.recorded_frames, measurement.displayed_frames);
  ASSERT_GT(measurement.write_to_display.count, 0U);
  EXPECT_GT(measurement.write_to_display.median_ns, 0);
  EXPECT_GE(measurement.write_to_display.p95_ns, measurement.write_to_display.median_ns);
  std::uint64_t executed = 0;
  for (const auto& [kind, counts] : measurement.passes) {
    executed += counts.executed;
  }
  EXPECT_GT(executed, 0U);
  EXPECT_GT(measurement.peak_texture_bytes, 0U);

  std::cout << "[slider-to-display] frames=" << measurement.displayed_frames
            << " write_to_display_median_ms=" << measurement.write_to_display.median_ns * 1.0e-6
            << " p95_ms=" << measurement.write_to_display.p95_ns * 1.0e-6
            << " texture_allocations=" << measurement.texture_allocations
            << " peak_texture_mb=" << measurement.peak_texture_bytes / (1024.0 * 1024.0)
            << " peak_device_mb=" << measurement.peak_device_used_bytes / (1024.0 * 1024.0) << "\n";
  for (const auto& [kind, counts] : measurement.passes) {
    std::cout << "[slider-to-display]   " << kind << " executed=" << counts.executed
              << " reused=" << counts.reused << "\n";
  }
}

}  // namespace
}  // namespace alcedo::ui::test
