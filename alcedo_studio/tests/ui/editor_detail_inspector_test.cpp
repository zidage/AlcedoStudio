//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

/// @file editor_detail_inspector_test.cpp
/// @brief The region owner of the Detail page (#1490) on the production editor path.
///
/// The view image is a DisplayRecordingSink that the inspector registers as its target, as it
/// registers slot 0 of the detail viewport in the application. The edit frame comes from the last
/// frame of the main display, as the main viewport gives it in the application.

#include <gtest/gtest.h>

#include <QSize>
#include <QSizeF>
#include <algorithm>
#include <cmath>
#include <cstddef>

#include "json.hpp"
#include "support/editor_slider_to_display_fixture.hpp"
#include "ui/alcedo_main/album_backend/editor_detail_inspector.hpp"
#include "ui/alcedo_main/album_backend/editor_session_controller.hpp"

namespace alcedo::ui::test {
namespace {

constexpr float  kRoiTolerance      = 1.0e-3F;
constexpr double kExposureDragStops = 1.0;

class EditorDetailInspectorTest : public EditorSliderToDisplayFixture {
 protected:
  [[nodiscard]] auto ImageCount() const -> std::size_t override { return 2; }

  auto inspector() -> EditorDetailInspector& { return *session()->detail_inspector(); }

  /// The edit frame of the last frame of the main display.
  auto EditFrame() -> QSize {
    const auto frame = main_display().last_frame();
    if (!frame.has_value()) {
      ADD_FAILURE() << "the main display has no frame";
      return {};
    }
    return {frame->edit_width, frame->edit_height};
  }

  /// Bind @p display as the view image of @p pane logical pixels at @p ratio and show the view.
  void OpenView(DisplayRecordingSink& display, QSizeF pane, double ratio) {
    // The session reads the magnification from QSettings; the tests start at 100 %.
    inspector().setMagnification(1);
    inspector().AttachSink(&display);
    inspector().setPaneSize(pane);
    inspector().setDevicePixelRatio(ratio);
    inspector().SetEditExtent(EditFrame());
    inspector().setShown(true);
  }

  /// Wait for a frame of @p display after @p frames_before and for the editor to rest.
  void WaitForViewFrame(const DisplayRecordingSink& display, std::size_t frames_before) {
    ASSERT_TRUE(WaitForFrameAfter(display, frames_before));
    ASSERT_TRUE(WaitForIdle());
  }

  auto DragExposureUp(int steps) -> SliderDragTrace {
    nlohmann::json exposure;
    EXPECT_TRUE(DocumentParameter("exposure", &exposure));
    SliderDragPlan plan;
    plan.field_key = QStringLiteral("exposure");
    plan.to        = exposure.value("exposure_ev", 0.0) + kExposureDragStops;
    plan.steps     = steps;
    return DragSlider(plan);
  }

  /// The frame shows the region of the inspector, at one photo pixel for each target pixel.
  void ExpectShowsTheRegion(const DisplayedFrame& frame) {
    const QRectF region = inspector().region_rect();
    const QSize  pixels = inspector().target_pixels();
    EXPECT_EQ(frame.role, FrameRole::DetailPatch);
    EXPECT_NEAR(frame.source_roi.x, region.x(), kRoiTolerance);
    EXPECT_NEAR(frame.source_roi.y, region.y(), kRoiTolerance);
    EXPECT_NEAR(frame.source_roi.width, region.width(), kRoiTolerance);
    EXPECT_NEAR(frame.source_roi.height, region.height(), kRoiTolerance);
    EXPECT_EQ(frame.width, pixels.width());
    EXPECT_EQ(frame.height, pixels.height());
    EXPECT_NEAR(region.width() * frame.edit_width, frame.width, 1.0);
    EXPECT_NEAR(region.height() * frame.edit_height, frame.height, 1.0);
  }
};

TEST_F(EditorDetailInspectorTest, ViewOpensAtTheCenterAtOneToOneAndFollowsAnEdit) {
  ASSERT_TRUE(OpenImage(0));
  ASSERT_TRUE(WaitForIdle());
  auto&      view        = NewDisplay();
  const auto main_frames = main_display().frame_count();

  // 160 x 120 logical pixels at 2x: 320 x 240 photo pixels around the middle of the photo.
  OpenView(view, QSizeF(160.0, 120.0), 2.0);
  WaitForViewFrame(view, 0);
  ASSERT_TRUE(inspector().has_region());
  EXPECT_EQ(inspector().target_pixels(), QSize(320, 240));
  EXPECT_EQ(inspector().display_size(), QSizeF(160.0, 120.0));
  const QRectF region = inspector().region_rect();
  EXPECT_NEAR(region.center().x(), 0.5, 1.0e-3);
  EXPECT_NEAR(region.center().y(), 0.5, 1.0e-3);
  ExpectShowsTheRegion(*view.last_frame());
  EXPECT_EQ(main_display().frame_count(), main_frames);
  const auto before = *view.last_frame();

  // An edit keeps the region and reaches the view with its last value.
  const auto trace = DragExposureUp(12);
  ASSERT_TRUE(WaitForIdle());
  EXPECT_EQ(inspector().region_rect(), region);
  const auto last = view.last_frame();
  ASSERT_TRUE(last.has_value());
  ExpectShowsTheRegion(*last);
  EXPECT_GT(last->request_id, main_display().last_frame()->request_id);
  const auto shown = ShownValue(*last, trace);
  ASSERT_TRUE(shown.has_value());
  EXPECT_DOUBLE_EQ(*shown, trace.FinalValue());
  EXPECT_GT(last->pixels.MeanLevel(), before.pixels.MeanLevel());
  EXPECT_TRUE(inspector().error_text().isEmpty()) << inspector().error_text().toStdString();
}

// #1495: the Sharpen slider of the Detail page writes the selected Color Grade. One drag is one
// history step; neither the drag nor a node change moves the region of the view.
TEST_F(EditorDetailInspectorTest, GradeSharpenDragIsOneHistoryStepAndKeepsTheRegion) {
  ASSERT_TRUE(OpenImage(0));
  ASSERT_TRUE(WaitForIdle());
  auto& view = NewDisplay();
  OpenView(view, QSizeF(160.0, 120.0), 2.0);
  WaitForViewFrame(view, 0);
  ASSERT_TRUE(inspector().has_region());
  const QRectF region         = inspector().region_rect();
  const auto   commits_before = session()->history_snapshot().commits.size();
  const auto   frames_before  = view.frame_count();

  SliderDragPlan plan;
  plan.field_key   = QStringLiteral("grade_sharpen");
  plan.to          = -30.0;
  plan.steps       = 8;
  const auto trace = DragSlider(plan);
  ASSERT_TRUE(WaitForIdle());
  ASSERT_FALSE(trace.writes.empty());

  const auto history = session()->history_snapshot();
  ASSERT_EQ(history.commits.size(), commits_before + 1);
  const auto sharpen_commits =
      std::count_if(history.commits.begin(), history.commits.end(),
                    [](const auto& commit) { return commit.field_key == "grade_sharpen"; });
  EXPECT_EQ(sharpen_commits, 1);
  nlohmann::json sharpen;
  ASSERT_TRUE(DocumentParameter("grade_sharpen", &sharpen));
  EXPECT_FLOAT_EQ(sharpen.value("amount", 0.0F), static_cast<float>(trace.FinalValue()));
  EXPECT_LT(trace.FinalValue(), 0.0);

  EXPECT_EQ(inspector().region_rect(), region);
  ASSERT_GT(view.frame_count(), frames_before);
  const auto last = view.last_frame();
  ASSERT_TRUE(last.has_value());
  ExpectShowsTheRegion(*last);
  const auto shown = ShownValue(*last, trace);
  ASSERT_TRUE(shown.has_value());
  EXPECT_DOUBLE_EQ(*shown, trace.FinalValue());

  // Selecting the DRT node is no edit and keeps the region.
  nodes().selectDrt();
  ASSERT_TRUE(WaitForIdle());
  EXPECT_EQ(session()->history_snapshot().commits.size(), commits_before + 1);
  EXPECT_EQ(inspector().region_rect(), region);
  EXPECT_TRUE(inspector().error_text().isEmpty()) << inspector().error_text().toStdString();
}

TEST_F(EditorDetailInspectorTest, PatchMatchesTheSameAreaOfTheFullFrame) {
  ASSERT_TRUE(OpenImage(0));
  ASSERT_TRUE(WaitForIdle());
  const auto full = main_display().last_frame();
  ASSERT_TRUE(full.has_value());
  ASSERT_TRUE(full->pixels.valid);
  ASSERT_NE(full->role, FrameRole::DetailPatch);

  // One cell of the summary grid of the full frame, at 100 %.
  const QSize edit = EditFrame();
  ASSERT_FALSE(edit.isEmpty());
  constexpr int kColumn = 3;
  constexpr int kRow    = 4;
  auto&         view    = NewDisplay();
  inspector().centerOn((kColumn + 0.5) / kDisplaySummaryGrid, (kRow + 0.5) / kDisplaySummaryGrid);
  OpenView(view,
           QSizeF(static_cast<double>(edit.width()) / kDisplaySummaryGrid,
                  static_cast<double>(edit.height()) / kDisplaySummaryGrid),
           1.0);
  WaitForViewFrame(view, 0);
  const auto patch = view.last_frame();
  ASSERT_TRUE(patch.has_value());
  ExpectShowsTheRegion(*patch);
  ASSERT_TRUE(patch->pixels.valid);
  EXPECT_NEAR(patch->source_roi.x, static_cast<float>(kColumn) / kDisplaySummaryGrid, 1.0e-3F);
  EXPECT_NEAR(patch->source_roi.y, static_cast<float>(kRow) / kDisplaySummaryGrid, 1.0e-3F);

  // The full frame reduces the photo to 2048 pixels; the mean of an area does not change.
  const float full_cell =
      full->pixels.cells[static_cast<std::size_t>(kRow * kDisplaySummaryGrid + kColumn)];
  EXPECT_NEAR(patch->pixels.MeanLevel(), full_cell, 0.02F);
}

TEST_F(EditorDetailInspectorTest, PanMovesTheRegionWithoutAFrameOfTheMainDisplay) {
  ASSERT_TRUE(OpenImage(0));
  ASSERT_TRUE(WaitForIdle());
  auto& view = NewDisplay();
  OpenView(view, QSizeF(200.0, 150.0), 1.0);
  WaitForViewFrame(view, 0);
  const QRectF before      = inspector().region_rect();
  const auto   main_frames = main_display().frame_count();
  const QSize  edit        = EditFrame();

  // The photo follows the pointer: a drag to the left shows the photo further right.
  const auto view_frames = view.frame_count();
  inspector().panBy(-100.0, 40.0);
  WaitForViewFrame(view, view_frames);
  const QRectF after = inspector().region_rect();
  EXPECT_NEAR((after.x() - before.x()) * edit.width(), 100.0, 1.0);
  EXPECT_NEAR((after.y() - before.y()) * edit.height(), -40.0, 1.0);
  EXPECT_EQ(after.size(), before.size());
  ExpectShowsTheRegion(*view.last_frame());
  EXPECT_EQ(main_display().frame_count(), main_frames);

  // A pan past the crop stops at the edge and does not build up.
  inspector().panBy(1.0e6, 1.0e6);
  ASSERT_TRUE(WaitForIdle());
  EXPECT_EQ(inspector().region_rect().topLeft(), QPointF(0.0, 0.0));
  const auto at_edge = view.frame_count();
  inspector().panBy(1.0e6, 0.0);
  ASSERT_TRUE(WaitForIdle());
  EXPECT_EQ(view.frame_count(), at_edge);
  inspector().panBy(-10.0, 0.0);
  ASSERT_TRUE(WaitForIdle());
  EXPECT_NEAR(inspector().region_rect().x() * edit.width(), 10.0, 1.0);
}

// 200 %: half the photo pixels around the same center, each on 2 x 2 screen pixels; a pan moves
// the photo with the pointer, so by half the photo pixels of 100 %.
TEST_F(EditorDetailInspectorTest, TwoHundredPercentKeepsTheCenterAndRendersHalfThePixels) {
  ASSERT_TRUE(OpenImage(0));
  ASSERT_TRUE(WaitForIdle());
  auto& view = NewDisplay();
  OpenView(view, QSizeF(200.0, 150.0), 1.0);
  WaitForViewFrame(view, 0);
  inspector().panBy(-120.0, 60.0);
  ASSERT_TRUE(WaitForIdle());
  const QRectF one_to_one    = inspector().region_rect();
  const auto   main_frames   = main_display().frame_count();
  const QSize  edit          = EditFrame();

  const auto   frames_before = view.frame_count();
  inspector().setMagnification(2);
  WaitForViewFrame(view, frames_before);
  EXPECT_EQ(inspector().magnification(), 2);
  EXPECT_EQ(inspector().target_pixels(), QSize(100, 75));
  EXPECT_EQ(inspector().screen_pixels(), QSize(200, 150));
  EXPECT_EQ(inspector().display_size(), QSizeF(200.0, 150.0));
  const QRectF enlarged = inspector().region_rect();
  EXPECT_NEAR(enlarged.center().x() * edit.width(), one_to_one.center().x() * edit.width(), 1.0);
  EXPECT_NEAR(enlarged.center().y() * edit.height(), one_to_one.center().y() * edit.height(), 1.0);
  ExpectShowsTheRegion(*view.last_frame());
  EXPECT_EQ(main_display().frame_count(), main_frames);

  const auto pan_frames = view.frame_count();
  inspector().panBy(-40.0, 0.0);
  WaitForViewFrame(view, pan_frames);
  EXPECT_NEAR((inspector().region_rect().x() - enlarged.x()) * edit.width(), 20.0, 1.0);

  // Values other than 100 % and 200 % change nothing.
  inspector().setMagnification(3);
  EXPECT_EQ(inspector().magnification(), 2);
  inspector().setMagnification(1);
  ASSERT_TRUE(WaitForIdle());
  EXPECT_EQ(inspector().target_pixels(), QSize(200, 150));
}

TEST_F(EditorDetailInspectorTest, HiddenViewRequestsNothingAndShowsTheLastEditWhenShown) {
  ASSERT_TRUE(OpenImage(0));
  ASSERT_TRUE(WaitForIdle());
  auto& view = NewDisplay();
  OpenView(view, QSizeF(200.0, 150.0), 1.0);
  WaitForViewFrame(view, 0);
  const QRectF region = inspector().region_rect();
  const auto   before = *view.last_frame();

  inspector().setShown(false);
  EXPECT_FALSE(inspector().has_region());
  const auto hidden_frames = view.frame_count();
  const auto trace         = DragExposureUp(8);
  ASSERT_TRUE(WaitForIdle());
  EXPECT_EQ(view.frame_count(), hidden_frames);

  // Shown again: the same region, with the released value.
  inspector().setShown(true);
  WaitForViewFrame(view, hidden_frames);
  EXPECT_EQ(inspector().region_rect(), region);
  ExpectShowsTheRegion(*view.last_frame());
  // The frame renders the released document: one stop lighter than before the drag.
  EXPECT_GT(view.last_frame()->pixels.MeanLevel(), before.pixels.MeanLevel());
  EXPECT_GT(view.last_frame()->request_id, main_display().last_frame()->request_id);
  EXPECT_GT(trace.FinalValue(), trace.start_value);
}

TEST_F(EditorDetailInspectorTest, ImageSwitchClearsTheRegionUntilTheNextPhotoHasItsFrame) {
  ASSERT_TRUE(OpenImage(0));
  ASSERT_TRUE(WaitForIdle());
  auto& view = NewDisplay();
  OpenView(view, QSizeF(200.0, 150.0), 1.0);
  WaitForViewFrame(view, 0);
  const auto first_epoch = view.last_frame()->session_epoch;
  inspector().panBy(-300.0, 0.0);
  ASSERT_TRUE(WaitForIdle());

  ASSERT_TRUE(OpenImage(1));
  ASSERT_TRUE(WaitForIdle());
  // The session of the next photo: no region until its edit frame is known.
  EXPECT_FALSE(inspector().has_region());
  for (const auto& frame : view.frames()) {
    EXPECT_EQ(frame.session_epoch, first_epoch);
  }
  const auto frames_before = view.frame_count();
  inspector().SetEditExtent(EditFrame());
  WaitForViewFrame(view, frames_before);
  ASSERT_TRUE(inspector().has_region());
  // The view starts again at the middle of the next photo.
  EXPECT_NEAR(inspector().region_rect().center().x(), 0.5, 1.0e-3);
  EXPECT_NE(view.last_frame()->session_epoch, first_epoch);
  ExpectShowsTheRegion(*view.last_frame());
}

TEST_F(EditorDetailInspectorTest, ReleaseWithARenderInFlightLeavesTheEditorRendering) {
  ASSERT_TRUE(OpenImage(0));
  ASSERT_TRUE(WaitForIdle());
  auto& view = NewDisplay();
  OpenView(view, QSizeF(200.0, 150.0), 1.0);
  WaitForViewFrame(view, 0);

  // A move requests a frame a moment before the view goes.
  inspector().panBy(-50.0, -50.0);
  inspector().ReleaseTarget();
  EXPECT_EQ(inspector().target_id(), 0U);
  EXPECT_FALSE(inspector().has_region());
  EXPECT_FALSE(session()->presentation_registry()->Contains(view.id()));
  ASSERT_TRUE(WaitForIdle());
  const auto frames_after_release = view.frame_count();

  const auto trace = DragExposureUp(6);
  ASSERT_TRUE(WaitForIdle());
  EXPECT_EQ(view.frame_count(), frames_after_release);
  const auto shown = ShownValue(*main_display().last_frame(), trace);
  ASSERT_TRUE(shown.has_value());
  EXPECT_DOUBLE_EQ(*shown, trace.FinalValue());
  EXPECT_TRUE(session()->last_error().isEmpty()) << session()->last_error().toStdString();
}

}  // namespace
}  // namespace alcedo::ui::test
