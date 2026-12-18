//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/mask_thumbnail_evaluate.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>

#include "edit/geometry/render_geometry_resolver.hpp"
#include "edit/geometry/render_request.hpp"
#include "edit/geometry/source_geometry.hpp"
#include "edit/geometry/types.hpp"
#include "edit/mask/linear_gradient_mask_geometry.hpp"
#include "edit/mask/radial_mask_geometry.hpp"

namespace altraw {
namespace {

[[nodiscard]] auto QuantizeToR8(float coverage) -> std::uint8_t {
  return static_cast<std::uint8_t>(std::clamp(coverage * 255.0f + 0.5f, 0.0f, 255.0f));
}

[[nodiscard]] auto ApplyInvertOpacity(float coverage, bool invert, float opacity) -> std::uint8_t {
  if (invert) {
    coverage = 1.0f - coverage;
  }
  return QuantizeToR8(std::clamp(coverage * opacity, 0.0f, 1.0f));
}

[[nodiscard]] auto RadialCoverage(const RadialMaskParams& radial, float nx, float ny, float aspect)
    -> float {
  return RadialSourceCoverageAt(radial.center_x, radial.center_y, radial.major_radius,
                                radial.minor_radius, radial.rotation, radial.inner_feather,
                                radial.outer_feather, aspect, Vector2{nx, ny});
}

[[nodiscard]] auto LinearCoverage(const LinearGradientMaskParams& linear, float nx, float ny,
                                  float aspect) -> float {
  return LinearGradientSourceCoverageAt(
      linear.origin_x, linear.origin_y, linear.normal_x, linear.normal_y,
      linear.transition_distance, linear.start_value, linear.end_value, aspect, Vector2{nx, ny});
}

[[nodiscard]] auto LayerCoverage(const MaskThumbnailLayer& layer, float nx, float ny, float aspect)
    -> float {
  if (layer.kind == MaskSourceKind::Radial) {
    return RadialCoverage(std::get<RadialMaskParams>(layer.params), nx, ny, aspect);
  }
  if (layer.kind == MaskSourceKind::LinearGradient) {
    return LinearCoverage(std::get<LinearGradientMaskParams>(layer.params), nx, ny, aspect);
  }
  throw std::runtime_error(
      "RenderMaskThumbnail: Mask thumbnail layers support Radial and Linear "
      "Gradient only");
}

}  // namespace

auto RenderMaskThumbnail(const MaskThumbnailSpec& spec) -> QImage {
  if (spec.geometry.full_reference.Empty()) {
    throw std::runtime_error("Mask thumbnail render requires a nonempty full reference");
  }
  ImageGeometryParams image;
  image.crop_rect        = spec.geometry.crop_rect;
  image.rotation_degrees = spec.geometry.rotation_degrees;
  ResolutionRequest resolution;
  resolution.render_scale = 1.0f;
  resolution.max_edge     = kMaskThumbnailSize;
  resolution.quality      = RenderQuality::Preview;
  const auto geometry     = ResolveRenderGeometry(
      MakeSourceGeometry(spec.geometry.full_reference, spec.geometry.full_reference), image,
      ViewRequest{}, resolution, SamplingFootprint{});
  if (geometry.render_extent.Empty() ||
      geometry.render_extent.width > kMaskThumbnailSize ||
      geometry.render_extent.height > kMaskThumbnailSize) {
    throw std::runtime_error("Mask thumbnail render extent is invalid");
  }

  QImage image_out(static_cast<int>(kMaskThumbnailSize), static_cast<int>(kMaskThumbnailSize),
                   QImage::Format_Grayscale8);
  if (image_out.isNull()) {
    throw std::runtime_error("Mask thumbnail image allocation failed");
  }
  image_out.fill(0);

  const auto content_w = static_cast<int>(geometry.render_extent.width);
  const auto content_h = static_cast<int>(geometry.render_extent.height);
  const int  origin_x  = (static_cast<int>(kMaskThumbnailSize) - content_w) / 2;
  const int  origin_y  = (static_cast<int>(kMaskThumbnailSize) - content_h) / 2;
  const float full_w   = static_cast<float>(spec.geometry.full_reference.width);
  const float full_h   = static_cast<float>(spec.geometry.full_reference.height);
  const float aspect    = RadialReferenceAspect(spec.geometry.full_reference);

  for (int y = 0; y < content_h; ++y) {
    auto* row = image_out.scanLine(origin_y + y);
    for (int x = 0; x < content_w; ++x) {
      const Vector2 render_center{static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f};
      const Vector2 reference = TransformPoint(geometry.render_to_reference, render_center);
      if (reference.x < 0.0f || reference.y < 0.0f || reference.x >= full_w ||
          reference.y >= full_h) {
        continue;
      }
      const float nx = reference.x / full_w;
      const float ny = reference.y / full_h;
      std::uint8_t mix = 0;
      if (spec.kind == MaskThumbnailKind::Single) {
        if (spec.layers.size() != 1) {
          throw std::runtime_error("single Mask thumbnail spec must hold one layer");
        }
        const auto& layer = spec.layers.front();
        if (layer.enabled) {
          mix =
              ApplyInvertOpacity(LayerCoverage(layer, nx, ny, aspect), layer.invert, layer.opacity);
        }
      } else {
        for (const auto& layer : spec.layers) {
          if (!layer.enabled) {
            continue;
          }
          mix = std::max(mix, ApplyInvertOpacity(LayerCoverage(layer, nx, ny, aspect), layer.invert,
                                                 layer.opacity));
        }
      }
      row[origin_x + x] = mix;
    }
  }
  return image_out;
}

}  // namespace altraw
