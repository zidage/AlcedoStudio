//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "edit/geometry/render_geometry_resolver.hpp"

#include "edit/geometry/crop_frame.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace alcedo {
namespace {

constexpr float kPxEps = 1e-4f;

auto            ResolveSimple(const SourceGeometry& source, const ImageGeometryParams& image = {},
                              const ViewRequest& view = {}, const ResolutionRequest& resolution = {},
                              const SamplingFootprint& footprint = {}) -> ResolvedRenderGeometry {
  return ResolveRenderGeometry(source, image, view, resolution, footprint);
}

}  // namespace

TEST(GpuDagGeometry, RenderGeometryRoundTripsReferenceAndRenderPixelCenters) {
  ImageGeometryParams image;
  image.crop_rect        = NormalizedRect{0.10f, 0.15f, 0.70f, 0.60f};
  image.rotation_degrees = 23.0f;
  ViewRequest view;
  view.visible_rect_in_edit_space = NormalizedRect{0.20f, 0.10f, 0.50f, 0.60f};
  view.viewport_extent            = Extent2D{320, 240};
  const auto geometry = ResolveSimple(MakeSourceGeometry({80, 60}, {80, 60}), image, view, {}, {});

  float      max_err  = 0.0f;
  for (std::uint32_t y = 0; y < geometry.render_extent.height; y += 7) {
    for (std::uint32_t x = 0; x < geometry.render_extent.width; x += 11) {
      const auto center = PixelCenter(x, y);
      const auto ref    = TransformPoint(geometry.render_to_reference, center);
      const auto back   = TransformPoint(geometry.reference_to_render, ref);
      max_err           = std::max(max_err, std::fabs(back.x - center.x));
      max_err           = std::max(max_err, std::fabs(back.y - center.y));
    }
  }
  EXPECT_LT(max_err, kPxEps);
}

TEST(GpuDagGeometry, FullCropZeroRotationMapsReferenceCornersToRenderCorners) {
  const auto geometry = ResolveSimple(MakeSourceGeometry({64, 48}, {64, 48}));
  EXPECT_EQ(geometry.render_extent, (Extent2D{64, 48}));
  EXPECT_EQ(geometry.edit_extent, (Extent2D{64, 48}));
  EXPECT_TRUE(IsIdentityResample(geometry));

  const auto top_left = TransformPoint(geometry.render_to_reference, PixelCenter(0, 0));
  EXPECT_NEAR(top_left.x, 0.5f, kPxEps);
  EXPECT_NEAR(top_left.y, 0.5f, kPxEps);

  const auto bottom_right = TransformPoint(geometry.render_to_reference, PixelCenter(63, 47));
  EXPECT_NEAR(bottom_right.x, 63.5f, kPxEps);
  EXPECT_NEAR(bottom_right.y, 47.5f, kPxEps);
}

TEST(GpuDagGeometry, RotatedCropOutputIsTheCropFrameAndSamplesOnlyTheSource) {
  ImageGeometryParams image;
  image.crop_rect        = NormalizedRect{0.30f, 0.25f, 0.40f, 0.50f};
  image.rotation_degrees = 10.0f;
  const Extent2D source{200, 100};
  const auto     geometry = ResolveSimple(MakeSourceGeometry(source, source), image);

  // The frame already fits inside the source at 10 degrees, so it is kept and the output is
  // exactly the crop frame: 80 x 50 source pixels.
  EXPECT_EQ(geometry.edit_extent, (Extent2D{80, 50}));

  // Every output corner samples inside the source: a rotated crop has no border corners.
  const float render_w = static_cast<float>(geometry.render_extent.width);
  const float render_h = static_cast<float>(geometry.render_extent.height);
  for (const Vector2 corner : {Vector2{0.0f, 0.0f}, Vector2{render_w, 0.0f},
                               Vector2{render_w, render_h}, Vector2{0.0f, render_h}}) {
    const auto reference = TransformPoint(geometry.render_to_reference, corner);
    EXPECT_GE(reference.x, -1.0e-3f);
    EXPECT_LE(reference.x, 200.0f + 1.0e-3f);
    EXPECT_GE(reference.y, -1.0e-3f);
    EXPECT_LE(reference.y, 100.0f + 1.0e-3f);
  }
}

TEST(GpuDagGeometry, RotatedFullFrameCropShrinksSoCornersStayInsideSource) {
  ImageGeometryParams image;
  image.rotation_degrees = 12.0f;
  const Extent2D source{300, 200};
  const auto     geometry = ResolveSimple(MakeSourceGeometry(source, source), image);

  EXPECT_LT(geometry.edit_extent.width, 300u);
  EXPECT_LT(geometry.edit_extent.height, 200u);
  // The crop aspect is kept while shrinking.
  EXPECT_NEAR(static_cast<float>(geometry.edit_extent.width) /
                  static_cast<float>(geometry.edit_extent.height),
              1.5f, 0.02f);
  const float render_w = static_cast<float>(geometry.render_extent.width);
  const float render_h = static_cast<float>(geometry.render_extent.height);
  for (const Vector2 corner : {Vector2{0.0f, 0.0f}, Vector2{render_w, 0.0f},
                               Vector2{render_w, render_h}, Vector2{0.0f, render_h}}) {
    const auto reference = TransformPoint(geometry.render_to_reference, corner);
    EXPECT_GE(reference.x, -0.5f);
    EXPECT_LE(reference.x, 300.5f);
    EXPECT_GE(reference.y, -0.5f);
    EXPECT_LE(reference.y, 200.5f);
  }
}

TEST(GpuDagGeometry, RotatedSourceBoundsFrameContainsTheWholeRotatedSource) {
  ImageGeometryParams image;
  image.rotation_degrees = 30.0f;
  image.output_frame     = GeometryOutputFrame::RotatedSourceBounds;
  const auto geometry    = ResolveSimple(MakeSourceGeometry({200, 100}, {200, 100}), image);

  const float edit_w     = static_cast<float>(geometry.edit_extent.width);
  const float edit_h     = static_cast<float>(geometry.edit_extent.height);
  EXPECT_GT(edit_w, 200.0f);
  EXPECT_GT(edit_h, 100.0f);
  for (const Vector2 corner : {Vector2{0.0f, 0.0f}, Vector2{200.0f, 0.0f},
                               Vector2{200.0f, 100.0f}, Vector2{0.0f, 100.0f}}) {
    const auto edit = TransformPoint(geometry.reference_to_edit, corner);
    EXPECT_GE(edit.x, -1.0e-3f);
    EXPECT_LE(edit.x, edit_w + 1.0e-3f);
    EXPECT_GE(edit.y, -1.0e-3f);
    EXPECT_LE(edit.y, edit_h + 1.0e-3f);
  }
}

TEST(GpuDagGeometry, CropFrameCornersMapToOutputCornersForTheOverlay) {
  ImageGeometryParams image;
  image.crop_rect        = NormalizedRect{0.30f, 0.25f, 0.40f, 0.50f};
  image.rotation_degrees = -8.0f;
  const Extent2D source{400, 300};
  const auto     geometry = ResolveSimple(MakeSourceGeometry(source, source), image);

  // The overlay draws the frame from CropFrameCornersInReference; the render must put those
  // points on the output corners, clockwise from the top-left.
  const auto corners =
      CropFrameCornersInReference(image.crop_rect, image.rotation_degrees, source);
  const float edit_w = static_cast<float>(geometry.edit_extent.width);
  const float edit_h = static_cast<float>(geometry.edit_extent.height);
  const Vector2 expected[] = {{0.0f, 0.0f}, {edit_w, 0.0f}, {edit_w, edit_h}, {0.0f, edit_h}};
  for (size_t i = 0; i < corners.size(); ++i) {
    const auto edit = TransformPoint(geometry.reference_to_edit, corners[i]);
    EXPECT_NEAR(edit.x, expected[i].x, 0.6f) << "corner " << i;
    EXPECT_NEAR(edit.y, expected[i].y, 0.6f) << "corner " << i;
  }
}

TEST(GpuDagGeometry, ViewportCropAndDynamicScaleProduceRequestedRenderExtent) {
  ViewRequest view;
  view.viewport_extent = Extent2D{1920, 1080};
  ResolutionRequest half;
  half.render_scale = 0.5f;
  const auto scaled = ResolveSimple(MakeSourceGeometry({100, 100}, {100, 100}), {}, view, half, {});
  EXPECT_EQ(scaled.render_extent, (Extent2D{960, 540}));

  ResolutionRequest clamped;
  clamped.render_scale = 1.0f;
  clamped.max_edge     = 800;
  const auto capped =
      ResolveSimple(MakeSourceGeometry({100, 100}, {100, 100}), {}, view, clamped, {});
  EXPECT_EQ(capped.render_extent, (Extent2D{800, 450}));
}

TEST(GpuDagGeometry, RoiLargerThanViewportIsDownsampledToPhysicalTarget) {
  ViewRequest view;
  view.visible_rect_in_edit_space = NormalizedRect{0.25f, 0.25f, 0.50f, 0.50f};
  view.viewport_extent            = Extent2D{800, 600};

  const auto geometry =
      ResolveSimple(MakeSourceGeometry({4000, 3000}, {4000, 3000}), {}, view, {}, {});

  EXPECT_EQ(geometry.render_extent, (Extent2D{800, 600}));
  EXPECT_EQ(geometry.filter, TextureFilter::Bilinear);
}

TEST(GpuDagGeometry, RoiSmallerThanViewportKeepsNativePixelsForNearestViewerExpansion) {
  ViewRequest view;
  view.visible_rect_in_edit_space = NormalizedRect{0.25f, 0.25f, 0.125f, 0.125f};
  view.viewport_extent            = Extent2D{800, 600};

  const auto geometry =
      ResolveSimple(MakeSourceGeometry({4000, 3000}, {4000, 3000}), {}, view, {}, {});

  EXPECT_EQ(geometry.render_extent, (Extent2D{500, 375}));
  EXPECT_EQ(geometry.filter, TextureFilter::Bilinear);
}

TEST(GpuDagGeometry, DecodeScaleDoesNotChangeNormalizedReferenceCoordinates) {
  ImageGeometryParams image;
  image.crop_rect    = NormalizedRect{0.25f, 0.25f, 0.50f, 0.50f};
  const auto full    = ResolveSimple(MakeSourceGeometry({400, 300}, {400, 300}), image);
  const auto quarter = ResolveSimple(MakeSourceGeometry({100, 75}, {400, 300}, {}, 2), image);

  EXPECT_EQ(full.edit_extent, quarter.edit_extent);
  EXPECT_EQ(full.render_extent, quarter.render_extent);

  const auto n_full = NormalizedFromPixelCenter(
      TransformPoint(full.render_to_reference, PixelCenter(10, 8)), full.full_reference_extent);
  const auto n_quarter =
      NormalizedFromPixelCenter(TransformPoint(quarter.render_to_reference, PixelCenter(10, 8)),
                                quarter.full_reference_extent);
  EXPECT_NEAR(n_full.x, n_quarter.x, 1.0e-5f);
  EXPECT_NEAR(n_full.y, n_quarter.y, 1.0e-5f);

  const auto n_decoded = NormalizedFromPixelCenter(PixelCenter(3, 5), Extent2D{100, 75});
  const auto n_ref     = NormalizedFromPixelCenter(
      TransformPoint(quarter.decoded_to_reference, PixelCenter(3, 5)), Extent2D{400, 300});
  EXPECT_NEAR(n_decoded.x, n_ref.x, 1.0e-5f);
  EXPECT_NEAR(n_decoded.y, n_ref.y, 1.0e-5f);
}

TEST(GpuDagGeometry, RequiredInputRegionExpandsForBicubicFootprintAndClampsToDecodedBounds) {
  ViewRequest view;
  view.visible_rect_in_edit_space = NormalizedRect{0.0f, 0.0f, 0.25f, 0.25f};
  SamplingFootprint footprint;
  footprint.radius_x = 2.0f;
  footprint.radius_y = 2.0f;
  const auto edge = ResolveSimple(MakeSourceGeometry({64, 64}, {64, 64}), {}, view, {}, footprint);
  EXPECT_EQ(edge.required_decoded_region.x, 0);
  EXPECT_EQ(edge.required_decoded_region.y, 0);
  EXPECT_GE(edge.required_decoded_region.width, 16);
  EXPECT_LE(edge.required_decoded_region.X1(), 64);
  EXPECT_LE(edge.required_decoded_region.Y1(), 64);

  view.visible_rect_in_edit_space = NormalizedRect{0.25f, 0.25f, 0.50f, 0.50f};
  const auto interior =
      ResolveSimple(MakeSourceGeometry({64, 64}, {64, 64}), {}, view, {}, footprint);
  EXPECT_GE(interior.required_decoded_region.x, 0);
  EXPECT_LT(interior.required_decoded_region.x, 16);
  EXPECT_GT(interior.required_decoded_region.X1(), 48);
  EXPECT_LE(interior.required_decoded_region.X1(), 64);
}

TEST(GpuDagGeometry, ResolveRenderGeometryRejectsZeroExtent) {
  EXPECT_THROW(ResolveSimple(MakeSourceGeometry({0, 10}, {10, 10})), std::runtime_error);
  EXPECT_THROW(ResolveSimple(MakeSourceGeometry({10, 10}, {0, 10})), std::runtime_error);
  ResolutionRequest bad;
  bad.render_scale = 0.0f;
  EXPECT_THROW(ResolveSimple(MakeSourceGeometry({10, 10}, {10, 10}), {}, {}, bad, {}),
               std::runtime_error);
}

// #1492: a region render enlarged for its neighborhood operations keeps its render grid, so each
// pixel of the requested region samples the point it sampled before.
TEST(GpuDagGeometry, PaddedRegionKeepsTheRenderGridOfTheRequestedRegion) {
  ImageGeometryParams image;
  image.crop_rect        = NormalizedRect{0.10f, 0.15f, 0.70f, 0.60f};
  image.rotation_degrees = 23.0f;
  ViewRequest view;
  view.visible_rect_in_edit_space = NormalizedRect{0.30f, 0.25f, 0.40f, 0.40f};
  view.viewport_extent            = Extent2D{160, 120};
  const auto geometry =
      ResolveSimple(MakeSourceGeometry({400, 300}, {400, 300}), image, view, {}, {});
  const auto padded = PadRenderGeometry(geometry, 16, {});

  EXPECT_EQ(padded.output_region.x, 16);
  EXPECT_EQ(padded.output_region.y, 16);
  EXPECT_EQ(padded.output_region.width, static_cast<std::int32_t>(geometry.render_extent.width));
  EXPECT_EQ(padded.output_region.height, static_cast<std::int32_t>(geometry.render_extent.height));
  EXPECT_EQ(padded.geometry.render_extent,
            (Extent2D{geometry.render_extent.width + 32, geometry.render_extent.height + 32}));
  EXPECT_FALSE(CoversFullEditSpace(padded.geometry));

  float max_err = 0.0f;
  for (std::uint32_t y = 0; y < geometry.render_extent.height; y += 5) {
    for (std::uint32_t x = 0; x < geometry.render_extent.width; x += 7) {
      const auto before = TransformPoint(geometry.render_to_reference, PixelCenter(x, y));
      const auto after =
          TransformPoint(padded.geometry.render_to_reference, PixelCenter(x + 16, y + 16));
      max_err = std::max({max_err, std::fabs(before.x - after.x), std::fabs(before.y - after.y)});
    }
  }
  EXPECT_LT(max_err, 1.0e-3f);
}

TEST(GpuDagGeometry, PaddedRegionStopsAtTheEdgesOfEditSpace) {
  ViewRequest view;
  // Columns 10 to 41 and rows 0 to 23 of a 64 x 48 frame at its own pixel size.
  view.visible_rect_in_edit_space = NormalizedRect{10.0f / 64.0f, 0.0f, 0.5f, 0.5f};
  view.viewport_extent            = Extent2D{32, 24};
  const auto geometry = ResolveSimple(MakeSourceGeometry({64, 48}, {64, 48}), {}, view, {}, {});
  ASSERT_EQ(geometry.render_extent, (Extent2D{32, 24}));

  const auto padded = PadRenderGeometry(geometry, 16, {});
  // 10 columns on the left, 16 on the right, none above, 16 below.
  EXPECT_EQ(padded.output_region.x, 10);
  EXPECT_EQ(padded.output_region.y, 0);
  EXPECT_EQ(padded.geometry.render_extent, (Extent2D{32 + 10 + 16, 24 + 16}));
  const auto origin = TransformPoint(padded.geometry.render_to_reference, PixelCenter(0, 0));
  EXPECT_NEAR(origin.x, 0.5f, kPxEps);
  EXPECT_NEAR(origin.y, 0.5f, kPxEps);
  EXPECT_EQ(padded.geometry.required_reference_region.x, 0);
  EXPECT_EQ(padded.geometry.required_reference_region.width, 58);

  // A full frame has no room: the geometry is unchanged.
  const auto full = ResolveSimple(MakeSourceGeometry({64, 48}, {64, 48}));
  const auto same = PadRenderGeometry(full, 16, {});
  EXPECT_EQ(same.geometry.render_extent, full.render_extent);
  EXPECT_EQ(same.output_region.x, 0);
  EXPECT_EQ(same.output_region.width, 64);
  EXPECT_TRUE(CoversFullEditSpace(same.geometry));

  // A margin that reaches every edge covers the whole edit space.
  const auto whole = PadRenderGeometry(geometry, 64, {});
  EXPECT_EQ(whole.geometry.render_extent, (Extent2D{64, 48}));
  EXPECT_TRUE(CoversFullEditSpace(whole.geometry));
}

// #1493: with an alignment the left and top pads move the origin of the render to a multiple of
// the alignment from the edge of EditSpace, where the pyramids of a full render start.
TEST(GpuDagGeometry, PaddedRegionStartsOnTheAlignmentGrid) {
  ViewRequest view;
  // Columns 201 to 250 and rows 147 to 180 of a 512 x 384 frame at its own pixel size.
  view.visible_rect_in_edit_space =
      NormalizedRect{201.0f / 512.0f, 147.0f / 384.0f, 50.0f / 512.0f, 34.0f / 384.0f};
  view.viewport_extent = Extent2D{50, 34};
  const auto geometry = ResolveSimple(MakeSourceGeometry({512, 384}, {512, 384}), {}, view, {}, {});
  ASSERT_EQ(geometry.render_extent, (Extent2D{50, 34}));

  const auto padded = PadRenderGeometry(geometry, 128, {}, 32);
  // Left: 128 + (201 - 128) mod 32 = 137, origin 64; top: 128 + (147 - 128) mod 32 = 147, origin
  // 0 (the edge); right and bottom: the margin.
  EXPECT_EQ(padded.output_region.x, 137);
  EXPECT_EQ(padded.output_region.y, 147);
  EXPECT_EQ(padded.geometry.render_extent, (Extent2D{137 + 50 + 128, 147 + 34 + 128}));
  const auto origin = TransformPoint(padded.geometry.render_to_reference, PixelCenter(0, 0));
  EXPECT_NEAR(origin.x, 64.5f, kPxEps);
  EXPECT_NEAR(origin.y, 0.5f, kPxEps);

  // Alignment 1 pads by the margin only.
  const auto plain = PadRenderGeometry(geometry, 128, {}, 1);
  EXPECT_EQ(plain.output_region.x, 128);
  EXPECT_EQ(plain.output_region.y, 128);
}

}  // namespace alcedo
