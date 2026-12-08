//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "exif_display_mapper.hpp"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>

namespace alcedo::metadata_detail {
namespace {
// IFD0 tags.
constexpr uint16_t kImageWidthTag            = 0x0100;
constexpr uint16_t kImageLengthTag           = 0x0101;
constexpr uint16_t kMakeTag                  = 0x010F;
constexpr uint16_t kModelTag                 = 0x0110;
constexpr uint16_t kDateTimeTag              = 0x0132;
constexpr uint16_t kRatingTag                = 0x4746;
// EXIF tags. ShutterSpeedValue is also a TIFF/EP tag of IFD0.
constexpr uint16_t kExposureTimeTag          = 0x829A;
constexpr uint16_t kFNumberTag               = 0x829D;
constexpr uint16_t kIsoSpeedRatingsTag       = 0x8827;
constexpr uint16_t kIsoSpeedTag              = 0x8833;
constexpr uint16_t kDateTimeOriginalTag      = 0x9003;
constexpr uint16_t kShutterSpeedValueTag     = 0x9201;
constexpr uint16_t kSubjectDistanceTag       = 0x9206;
constexpr uint16_t kFocalLengthTag           = 0x920A;
constexpr uint16_t kPixelXDimensionTag       = 0xA002;
constexpr uint16_t kPixelYDimensionTag       = 0xA003;
constexpr uint16_t kFocalLengthIn35mmFilmTag = 0xA405;
constexpr uint16_t kLensMakeTag              = 0xA433;
constexpr uint16_t kLensModelTag             = 0xA434;

auto ReadRatingValue(int64_t rating) -> int {
  if (rating < ExifDisplayMetaData::kMinRating || rating > ExifDisplayMetaData::kMaxRating) {
    return ExifDisplayMetaData::kMinRating;
  }
  return static_cast<int>(rating);
}

/// Integer of the XMP text @p text; a decimal value is truncated.
auto ParseXmpInteger(const std::string& text) -> std::optional<int64_t> {
  int64_t     value = 0;
  const auto* begin = text.data();
  const auto* end   = text.data() + text.size();
  if (const auto [ptr, error] = std::from_chars(begin, end, value);
      error == std::errc{} && ptr == end) {
    return value;
  }
  char*        parsed_end = nullptr;
  const double number     = std::strtod(text.c_str(), &parsed_end);
  if (parsed_end == text.c_str() || !std::isfinite(number)) {
    return std::nullopt;
  }
  return static_cast<int64_t>(number);
}

auto ReadRatingFromXmp(const FileMetadata& metadata) -> std::optional<int> {
  const XmpProperty* rating = FindXmpProperty(metadata.xmp, kXmpBasicNamespace, "Rating");
  if (rating == nullptr) {
    return std::nullopt;
  }
  const auto value = ParseXmpInteger(rating->value);
  if (!value.has_value()) {
    return std::nullopt;
  }
  return ReadRatingValue(*value);
}

auto ReadRatingFromExif(const ExifData& exif_data) -> std::optional<int> {
  const ExifEntry* entry = exif_data.Find(ExifIfd::Ifd0, kRatingTag);
  if (entry == nullptr) {
    return std::nullopt;
  }
  const auto value = entry->Integer();
  if (!value.has_value()) {
    return std::nullopt;
  }
  return ReadRatingValue(*value);
}

auto Text(const ExifData& exif_data, ExifIfd ifd, uint16_t tag) -> std::optional<std::string> {
  const ExifEntry* entry = exif_data.Find(ifd, tag);
  if (entry == nullptr) {
    return std::nullopt;
  }
  return entry->Text();
}

auto Number(const ExifData& exif_data, ExifIfd ifd, uint16_t tag) -> std::optional<double> {
  const ExifEntry* entry = exif_data.Find(ifd, tag);
  return entry == nullptr ? std::nullopt : entry->Number();
}

auto Rational(const ExifData& exif_data, ExifIfd ifd, uint16_t tag)
    -> std::optional<std::pair<int, int>> {
  const ExifEntry* entry = exif_data.Find(ifd, tag);
  if (entry == nullptr) {
    return std::nullopt;
  }
  const auto rational = entry->Rational();
  if (!rational.has_value()) {
    return std::nullopt;
  }
  return std::pair<int, int>{static_cast<int>(rational->first), static_cast<int>(rational->second)};
}

auto Unsigned(const ExifData& exif_data, ExifIfd ifd, uint16_t tag) -> std::optional<uint32_t> {
  const ExifEntry* entry = exif_data.Find(ifd, tag);
  if (entry == nullptr) {
    return std::nullopt;
  }
  const auto value = entry->Integer();
  if (!value.has_value() || *value < 0) {
    return std::nullopt;
  }
  return static_cast<uint32_t>(*value);
}
}  // namespace

void GetDisplayMetadataFromExif(const ExifData& exif_data, ExifDisplayMetaData& display_metadata) {
  if (exif_data.Empty()) {
    return;
  }
  if (auto make = Text(exif_data, ExifIfd::Ifd0, kMakeTag)) {
    display_metadata.make_ = std::move(*make);
  }
  if (auto model = Text(exif_data, ExifIfd::Ifd0, kModelTag)) {
    display_metadata.model_ = std::move(*model);
  }
  if (auto lens = Text(exif_data, ExifIfd::Exif, kLensModelTag)) {
    display_metadata.lens_ = std::move(*lens);
  }
  if (auto lens_make = Text(exif_data, ExifIfd::Exif, kLensMakeTag)) {
    display_metadata.lens_make_ = std::move(*lens_make);
  }
  if (const auto aperture = Number(exif_data, ExifIfd::Exif, kFNumberTag)) {
    display_metadata.aperture_ = static_cast<float>(*aperture);
  }
  if (const auto focal = Number(exif_data, ExifIfd::Exif, kFocalLengthTag)) {
    display_metadata.focal_ = static_cast<float>(*focal);
  }
  if (const auto focal_35mm = Number(exif_data, ExifIfd::Exif, kFocalLengthIn35mmFilmTag)) {
    display_metadata.focal_35mm_ = static_cast<float>(*focal_35mm);
  }
  if (const auto distance = Number(exif_data, ExifIfd::Exif, kSubjectDistanceTag)) {
    display_metadata.focus_distance_m_ = static_cast<float>(*distance);
  }
  if (const auto iso = Unsigned(exif_data, ExifIfd::Exif, kIsoSpeedRatingsTag)) {
    display_metadata.iso_ = *iso;
  } else if (const auto iso_speed = Unsigned(exif_data, ExifIfd::Exif, kIsoSpeedTag)) {
    display_metadata.iso_ = *iso_speed;
  }
  if (const auto exposure = Rational(exif_data, ExifIfd::Exif, kExposureTimeTag)) {
    display_metadata.shutter_speed_ = *exposure;
  } else if (const auto shutter = Rational(exif_data, ExifIfd::Exif, kShutterSpeedValueTag)) {
    display_metadata.shutter_speed_ = *shutter;
  } else if (const auto ifd0_shutter = Rational(exif_data, ExifIfd::Ifd0, kShutterSpeedValueTag)) {
    display_metadata.shutter_speed_ = *ifd0_shutter;
  }
  if (const auto height = Unsigned(exif_data, ExifIfd::Exif, kPixelYDimensionTag)) {
    display_metadata.height_ = *height;
  } else if (const auto length = Unsigned(exif_data, ExifIfd::Ifd0, kImageLengthTag)) {
    display_metadata.height_ = *length;
  }
  if (const auto width = Unsigned(exif_data, ExifIfd::Exif, kPixelXDimensionTag)) {
    display_metadata.width_ = *width;
  } else if (const auto image_width = Unsigned(exif_data, ExifIfd::Ifd0, kImageWidthTag)) {
    display_metadata.width_ = *image_width;
  }
  if (auto original = Text(exif_data, ExifIfd::Exif, kDateTimeOriginalTag)) {
    display_metadata.date_time_str_ = std::move(*original);
  } else if (auto date_time = Text(exif_data, ExifIfd::Ifd0, kDateTimeTag)) {
    display_metadata.date_time_str_ = std::move(*date_time);
  }
  if (display_metadata.date_time_str_.size() >= 10) {
    // "YYYY:MM:DD HH:MM:SS" to "YYYY-MM-DD HH:MM:SS".
    display_metadata.date_time_str_[4] = '-';
    display_metadata.date_time_str_[7] = '-';
  }
}

void PopulateStandardRating(const FileMetadata& metadata, ExifDisplayMetaData& display_metadata) {
  if (const auto xmp_rating = ReadRatingFromXmp(metadata); xmp_rating.has_value()) {
    display_metadata.rating_ = *xmp_rating;
    return;
  }
  if (const auto exif_rating = ReadRatingFromExif(metadata.exif); exif_rating.has_value()) {
    display_metadata.rating_ = *exif_rating;
  }
}

}  // namespace alcedo::metadata_detail
