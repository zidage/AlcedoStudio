//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

/// @file comparison_presentation_image_test.cpp
/// @brief 8-bit SDR conversion and source-space placement of rendered images
///        (ConvertRenderedImageForComparison, ComparisonPlacementFromGeometry), which the browser
///        previews and the `render.preview` automation command use.

#include "ui/alcedo_main/album_backend/comparison_presentation_image.hpp"

#include <gtest/gtest.h>

#include <QColor>
#include <QImage>
#include <QSize>
#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <opencv2/core.hpp>
#include <stdexcept>
#include <string>
#include <utility>

#include "edit/geometry/render_geometry_resolver.hpp"
#include "edit/geometry/source_geometry.hpp"
#include "edit/operators/utils/color_utils.hpp"
#include "edit/runtime/rendered_pipeline_image.hpp"
#include "image/image_buffer.hpp"
#include "ui/edit_viewer/mask_edit_geometry.hpp"

namespace alcedo::ui::test {
namespace {

constexpr Extent2D kSource{40, 30};

/// Real renderer geometry of a full-source render of @p source.
auto ResolveGeometry(Extent2D source) -> ResolvedRenderGeometry {
  return ResolveRenderGeometry(MakeSourceGeometry(source, source), ImageGeometryParams{},
                               ViewRequest{}, ResolutionRequest{}, SamplingFootprint{});
}

auto FilledPixelsFor(const ResolvedRenderGeometry& geometry, cv::Scalar rgba) -> cv::Mat {
  return cv::Mat(static_cast<int>(geometry.render_extent.height),
                 static_cast<int>(geometry.render_extent.width), CV_32FC4, rgba);
}

auto MakeRenderedImage(cv::Mat pixels, const ResolvedRenderGeometry& geometry,
                       ViewerDisplayConfig display = {}) -> RenderedPipelineImage {
  RenderedPipelineImage rendered;
  rendered.pixels   = std::make_shared<ImageBuffer>(std::move(pixels));
  rendered.geometry = geometry;
  rendered.display  = display;
  return rendered;
}

auto MakeFilledRenderedImage(const ResolvedRenderGeometry& geometry, cv::Scalar rgba)
    -> RenderedPipelineImage {
  return MakeRenderedImage(FilledPixelsFor(geometry, rgba), geometry);
}

auto PixelRgba(const QImage& image, int x, int y) -> std::array<int, 4> {
  const QRgb value = image.pixel(x, y);
  return {qRed(value), qGreen(value), qBlue(value), qAlpha(value)};
}

void ExpectInvalid(const RenderedPipelineImage& rendered, const std::string& expected_reason) {
  try {
    (void)ConvertRenderedImageForComparison(rendered);
    ADD_FAILURE() << "conversion accepted an image that should fail: " << expected_reason;
  } catch (const std::invalid_argument& error) {
    EXPECT_NE(std::string(error.what()).find(expected_reason), std::string::npos)
        << "actual reason: " << error.what();
  }
}

}  // namespace

TEST(ComparisonPresentationImageTest, SdrConversionMatchesRoundedClampedRgbaValues) {
  const auto geometry = ResolveGeometry(Extent2D{3, 2});
  ASSERT_EQ(geometry.render_extent, (Extent2D{3, 2}));

  cv::Mat pixels(2, 3, CV_32FC4);
  // Distinct values per channel show the channel order. Values outside [0, 1] clamp; fractions
  // round to the nearest 8-bit value: 0.61 * 255 = 155.55 -> 156, 0.0039 * 255 = 0.99 -> 1.
  pixels.at<cv::Vec4f>(0, 0) = {1.0f, 0.0f, 0.2f, 1.0f};
  pixels.at<cv::Vec4f>(0, 1) = {0.4f, 0.61f, 0.0039f, 0.8f};
  pixels.at<cv::Vec4f>(0, 2) = {1.5f, -0.2f, 2.0f, 0.0f};
  pixels.at<cv::Vec4f>(1, 0) = {0.0f, 1.0f, 0.0f, 1.0f};
  pixels.at<cv::Vec4f>(1, 1) = {0.0f, 0.0f, 1.0f, 1.0f};
  pixels.at<cv::Vec4f>(1, 2) = {0.996f, 0.502f, 0.251f, 0.749f};

  auto        rendered     = MakeRenderedImage(pixels.clone(), geometry);
  const auto* source_bytes = rendered.pixels->GetCPUData().data;
  auto        converted    = ConvertRenderedImageForComparison(rendered);

  // The float output can be released; the 8-bit image owns its own pixels.
  rendered.pixels.reset();

  ASSERT_EQ(converted.image.format(), QImage::Format_RGBA8888);
  ASSERT_EQ(converted.image.size(), QSize(3, 2));
  EXPECT_NE(static_cast<const void*>(converted.image.constBits()),
            static_cast<const void*>(source_bytes));
  EXPECT_EQ(PixelRgba(converted.image, 0, 0), (std::array<int, 4>{255, 0, 51, 255}));
  EXPECT_EQ(PixelRgba(converted.image, 1, 0), (std::array<int, 4>{102, 156, 1, 204}));
  EXPECT_EQ(PixelRgba(converted.image, 2, 0), (std::array<int, 4>{255, 0, 255, 0}));
  EXPECT_EQ(PixelRgba(converted.image, 0, 1), (std::array<int, 4>{0, 255, 0, 255}));
  EXPECT_EQ(PixelRgba(converted.image, 1, 1), (std::array<int, 4>{0, 0, 255, 255}));
  EXPECT_EQ(PixelRgba(converted.image, 2, 1), (std::array<int, 4>{254, 128, 64, 191}));

  // The raw RGBA8888 bytes keep R, G, B, A order (QImage::pixel converts for reading).
  const uchar* row0 = converted.image.constScanLine(0);
  EXPECT_EQ(row0[4], 102);
  EXPECT_EQ(row0[5], 156);
  EXPECT_EQ(row0[6], 1);
  EXPECT_EQ(row0[7], 204);

  EXPECT_EQ(converted.placement.reference_extent, geometry.full_reference_extent);
  EXPECT_EQ(converted.placement.render_extent, geometry.render_extent);
}

TEST(ComparisonPresentationImageTest, ConversionRejectsInvalidPixelsGeometryAndHdrOutput) {
  const auto geometry = ResolveGeometry(kSource);

  ExpectInvalid(RenderedPipelineImage{nullptr, geometry, {}}, "no host pixels");

  auto no_cpu = MakeFilledRenderedImage(geometry, cv::Scalar(0.5, 0.5, 0.5, 1.0));
  no_cpu.pixels->cpu_data_valid_ = false;
  ExpectInvalid(no_cpu, "no host pixels");

  ExpectInvalid(MakeRenderedImage(cv::Mat(30, 40, CV_32FC3, cv::Scalar(0.5, 0.5, 0.5)), geometry),
                "not RGBA32F");

  ExpectInvalid(MakeRenderedImage(cv::Mat(30, 39, CV_32FC4, cv::Scalar::all(0.5)), geometry),
                "39x30 pixels, but its render geometry is 40x30");

  auto nan_pixels                    = FilledPixelsFor(geometry, cv::Scalar::all(0.5));
  nan_pixels.at<cv::Vec4f>(7, 11)[1] = std::numeric_limits<float>::quiet_NaN();
  ExpectInvalid(MakeRenderedImage(nan_pixels, geometry), "non-finite");

  auto inf_pixels                   = FilledPixelsFor(geometry, cv::Scalar::all(0.5));
  inf_pixels.at<cv::Vec4f>(0, 0)[3] = std::numeric_limits<float>::infinity();
  ExpectInvalid(MakeRenderedImage(inf_pixels, geometry), "non-finite");

  for (const auto eotf : {ColorUtils::EOTF::ST2084, ColorUtils::EOTF::HLG}) {
    ViewerDisplayConfig hdr;
    hdr.encoding_eotf = eotf;
    ExpectInvalid(MakeRenderedImage(FilledPixelsFor(geometry, cv::Scalar::all(0.5)), geometry, hdr),
                  eotf == ColorUtils::EOTF::ST2084 ? "ST 2084" : "HLG");
  }

  auto singular                = geometry;
  singular.render_to_reference = Matrix3x3::Scale(0.0f, 1.0f);
  ExpectInvalid(MakeFilledRenderedImage(singular, cv::Scalar::all(0.5)), "singular");

  auto empty_reference                  = geometry;
  empty_reference.full_reference_extent = Extent2D{};
  ExpectInvalid(MakeFilledRenderedImage(empty_reference, cv::Scalar::all(0.5)),
                "empty reference extent");
}

TEST(ComparisonPresentationImageTest, PlacementRejectsEmptyOrNonInvertibleGeometry) {
  const auto valid = ResolveGeometry(Extent2D{64, 48});
  EXPECT_NO_THROW((void)ComparisonPlacementFromGeometry(valid));

  auto empty_render          = valid;
  empty_render.render_extent = Extent2D{0, 48};
  EXPECT_THROW((void)ComparisonPlacementFromGeometry(empty_render), std::invalid_argument);

  auto singular                = valid;
  singular.render_to_reference = Matrix3x3::Scale(1.0f, 0.0f);
  EXPECT_THROW((void)ComparisonPlacementFromGeometry(singular), std::invalid_argument);

  auto projective                     = valid;
  projective.render_to_reference.m[6] = 0.01f;
  EXPECT_THROW((void)ComparisonPlacementFromGeometry(projective), std::invalid_argument);

  auto not_finite                     = valid;
  not_finite.render_to_reference.m[2] = std::numeric_limits<float>::infinity();
  EXPECT_THROW((void)ComparisonPlacementFromGeometry(not_finite), std::invalid_argument);
}

TEST(ComparisonPresentationImageTest, OrientedPlacementAndMaskEditingShareTheRenderMapping) {
  constexpr Extent2D        source_extent{5, 3};
  const auto                source = MakeSourceGeometry(source_extent, source_extent);
  const ImageGeometryParams image{.orientation = FrameOrientation::Rotate90Clockwise};
  const auto                preview  = ResolveRenderGeometry(source, image, {}, {}, {});
  const auto                exported = ResolveRenderGeometry(
      source, image, {}, ResolutionRequest{.quality = RenderQuality::Export}, {});
  ASSERT_EQ(preview.render_extent, (Extent2D{3, 5}));
  ASSERT_EQ(exported.render_extent, preview.render_extent);
  EXPECT_EQ(exported.filter, TextureFilter::Bicubic);

  const auto placement = ComparisonPlacementFromGeometry(preview);
  EXPECT_EQ(placement.reference_extent, source_extent);
  EXPECT_EQ(placement.render_extent, preview.render_extent);
  const auto values = placement.ToVariantMap();
  EXPECT_EQ(values.value("renderWidth").toInt(), 3);
  EXPECT_EQ(values.value("renderHeight").toInt(), 5);

  MaskEditViewMapping mapping;
  mapping.widget     = {300, 500, 1.0f};
  mapping.photograph = {3, 5};
  mapping.geometry   = MaskEditGeometry::MakeDocumentPhotographGeometry(source_extent, image);
  ASSERT_TRUE(MaskEditGeometry::IsValid(mapping));
  ASSERT_EQ(mapping.geometry.render_extent, preview.render_extent);

  for (std::uint32_t y = 0; y < 5; ++y) {
    for (std::uint32_t x = 0; x < 3; ++x) {
      SCOPED_TRACE(testing::Message() << "render pixel " << x << "," << y);
      // A clockwise quarter turn shows the left source column at the top of the render.
      const Vector2 render = PixelCenter(x, y);
      const Vector2 reference{render.y, 3.0f - render.x};
      EXPECT_EQ(TransformPoint(preview.render_to_reference, render), reference);
      EXPECT_EQ(TransformPoint(exported.render_to_reference, render), reference);
      const auto placed = placement.render_to_reference.Map({render.x, render.y});
      EXPECT_NEAR(placed.x, reference.x, 1e-5);
      EXPECT_NEAR(placed.y, reference.y, 1e-5);
      const double placed_x = values.value("m11").toDouble() * render.x +
                              values.value("m12").toDouble() * render.y +
                              values.value("dx").toDouble();
      const double placed_y = values.value("m21").toDouble() * render.x +
                              values.value("m22").toDouble() * render.y +
                              values.value("dy").toDouble();
      EXPECT_NEAR(placed_x, reference.x, 1e-5);
      EXPECT_NEAR(placed_y, reference.y, 1e-5);

      const QPointF item(render.x * 100.0, render.y * 100.0);
      const auto    mask_point = MaskEditGeometry::MapItemToReference(mapping, item, false);
      ASSERT_TRUE(mask_point.has_value());
      EXPECT_NEAR(mask_point->reference_pixels.x, reference.x, 1e-5);
      EXPECT_NEAR(mask_point->reference_pixels.y, reference.y, 1e-5);
      const auto mask_item = MaskEditGeometry::MapReferenceToItem(mapping, reference);
      ASSERT_TRUE(mask_item.has_value());
      EXPECT_NEAR(mask_item->x(), item.x(), 1e-3);
      EXPECT_NEAR(mask_item->y(), item.y(), 1e-3);
    }
  }
}

}  // namespace alcedo::ui::test
