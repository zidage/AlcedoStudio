//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

/// @file editor_detail_region_display_test.cpp
/// @brief A region of the open image in a second display target, from the slider to the frames
///        that each display gets (#1489): the region and the main frames take turns during a
///        drag, the region shows the released value, and a moved region, an image switch, and
///        a closed target change only their own target.

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>

#include "json.hpp"
#include "support/editor_slider_to_display_fixture.hpp"

namespace alcedo::ui::test {
namespace {

constexpr double kExposureDragStops = 1.0;
constexpr float  kRoiTolerance      = 0.02F;

class EditorDetailRegionDisplayTest : public EditorSliderToDisplayFixture {
 protected:
  [[nodiscard]] auto ImageCount() const -> std::size_t override { return 2; }

  auto               DocumentExposure() -> double {
    nlohmann::json exposure;
    EXPECT_TRUE(DocumentParameter("exposure", &exposure));
    return exposure.value("exposure_ev", 0.0);
  }

  auto DragExposureUp(int steps = 20) -> SliderDragTrace {
    SliderDragPlan plan;
    plan.field_key = QStringLiteral("exposure");
    plan.to        = DocumentExposure() + kExposureDragStops;
    plan.steps     = steps;
    return DragSlider(plan);
  }

  /// Show @p region in @p display and wait for its frame and for the editor to rest.
  void ShowAndWait(DisplayRecordingSink& display, const ViewportRenderRegion& region) {
    const auto frames_before = display.frame_count();
    ShowRegion(display, region);
    ASSERT_TRUE(WaitForFrameAfter(display, frames_before));
    ASSERT_TRUE(WaitForIdle());
  }

  static void ExpectShowsRegion(const DisplayedFrame& frame, const ViewportRenderRegion& region) {
    EXPECT_EQ(frame.role, FrameRole::DetailPatch);
    EXPECT_NEAR(frame.source_roi.x,
                static_cast<float>(region.x_) / static_cast<float>(region.reference_width_),
                kRoiTolerance);
    EXPECT_NEAR(frame.source_roi.y,
                static_cast<float>(region.y_) / static_cast<float>(region.reference_height_),
                kRoiTolerance);
    EXPECT_NEAR(frame.source_roi.width, region.scale_x_, kRoiTolerance);
    EXPECT_NEAR(frame.source_roi.height, region.scale_y_, kRoiTolerance);
    EXPECT_GT(frame.width, 0);
    EXPECT_GT(frame.height, 0);
    ASSERT_TRUE(frame.pixels.valid);
    for (const float channel : frame.pixels.mean_rgb) {
      EXPECT_TRUE(std::isfinite(channel));
      EXPECT_GE(channel, 0.0F);
      EXPECT_LE(channel, 1.0F);
    }
  }

  static void Print(const char* target, const DisplayTargetMeasurement& measurement) {
    std::cout << "[detail-region] " << target << " frames=" << measurement.displayed_frames
              << " write_to_display_median_ms=" << measurement.write_to_display.median_ns * 1.0e-6
              << " p95_ms=" << measurement.write_to_display.p95_ns * 1.0e-6
              << " texture_allocations=" << measurement.texture_allocations
              << " peak_texture_mb=" << measurement.peak_texture_bytes / (1024.0 * 1024.0)
              << " peak_device_mb=" << measurement.peak_device_used_bytes / (1024.0 * 1024.0)
              << "\n";
    for (const auto& [kind, counts] : measurement.passes) {
      std::cout << "[detail-region]   " << target << " " << kind << " executed=" << counts.executed
                << " reused=" << counts.reused << "\n";
    }
  }
};

TEST_F(EditorDetailRegionDisplayTest, RegionGoesToItsTargetAndTheMainDisplayGetsNoFrame) {
  ASSERT_TRUE(OpenImage(0));
  ASSERT_TRUE(WaitForIdle());
  auto&      inspector   = AddDisplayTarget();
  const auto main_frames = main_display().frame_count();
  const auto region      = ImageRegion(0.375F, 0.375F, 0.25F, 512);

  ShowAndWait(inspector, region);

  ASSERT_EQ(inspector.frame_count(), 1U);
  ExpectShowsRegion(*inspector.last_frame(), region);
  EXPECT_EQ(main_display().frame_count(), main_frames);
  EXPECT_TRUE(host().editor_session_service()->detail_region_error(inspector.id()).empty());
}

TEST_F(EditorDetailRegionDisplayTest, DragGivesBothDisplaysFramesAndTheRegionEndsOnTheRelease) {
  ASSERT_TRUE(OpenImage(0));
  ASSERT_TRUE(WaitForIdle());
  auto&      inspector = AddDisplayTarget();
  const auto region    = ImageRegion(0.375F, 0.375F, 0.25F, 512);
  ShowAndWait(inspector, region);
  const auto region_before        = *inspector.last_frame();
  const auto region_frames_before = inspector.frame_count();

  const auto trace                = DragExposureUp();
  ASSERT_TRUE(WaitForIdle());

  // The main display ends on the released value.
  const auto main_frames = main_display().frames();
  ASSERT_GT(main_frames.size(), trace.main_frames_before);
  const auto shown = ShownValue(main_frames.back(), trace);
  ASSERT_TRUE(shown.has_value());
  EXPECT_DOUBLE_EQ(*shown, trace.FinalValue());

  // The region got frames during the drag, and its last frame is newer than the last main
  // frame: it shows the released document, one stop lighter than before the drag.
  const auto region_frames = inspector.frames();
  ASSERT_GT(region_frames.size(), region_frames_before + 1U);
  for (std::size_t index = region_frames_before; index < region_frames.size(); ++index) {
    ExpectShowsRegion(region_frames[index], region);
    if (index > region_frames_before) {
      EXPECT_GT(region_frames[index].request_id, region_frames[index - 1].request_id);
      EXPECT_GE(region_frames[index].pixels.MeanLevel(),
                region_frames[index - 1].pixels.MeanLevel() - 1.0e-3F);
    }
  }
  EXPECT_GT(region_frames.back().request_id, main_frames.back().request_id);
  EXPECT_GT(region_frames.back().pixels.MeanLevel(), region_before.pixels.MeanLevel());

  // Each region frame of the drag names the write that it shows, in the order of the writes,
  // and the last one shows the released value.
  double region_shown = trace.start_value;
  for (std::size_t index = region_frames_before; index < region_frames.size(); ++index) {
    const auto value = ShownValue(region_frames[index], trace);
    ASSERT_TRUE(value.has_value()) << "region frame " << index;
    EXPECT_GE(*value, region_shown) << "region frame " << index;
    region_shown = *value;
  }
  EXPECT_DOUBLE_EQ(region_shown, trace.FinalValue());
  const auto region_measurement = Measure(inspector, region_frames_before);
  EXPECT_EQ(region_measurement.write_to_display.count, region_measurement.displayed_frames);
  EXPECT_GT(region_measurement.write_to_display.median_ns, 0);

  // The main frames of the drag still show values in the order of the writes.
  double last_shown = trace.start_value;
  for (std::size_t index = trace.main_frames_before; index < main_frames.size(); ++index) {
    EXPECT_NE(main_frames[index].role, FrameRole::DetailPatch);
    if (const auto value = ShownValue(main_frames[index], trace)) {
      EXPECT_GE(*value, last_shown) << "frame " << index;
      last_shown = *value;
    }
  }

  Print("main", Measure(main_display(), trace.main_frames_before));
  Print("region", Measure(inspector, region_frames_before));
}

TEST_F(EditorDetailRegionDisplayTest, TwoRegionTargetsBothShowTheReleaseAndAMoveRendersOneOnly) {
  ASSERT_TRUE(OpenImage(0));
  ASSERT_TRUE(WaitForIdle());
  auto&      left         = AddDisplayTarget();
  auto&      right        = AddDisplayTarget();
  const auto left_region  = ImageRegion(0.125F, 0.375F, 0.25F, 384);
  const auto right_region = ImageRegion(0.625F, 0.375F, 0.25F, 384);
  ShowAndWait(left, left_region);
  ShowAndWait(right, right_region);
  const auto left_before  = *left.last_frame();
  const auto right_before = *right.last_frame();

  const auto trace        = DragExposureUp();
  ASSERT_TRUE(WaitForIdle());

  const auto main_last = *main_display().last_frame();
  for (auto* display : {&left, &right}) {
    const auto& region = display == &left ? left_region : right_region;
    const auto& before = display == &left ? left_before : right_before;
    const auto  last   = display->last_frame();
    ASSERT_TRUE(last.has_value());
    ExpectShowsRegion(*last, region);
    EXPECT_GT(display->frame_count(), 2U);
    EXPECT_GT(last->request_id, main_last.request_id);
    EXPECT_GT(last->pixels.MeanLevel(), before.pixels.MeanLevel());
  }

  // A moved region renders its own target: the other target and the main display rest.
  const auto main_frames  = main_display().frame_count();
  const auto right_frames = right.frame_count();
  const auto moved        = ImageRegion(0.25F, 0.5F, 0.25F, 384);
  ShowAndWait(left, moved);
  ExpectShowsRegion(*left.last_frame(), moved);
  EXPECT_EQ(right.frame_count(), right_frames);
  EXPECT_EQ(main_display().frame_count(), main_frames);
}

TEST_F(EditorDetailRegionDisplayTest, ImageSwitchLeavesTheTargetEmptyUntilItShowsARegionAgain) {
  ASSERT_TRUE(OpenImage(0));
  ASSERT_TRUE(WaitForIdle());
  auto&      inspector = AddDisplayTarget();
  const auto region    = ImageRegion(0.375F, 0.375F, 0.25F, 512);
  ShowAndWait(inspector, region);
  const auto first_image_epoch = inspector.last_frame()->session_epoch;

  // The region request races with the switch: no frame of it arrives for the new image.
  ShowRegion(inspector, ImageRegion(0.125F, 0.125F, 0.25F, 512));
  ASSERT_TRUE(OpenImage(1));
  ASSERT_TRUE(WaitForIdle());
  const auto frames_after_switch = inspector.frame_count();
  for (const auto& frame : inspector.frames()) {
    EXPECT_EQ(frame.session_epoch, first_image_epoch);
  }

  // An edit of the new image renders no region of the previous one.
  (void)DragExposureUp(6);
  ASSERT_TRUE(WaitForIdle());
  EXPECT_EQ(inspector.frame_count(), frames_after_switch);

  const auto new_region = ImageRegion(0.375F, 0.375F, 0.25F, 512);
  ShowAndWait(inspector, new_region);
  ExpectShowsRegion(*inspector.last_frame(), new_region);
  EXPECT_NE(inspector.last_frame()->session_epoch, first_image_epoch);
}

TEST_F(EditorDetailRegionDisplayTest, ClosedTargetGetsNoFrameAndTheEditorKeepsRendering) {
  ASSERT_TRUE(OpenImage(0));
  ASSERT_TRUE(WaitForIdle());
  auto&      inspector = AddDisplayTarget();
  const auto region    = ImageRegion(0.375F, 0.375F, 0.25F, 512);
  ShowAndWait(inspector, region);

  // Close with a region render requested a moment before.
  ShowRegion(inspector, ImageRegion(0.125F, 0.125F, 0.25F, 512));
  CloseDisplayTarget(inspector);
  ASSERT_TRUE(WaitForIdle());
  const auto frames_after_close = inspector.frame_count();

  const auto trace              = DragExposureUp(8);
  ASSERT_TRUE(WaitForIdle());
  EXPECT_EQ(inspector.frame_count(), frames_after_close);
  const auto shown = ShownValue(*main_display().last_frame(), trace);
  ASSERT_TRUE(shown.has_value());
  EXPECT_DOUBLE_EQ(*shown, trace.FinalValue());
  EXPECT_TRUE(session()->last_error().isEmpty()) << session()->last_error().toStdString();
}

}  // namespace
}  // namespace alcedo::ui::test
