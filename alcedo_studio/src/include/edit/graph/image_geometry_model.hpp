//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "edit/geometry/frame_orientation.hpp"
#include "edit/geometry/render_request.hpp"
#include "edit/geometry/types.hpp"
#include "json.hpp"

namespace alcedo {

/**
 * @brief Width and height of a crop aspect ratio in stored axes. Only the quotient is meaningful.
 */
struct CropAspectRatio {
  float width  = 1.0f;
  float height = 1.0f;

  friend auto operator==(const CropAspectRatio&, const CropAspectRatio&) -> bool = default;
};

/**
 * @brief Focused document geometry update. Omitted fields retain current values.
 */
struct ImageGeometryUpdate {
  std::optional<NormalizedRect>  crop_rect;
  std::optional<float>           rotation_degrees;
  std::optional<std::string>     aspect_preset;
  std::optional<CropAspectRatio> aspect_ratio;
  std::optional<FrameOrientation> orientation;
  // Present on versioned editor writes and history values, outside stored geometry JSON.
  std::optional<std::uint32_t>    document_format_version;
  std::optional<double>          horizontal;
  std::optional<double>          vertical;
  std::optional<double>          aspect;
  std::optional<double>          scale;
  std::optional<double>          offset_x;
  std::optional<double>          offset_y;
  std::optional<bool>            constrain_crop;
};

/// The image-geometry fields that a single reset operation restores.
enum class GeometryResetScope : std::uint8_t { Transform, CropAndRotate, All };

/**
 * @brief Document-level crop, straightening, and manual transforms in source reference axes.
 *
 * The output is the crop frame: an axis-aligned rectangle of `w * W` by `h * H` source pixels
 * centered at `(x + w / 2, y + h / 2)`, through which the source is seen rotated by
 * @ref RotationDegrees about that center. Renders constrain the frame with
 * ClampCropToRotatedSource so no corner leaves the source. @ref AspectPreset and
 * @ref AspectRatio record the Geometry panel's aspect constraint so it is restored with the
 * document; they do not change the render.
 *
 * Viewport ROI and dynamic resolution are render-request data and are not stored.
 */
class ImageGeometryModel {
 public:
  static constexpr const char* kFreeAspectPreset = "free";
  static constexpr const char* kOriginalAspectPreset = "original";

  ImageGeometryModel() = default;

  [[nodiscard]] auto CropRect() const -> NormalizedRect { return render_params_.crop_rect; }
  [[nodiscard]] auto RotationDegrees() const -> float { return render_params_.rotation_degrees; }
  [[nodiscard]] auto AspectPreset() const -> const std::string& { return aspect_preset_; }
  [[nodiscard]] auto AspectRatio() const -> CropAspectRatio { return aspect_ratio_; }
  [[nodiscard]] auto Orientation() const -> FrameOrientation { return render_params_.orientation; }
  [[nodiscard]] auto RenderParams() const -> const ImageGeometryParams& { return render_params_; }
  /// True if the stored transform fields require the manual-transform document revision.
  [[nodiscard]] auto HasManualTransformSettings() const -> bool;

  void               SetCropRect(NormalizedRect rect) { render_params_.crop_rect = rect; }
  void SetRotationDegrees(float degrees) { render_params_.rotation_degrees = degrees; }

  /// Turn the framed image in displayed axes without changing crop or straightening.
  void               RotateImageQuarterTurn(QuarterTurnDirection direction, Extent2D source) {
    if (source.Empty()) {
      throw std::invalid_argument("Image rotation requires source dimensions");
    }
    render_params_.orientation = TurnFrameOrientation(Orientation(), direction);
  }

  /// Mirror the framed image in displayed axes. Reject a missing source extent or invalid axis
  /// before changing the orientation. Preserve the stored crop and straightening.
  void FlipImage(ImageFlipAxis axis, Extent2D source) {
    if (source.Empty()) {
      throw std::invalid_argument("Image flip requires source dimensions");
    }
    render_params_.orientation = FlipFrameOrientation(Orientation(), axis);
  }

  /// Reset all Crop and Rotate fields together. Other document settings remain intact.
  void ResetCropRotate() {
    ApplyUpdate(
        {NormalizedRect{}, 0.0f, kFreeAspectPreset, CropAspectRatio{}, FrameOrientation::Identity});
  }

  /**
   * @brief Restore accepted geometry, such as history values, without refitting the stored crop.
   * @throws std::exception if a manual transform value is invalid. No state changes on failure.
   */
  void ApplyUpdate(const ImageGeometryUpdate& update);

  /// Validate a live change against the source and store the accepted crop with it.
  /// The source extent is required for a transform change or a crop with active transforms.
  /// During a transform drag, @p requested_crop is the framing at the start of the edit.
  /// Throws on invalid geometry before changing any field.
  void ApplyResolvedUpdate(const ImageGeometryUpdate& update, Extent2D source,
                           std::optional<NormalizedRect> requested_crop = std::nullopt);

  /// Restore the selected fields and resolve any required crop adjustment before publication.
  /// Requires the source extent. Throws on invalid geometry without changing the Model.
  void Reset(GeometryResetScope scope, Extent2D source);

  /// Encode only the fields introduced by the requested document revision.
  [[nodiscard]] auto ToJson(bool include_orientation = true,
                            bool include_manual_transforms = true) const -> nlohmann::json;

  /// Read stored geometry, with identity defaults for missing transform and aspect fields.
  static auto        FromJson(const nlohmann::json& json, bool allow_manual_transforms = true)
      -> ImageGeometryModel;

 private:
  /// Compose the render input for validation without changing the live Model.
  [[nodiscard]] auto RenderParamsForUpdate(const ImageGeometryUpdate& update) const
      -> ImageGeometryParams;
  void StoreUpdate(const ImageGeometryUpdate& update, const ImageGeometryParams& accepted);

  /// Verify the stored frame and ratio. Source coverage is checked when the frame is resolved.
  static void ValidateOriginalCrop(NormalizedRect rect, CropAspectRatio ratio) {
    const auto center_x = rect.x + 0.5f * rect.w;
    const auto center_y = rect.y + 0.5f * rect.h;
    if (!(rect.w >= kGeometryMinNormalizedSize && rect.w <= 1.0f &&
          rect.h >= kGeometryMinNormalizedSize && rect.h <= 1.0f && center_x >= 0.0f &&
          center_x <= 1.0f && center_y >= 0.0f && center_y <= 1.0f && std::isfinite(ratio.width) &&
          ratio.width > 0.0f && std::isfinite(ratio.height) && ratio.height > 0.0f)) {
      throw std::invalid_argument("Invalid Original crop frame or aspect ratio");
    }
  }

  ImageGeometryParams render_params_{};
  std::string     aspect_preset_    = kFreeAspectPreset;
  CropAspectRatio aspect_ratio_{};
};

}  // namespace alcedo
