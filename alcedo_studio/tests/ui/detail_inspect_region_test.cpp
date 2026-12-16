//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/detail_inspect_region.hpp"

#include <gtest/gtest.h>

#include <limits>

namespace alcedo::ui::test {
namespace {

// A 6000 x 4000 edit frame, the crop of a 24 MP photo.
const QSize kEditFrame(6000, 4000);

TEST(DetailInspectRegionTest, PaneAtOneToOneTakesOnePhotoPixelForEachScreenPixel) {
  const auto region =
      ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(300.0, 200.0), 1.0, kEditFrame, 1);
  ASSERT_TRUE(region.has_value());
  EXPECT_EQ(region->target_pixels, QSize(300, 200));
  EXPECT_EQ(region->display_size, QSizeF(300.0, 200.0));
  EXPECT_EQ(region->region.x_, 2850);
  EXPECT_EQ(region->region.y_, 1900);
  EXPECT_EQ(region->region.reference_width_, 6000);
  EXPECT_EQ(region->region.reference_height_, 4000);
  EXPECT_EQ(region->region.target_width_, 300);
  EXPECT_EQ(region->region.target_height_, 200);
  // The region covers as many photo pixels as it has target pixels.
  EXPECT_FLOAT_EQ(region->region.scale_x_ * 6000.0F, 300.0F);
  EXPECT_FLOAT_EQ(region->region.scale_y_ * 4000.0F, 200.0F);
  EXPECT_DOUBLE_EQ(region->uv_rect.x(), 2850.0 / 6000.0);
  EXPECT_DOUBLE_EQ(region->uv_rect.width(), 300.0 / 6000.0);
}

TEST(DetailInspectRegionTest, DevicePixelRatioCountsPhysicalPixels) {
  // A 300 x 200 pane at 2x has 600 x 400 screen pixels: the region doubles, the display size
  // stays the pane.
  const auto region =
      ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(300.0, 200.0), 2.0, kEditFrame, 1);
  ASSERT_TRUE(region.has_value());
  EXPECT_EQ(region->target_pixels, QSize(600, 400));
  EXPECT_EQ(region->display_size, QSizeF(300.0, 200.0));
  EXPECT_EQ(region->region.x_, 2700);
  EXPECT_EQ(region->region.y_, 1800);

  // A fractional ratio rounds the screen pixels down; the display size follows them.
  const auto fractional =
      ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(301.0, 201.0), 1.5, kEditFrame, 1);
  ASSERT_TRUE(fractional.has_value());
  EXPECT_EQ(fractional->target_pixels, QSize(451, 301));
  EXPECT_DOUBLE_EQ(fractional->display_size.width(), 451.0 / 1.5);
  EXPECT_DOUBLE_EQ(fractional->display_size.height(), 301.0 / 1.5);
}

TEST(DetailInspectRegionTest, CenterIsClampedSoThatTheRegionStaysInsideTheCrop) {
  const auto corner =
      ComputeDetailInspectRegion(QPointF(-0.2, 1.4), QSizeF(300.0, 200.0), 1.0, kEditFrame, 1);
  ASSERT_TRUE(corner.has_value());
  EXPECT_EQ(corner->region.x_, 0);
  EXPECT_EQ(corner->region.y_, 3800);
  EXPECT_DOUBLE_EQ(corner->center_uv.x(), 150.0 / 6000.0);
  EXPECT_DOUBLE_EQ(corner->center_uv.y(), 1.0 - 100.0 / 4000.0);

  const auto edge =
      ComputeDetailInspectRegion(QPointF(1.0, 0.0), QSizeF(300.0, 200.0), 1.0, kEditFrame, 1);
  ASSERT_TRUE(edge.has_value());
  EXPECT_EQ(edge->region.x_, 5700);
  EXPECT_EQ(edge->region.y_, 0);
}

TEST(DetailInspectRegionTest, PhotoSmallerThanThePaneIsShownWholeAtOneToOne) {
  const auto region =
      ComputeDetailInspectRegion(QPointF(0.1, 0.9), QSizeF(800.0, 600.0), 1.0, QSize(640, 480), 1);
  ASSERT_TRUE(region.has_value());
  EXPECT_EQ(region->target_pixels, QSize(640, 480));
  EXPECT_EQ(region->display_size, QSizeF(640.0, 480.0));
  EXPECT_EQ(region->region.x_, 0);
  EXPECT_EQ(region->region.y_, 0);
  EXPECT_FLOAT_EQ(region->region.scale_x_, 1.0F);
  EXPECT_FLOAT_EQ(region->region.scale_y_, 1.0F);
  EXPECT_EQ(region->center_uv, QPointF(0.5, 0.5));

  // Smaller on one axis only: that axis is whole, the other is a part.
  const auto narrow =
      ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(800.0, 600.0), 1.0, QSize(400, 3000), 1);
  ASSERT_TRUE(narrow.has_value());
  EXPECT_EQ(narrow->target_pixels, QSize(400, 600));
  EXPECT_EQ(narrow->region.x_, 0);
  EXPECT_EQ(narrow->region.y_, 1200);
}

TEST(DetailInspectRegionTest, EmptyOrInvalidInputsGiveNoRegion) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  EXPECT_FALSE(
      ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(0.0, 200.0), 1.0, kEditFrame, 1));
  EXPECT_FALSE(ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(0.4, 0.4), 2.0, kEditFrame, 1));
  EXPECT_FALSE(
      ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(300.0, 200.0), 1.0, QSize(), 1));
  EXPECT_FALSE(
      ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(300.0, 200.0), 0.0, kEditFrame, 1));
  EXPECT_FALSE(
      ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(300.0, 200.0), nan, kEditFrame, 1));
  EXPECT_FALSE(
      ComputeDetailInspectRegion(QPointF(nan, 0.5), QSizeF(300.0, 200.0), 1.0, kEditFrame, 1));
}

TEST(DetailInspectRegionTest, PanMovesTheCenterAgainstThePointerByPhotoPixels) {
  // A drag of 60 logical pixels to the right at 2x shows 120 photo pixels further left.
  const QPointF moved =
      PanDetailInspectCenter(QPointF(0.5, 0.5), QPointF(60.0, -40.0), 2.0, kEditFrame, 1);
  EXPECT_DOUBLE_EQ(moved.x(), 0.5 - 120.0 / 6000.0);
  EXPECT_DOUBLE_EQ(moved.y(), 0.5 + 80.0 / 4000.0);
  // No edit frame or ratio: the center stays.
  EXPECT_EQ(PanDetailInspectCenter(QPointF(0.3, 0.4), QPointF(10.0, 10.0), 1.0, QSize(), 1),
            QPointF(0.3, 0.4));
  EXPECT_EQ(PanDetailInspectCenter(QPointF(0.3, 0.4), QPointF(10.0, 10.0), -1.0, kEditFrame, 1),
            QPointF(0.3, 0.4));
}

TEST(DetailInspectRegionTest, TwoHundredPercentCoversHalfThePhotoPixelsOnEachAxis) {
  // A 300 x 200 pane at 2x has 600 x 400 screen pixels; at 200 % they show 300 x 200 photo
  // pixels, each on 2 x 2 screen pixels.
  const auto region =
      ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(300.0, 200.0), 2.0, kEditFrame, 2);
  ASSERT_TRUE(region.has_value());
  EXPECT_EQ(region->target_pixels, QSize(300, 200));
  EXPECT_EQ(region->screen_pixels, QSize(600, 400));
  EXPECT_EQ(region->display_size, QSizeF(300.0, 200.0));
  EXPECT_EQ(region->region.x_, 2850);
  EXPECT_EQ(region->region.y_, 1900);
  EXPECT_EQ(region->region.target_width_, 300);
  EXPECT_FLOAT_EQ(region->region.scale_x_ * 6000.0F, 300.0F);

  // An odd count of screen pixels leaves the last one out, so each photo pixel stays square.
  const auto odd =
      ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(301.0, 201.0), 1.0, kEditFrame, 2);
  ASSERT_TRUE(odd.has_value());
  EXPECT_EQ(odd->target_pixels, QSize(150, 100));
  EXPECT_EQ(odd->screen_pixels, QSize(300, 200));
  EXPECT_EQ(odd->display_size, QSizeF(300.0, 200.0));

  // A photo smaller than the region is shown whole, enlarged.
  const auto small =
      ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(800.0, 600.0), 1.0, QSize(320, 240), 2);
  ASSERT_TRUE(small.has_value());
  EXPECT_EQ(small->target_pixels, QSize(320, 240));
  EXPECT_EQ(small->screen_pixels, QSize(640, 480));
}

TEST(DetailInspectRegionTest, MagnificationOutsideTheTwoStepsGivesNoRegion) {
  EXPECT_FALSE(
      ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(300.0, 200.0), 1.0, kEditFrame, 0));
  EXPECT_FALSE(
      ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(300.0, 200.0), 1.0, kEditFrame, 3));
  // One screen pixel holds no photo pixel at 200 %.
  EXPECT_FALSE(ComputeDetailInspectRegion(QPointF(0.5, 0.5), QSizeF(1.0, 1.0), 1.0, kEditFrame, 2));
  EXPECT_EQ(PanDetailInspectCenter(QPointF(0.3, 0.4), QPointF(10.0, 10.0), 1.0, kEditFrame, 0),
            QPointF(0.3, 0.4));
}

TEST(DetailInspectRegionTest, PanAtTwoHundredPercentMovesHalfThePhotoPixels) {
  // 60 logical pixels at 2x are 120 screen pixels: 60 photo pixels at 200 %.
  const QPointF moved =
      PanDetailInspectCenter(QPointF(0.5, 0.5), QPointF(60.0, -40.0), 2.0, kEditFrame, 2);
  EXPECT_DOUBLE_EQ(moved.x(), 0.5 - 60.0 / 6000.0);
  EXPECT_DOUBLE_EQ(moved.y(), 0.5 + 40.0 / 4000.0);
}

}  // namespace
}  // namespace alcedo::ui::test
