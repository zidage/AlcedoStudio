//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "dng_color_metadata.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <string>
#include <utility>

#include "camera_name_match.hpp"
#include "image/dng_camera_matrix.hpp"
#include "image/dng_color_profile_import.hpp"
#include "metadata_values.hpp"
#include "read_only_file_mapping.hpp"

namespace alcedo::metadata_detail {
namespace {
// IFD0 tags of a DNG file.
constexpr uint16_t kMakeTag                   = 0x010F;
constexpr uint16_t kModelTag                  = 0x0110;
constexpr uint16_t kUniqueCameraModelTag      = 0xC614;
constexpr uint16_t kColorMatrix1Tag           = 0xC621;
constexpr uint16_t kColorMatrix2Tag           = 0xC622;
constexpr uint16_t kAsShotNeutralTag          = 0xC628;
constexpr uint16_t kCalibrationIlluminant1Tag = 0xC65A;
constexpr uint16_t kCalibrationIlluminant2Tag = 0xC65B;
constexpr uint16_t kForwardMatrix1Tag         = 0xC714;
constexpr uint16_t kForwardMatrix2Tag         = 0xC715;

auto               ReadExifStringTag(const ExifData& exif_data, uint16_t tag) -> std::string {
  const ExifEntry* entry = exif_data.Find(ExifIfd::Ifd0, tag);
  if (entry == nullptr) {
    return {};
  }
  return TrimAscii(entry->Text());
}

/// The first @p count values of the IFD0 tag @p tag. False when the tag is absent, has fewer
/// values, or a value is not a finite number.
auto ReadExifNumericArrayTag(const ExifData& exif_data, uint16_t tag, const int count,
                             double* values_out) -> bool {
  if (!values_out || count <= 0) {
    return false;
  }
  const ExifEntry* entry = exif_data.Find(ExifIfd::Ifd0, tag);
  if (entry == nullptr || entry->Count() < static_cast<uint32_t>(count)) {
    return false;
  }
  for (int i = 0; i < count; ++i) {
    const auto value = entry->Number(static_cast<std::size_t>(i));
    if (!value.has_value() || !std::isfinite(*value)) {
      return false;
    }
    values_out[i] = *value;
  }
  return true;
}

auto ReadExifUnsignedIntTag(const ExifData& exif_data, uint16_t tag, uint32_t& out_value) -> bool {
  const ExifEntry* entry = exif_data.Find(ExifIfd::Ifd0, tag);
  if (entry == nullptr) {
    return false;
  }
  const auto value = entry->Integer();
  if (!value.has_value() || *value < 0) {
    return false;
  }
  out_value = static_cast<uint32_t>(*value);
  return true;
}

auto ShouldPreferUniqueCameraModel(const std::string& current_model, const std::string& exif_model,
                                   const std::string& unique_camera_model) -> bool {
  if (unique_camera_model.empty()) {
    return false;
  }

  if (!HasMeaningfulCameraModelToken(current_model)) {
    return true;
  }

  const std::string current_compact = CompactCameraName(current_model);
  const std::string exif_compact    = CompactCameraName(exif_model);
  const std::string unique_compact  = CompactCameraName(unique_camera_model);

  if (current_compact.empty() || exif_compact.empty() || unique_compact.empty()) {
    return false;
  }

  const bool current_matches_exif = current_model == exif_model || current_compact == exif_compact;
  if (!current_matches_exif) {
    return false;
  }

  return unique_compact.find(exif_compact) != std::string::npos ||
         exif_compact.find(unique_compact) != std::string::npos;
}
}  // namespace

auto ExtractDngGeometryMetadataFromFile(const std::filesystem::path& path)
    -> std::optional<dng::Metadata> {
  const ReadOnlyFileMapping mapping(path);
  if (mapping.Bytes().empty()) {
    return std::nullopt;
  }
  return dng::ExtractMetadata(mapping.Bytes());
}

auto ReadDngFileMetadata(const std::filesystem::path& path) -> FileMetadata {
  auto metadata = ReadFileMetadataFromFile(path);
  if (!metadata.has_value()) {
    throw FileMetadataError("the file '" + path.string() + "' is not a TIFF-based DNG file");
  }
  return std::move(*metadata);
}

void PopulateDngColorMetadataFromExif(const ExifData& exif_data, RawRuntimeColorContext& ctx) {
  const std::string exif_make           = ReadExifStringTag(exif_data, kMakeTag);
  const std::string exif_model          = ReadExifStringTag(exif_data, kModelTag);
  const std::string unique_camera_model = ReadExifStringTag(exif_data, kUniqueCameraModelTag);

  if (ctx.camera_make_.empty() && !exif_make.empty()) {
    ctx.camera_make_ = exif_make;
  }
  if (ShouldPreferUniqueCameraModel(ctx.camera_model_, exif_model, unique_camera_model)) {
    ctx.camera_model_ = unique_camera_model;
  } else if (ctx.camera_model_.empty() && !exif_model.empty()) {
    ctx.camera_model_ = exif_model;
  }

  double     cm1[9]  = {};
  double     cm2[9]  = {};
  const bool has_cm1 = ReadExifNumericArrayTag(exif_data, kColorMatrix1Tag, 9, cm1);
  const bool has_cm2 = ReadExifNumericArrayTag(exif_data, kColorMatrix2Tag, 9, cm2);
  if (!has_cm1 && !has_cm2) {
    return;
  }

  if (!has_cm1 && has_cm2) {
    std::memcpy(cm1, cm2, sizeof(cm1));
  } else if (has_cm1 && !has_cm2) {
    std::memcpy(cm2, cm1, sizeof(cm2));
  }

  std::memcpy(ctx.color_matrix_1_, cm1, sizeof(ctx.color_matrix_1_));
  std::memcpy(ctx.color_matrix_2_, cm2, sizeof(ctx.color_matrix_2_));
  ctx.color_matrices_valid_ = true;

  ctx.dng_profile_          = ReadDngColorProfile(exif_data);

  double     fm1[9]         = {};
  double     fm2[9]         = {};
  const bool has_fm1        = ReadExifNumericArrayTag(exif_data, kForwardMatrix1Tag, 9, fm1);
  const bool has_fm2        = ReadExifNumericArrayTag(exif_data, kForwardMatrix2Tag, 9, fm2);
  if (has_fm1 || has_fm2) {
    if (!has_fm1 && has_fm2) {
      std::memcpy(fm1, fm2, sizeof(fm1));
    } else if (has_fm1 && !has_fm2) {
      std::memcpy(fm2, fm1, sizeof(fm2));
    }

    std::memcpy(ctx.forward_matrix_1_, fm1, sizeof(ctx.forward_matrix_1_));
    std::memcpy(ctx.forward_matrix_2_, fm2, sizeof(ctx.forward_matrix_2_));
    ctx.forward_matrices_valid_ = true;
  }

  double as_shot_neutral[3] = {};
  if (ReadExifNumericArrayTag(exif_data, kAsShotNeutralTag, 3, as_shot_neutral)) {
    std::memcpy(ctx.as_shot_neutral_, as_shot_neutral, sizeof(ctx.as_shot_neutral_));
    ctx.as_shot_neutral_valid_ =
        std::all_of(std::begin(ctx.as_shot_neutral_), std::end(ctx.as_shot_neutral_),
                    [](const double value) { return std::isfinite(value) && value > 0.0; });
  }

  uint32_t   illuminant1 = 0;
  uint32_t   illuminant2 = 0;
  const bool has_illuminant1 =
      ReadExifUnsignedIntTag(exif_data, kCalibrationIlluminant1Tag, illuminant1);
  const bool has_illuminant2 =
      ReadExifUnsignedIntTag(exif_data, kCalibrationIlluminant2Tag, illuminant2);
  if (has_illuminant1 || has_illuminant2) {
    const double cct1 = has_illuminant1 ? CalibrationIlluminantToCct(illuminant1)
                                        : std::numeric_limits<double>::quiet_NaN();
    const double cct2 = has_illuminant2 ? CalibrationIlluminantToCct(illuminant2)
                                        : std::numeric_limits<double>::quiet_NaN();
    if (std::isfinite(cct1)) {
      ctx.color_matrix_1_cct_ = cct1;
    }
    if (std::isfinite(cct2)) {
      ctx.color_matrix_2_cct_ = cct2;
    }
    ctx.calibration_illuminants_valid_ =
        std::isfinite(ctx.color_matrix_1_cct_) && std::isfinite(ctx.color_matrix_2_cct_) &&
        ctx.color_matrix_1_cct_ > 0.0 && ctx.color_matrix_2_cct_ > 0.0;
  }
}

}  // namespace alcedo::metadata_detail
