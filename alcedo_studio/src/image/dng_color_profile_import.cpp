// Copyright 2026 Yurun Zi
// SPDX-License-Identifier: GPL-3.0-only
// Additional permission under GPLv3 section 7 applies; see the LICENSE file.
#include "image/dng_color_profile_import.hpp"

#include <cmath>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "image/dng_camera_matrix.hpp"

namespace alcedo {
namespace {
auto Find(const ExifData& exif, std::uint16_t tag) -> const ExifEntry* {
  return exif.Find(ExifIfd::Ifd0, tag);
}
/// Value @p index of @p entry at float precision: a rational is the float quotient of its float
/// numerator and denominator (0 when the denominator is 0). Stored profile fingerprints hash
/// values read this way.
auto ReadFloat(const ExifEntry& entry, std::size_t index) -> double {
  if (const auto rational = entry.Rational(index);
      rational.has_value() && (entry.Type() == 5 || entry.Type() == 10)) {
    if (rational->second == 0) return 0.0;
    return static_cast<float>(rational->first) / static_cast<float>(rational->second);
  }
  const auto value = entry.Number(index);
  if (!value.has_value()) throw std::runtime_error("DNG profile: a tag value is not a number");
  return static_cast<float>(*value);
}
template <typename T, std::size_t N>
auto ReadArray(const ExifData& exif, std::uint16_t tag, std::array<T, N>& out) -> bool {
  const auto* entry = Find(exif, tag);
  if (!entry) return false;
  if (entry->Count() != N)
    throw std::runtime_error("DNG profile: invalid array length for tag " + std::to_string(tag));
  for (std::size_t i = 0; i < N; ++i) {
    const double value = ReadFloat(*entry, i);
    if (!std::isfinite(value)) throw std::runtime_error("DNG profile: non-finite array entry");
    if constexpr (std::is_integral_v<T>) {
      if (value < 0 || value > std::numeric_limits<T>::max() || value != std::floor(value)) {
        throw std::runtime_error("DNG profile: invalid integer array entry");
      }
    }
    out[i] = static_cast<T>(value);
  }
  return true;
}
/// Text of an ASCII or BYTE tag (DNG permits both for the names and signatures), up to the first
/// NUL.
auto ReadText(const ExifData& exif, std::uint16_t tag) -> std::string {
  const auto* entry = Find(exif, tag);
  return entry ? entry->Text() : std::string{};
}
/// A 3x3 matrix tag with nine finite entries; any other value counts as absent.
auto ReadMatrixIfValid(const ExifData& exif, std::uint16_t tag, std::array<double, 9>& out)
    -> bool {
  const auto* entry = Find(exif, tag);
  if (!entry || entry->Count() != out.size()) return false;
  std::array<double, 9> matrix{};
  for (std::size_t i = 0; i < matrix.size(); ++i) {
    if (!entry->Number(i).has_value()) return false;
    matrix[i] = ReadFloat(*entry, i);
    if (!std::isfinite(matrix[i])) return false;
  }
  out = matrix;
  return true;
}
/// CameraCalibration tags as the file stores them. Malformed matrices count as absent, as in the
/// Adobe DNG SDK, so a source whose signature never matches still imports.
auto ReadSourceCalibration(const ExifData& exif) -> DngSourceCalibration {
  DngSourceCalibration calibration;
  calibration.signature = ReadText(exif, 50931);
  const bool first      = ReadMatrixIfValid(exif, 50723, calibration.camera_calibration_1);
  const bool second     = ReadMatrixIfValid(exif, 50724, calibration.camera_calibration_2);
  if (first && !second) calibration.camera_calibration_2 = calibration.camera_calibration_1;
  if (second && !first) calibration.camera_calibration_1 = calibration.camera_calibration_2;
  return calibration;
}
auto ReadScalar(const ExifData& exif, std::uint16_t tag, double absent) -> double {
  const auto* entry = Find(exif, tag);
  if (!entry) return absent;
  if (entry->Count() != 1)
    throw std::runtime_error("DNG profile: invalid scalar tag " + std::to_string(tag));
  return ReadFloat(*entry, 0);
}
auto ReadMap(const ExifData& exif, std::uint16_t dims_tag, std::uint16_t data_tag,
             std::uint16_t encoding_tag) -> DngHueSatMap {
  DngHueSatMap map;
  const auto*  data_entry = Find(exif, data_tag);
  if (!data_entry) return map;
  const auto* dimensions = Find(exif, dims_tag);
  if (dimensions && dimensions->Count() == 2) {
    std::array<std::uint32_t, 2> hs;
    ReadArray(exif, dims_tag, hs);
    map.divisions = {hs[0], hs[1], 1};
  } else if (!ReadArray(exif, dims_tag, map.divisions)) {
    throw std::runtime_error("DNG profile: table dimensions are missing");
  }
  const double encoding = ReadScalar(exif, encoding_tag, 0);
  if (encoding != 0 && encoding != 1)
    throw std::runtime_error("DNG profile: unsupported table encoding");
  if (data_entry->Count() > kMaxDngTableFloats) {
    throw std::runtime_error("DNG profile: table dimensions disagree with data count");
  }
  std::vector<float> data(data_entry->Count());
  for (std::size_t i = 0; i < data.size(); ++i) {
    data[i] = static_cast<float>(ReadFloat(*data_entry, i));
  }
  return MakeDngHueSatMap(map.divisions, static_cast<std::uint32_t>(encoding), data);
}
}  // namespace

auto MakeDngHueSatMap(const std::array<std::uint32_t, 3>& divisions, std::uint32_t encoding,
                      std::span<const float> data) -> DngHueSatMap {
  if (encoding > 1) throw std::runtime_error("DNG profile: unsupported table encoding");
  const auto [h, s, v] = divisions;
  if (h == 0 || s < 2 || v == 0 || h > 360 || s > 256 || v > 256) {
    throw std::runtime_error("DNG profile: invalid table dimensions");
  }
  const std::uint64_t count = static_cast<std::uint64_t>(h) * s * v * 3;
  const bool omit_zero_saturation = data.size() == static_cast<std::uint64_t>(h) * (s - 1) * v * 3;
  if (count > kMaxDngTableFloats || (!omit_zero_saturation && count != data.size())) {
    throw std::runtime_error("DNG profile: table dimensions disagree with data count");
  }
  DngHueSatMap map;
  map.divisions = divisions;
  map.encoding  = encoding;
  map.entries.resize(static_cast<std::size_t>(count));
  std::size_t input_index = 0;
  for (std::size_t slice = 0; slice < static_cast<std::size_t>(h) * v; ++slice) {
    const auto offset = slice * s * 3;
    for (unsigned saturation = omit_zero_saturation ? 1 : 0; saturation < s; ++saturation) {
      for (unsigned channel = 0; channel < 3; ++channel) {
        map.entries[offset + saturation * 3 + channel] = data[input_index++];
      }
    }
    // DNG permits omitting the neutral row; extrapolate hue/saturation from the first row.
    if (omit_zero_saturation) {
      map.entries[offset]     = map.entries[offset + 3];
      map.entries[offset + 1] = map.entries[offset + 4];
      map.entries[offset + 2] = 1;
    } else if (map.entries[offset + 2] != 1) {
      throw std::runtime_error("DNG profile: neutral table entries must preserve value");
    }
  }
  map.Validate();
  return map;
}

auto ReadDngColorProfile(const ExifData& exif) -> DngColorProfilePtr {
  DngColorProfile profile;
  if ((Find(exif, 50937) && !Find(exif, 50938)) || (Find(exif, 50981) && !Find(exif, 50982))) {
    throw std::runtime_error("DNG profile: table data is missing");
  }
  profile.name = ReadText(exif, 50936);
  ReadArray(exif, 50727, profile.analog_balance);
  if (CameraCalibrationSignaturesMatch(ReadText(exif, 50931), ReadText(exif, 50932))) {
    const bool first  = ReadArray(exif, 50723, profile.camera_calibration_1);
    const bool second = ReadArray(exif, 50724, profile.camera_calibration_2);
    if (first && !second) profile.camera_calibration_2 = profile.camera_calibration_1;
    if (second && !first) profile.camera_calibration_1 = profile.camera_calibration_2;
  }
  profile.hue_sat_map_1            = ReadMap(exif, 50937, 50938, 51107);
  profile.hue_sat_map_2            = ReadMap(exif, 50937, 50939, 51107);
  profile.look_table               = ReadMap(exif, 50981, 50982, 51108);
  profile.baseline_exposure        = ReadScalar(exif, 50730, 0);
  profile.baseline_exposure_offset = ReadScalar(exif, 51109, 0);
  profile.source_calibration       = ReadSourceCalibration(exif);
  return MakeDngColorProfile(std::move(profile));
}
}  // namespace alcedo
