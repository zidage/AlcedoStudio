//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// EXIF entries with little-endian values, for tests that build ExifData without a file.

#pragma once

#include <bit>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include <utility>
#include <vector>

#include "image/file_metadata.hpp"

namespace alcedo::test_support {

namespace exif_test_detail {
inline void AppendU16(std::vector<uint8_t>& out, uint16_t value) {
  out.push_back(static_cast<uint8_t>(value & 0xFF));
  out.push_back(static_cast<uint8_t>(value >> 8));
}

inline void AppendU32(std::vector<uint8_t>& out, uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    out.push_back(static_cast<uint8_t>((value >> shift) & 0xFF));
  }
}
}  // namespace exif_test_detail

/// ASCII entry @p tag with @p text and its NUL terminator.
inline auto AsciiEntry(uint16_t tag, std::string_view text) -> ExifEntry {
  std::vector<uint8_t> value(text.begin(), text.end());
  value.push_back(0);
  const auto count = static_cast<uint32_t>(value.size());
  return ExifEntry(tag, 2, count, std::move(value), false);
}

/// BYTE entry @p tag with @p text and its NUL terminator.
inline auto ByteTextEntry(uint16_t tag, std::string_view text) -> ExifEntry {
  std::vector<uint8_t> value(text.begin(), text.end());
  value.push_back(0);
  const auto count = static_cast<uint32_t>(value.size());
  return ExifEntry(tag, 1, count, std::move(value), false);
}

/// SHORT entry @p tag with @p values.
inline auto ShortEntry(uint16_t tag, std::initializer_list<uint16_t> values) -> ExifEntry {
  std::vector<uint8_t> value;
  for (const uint16_t item : values) exif_test_detail::AppendU16(value, item);
  return ExifEntry(tag, 3, static_cast<uint32_t>(values.size()), std::move(value), false);
}

/// LONG entry @p tag with @p values.
inline auto LongEntry(uint16_t tag, std::initializer_list<uint32_t> values) -> ExifEntry {
  std::vector<uint8_t> value;
  for (const uint32_t item : values) exif_test_detail::AppendU32(value, item);
  return ExifEntry(tag, 4, static_cast<uint32_t>(values.size()), std::move(value), false);
}

/// RATIONAL entry @p tag with numerator and denominator pairs @p values.
inline auto RationalEntry(uint16_t tag, std::initializer_list<std::pair<uint32_t, uint32_t>> values)
    -> ExifEntry {
  std::vector<uint8_t> value;
  for (const auto& [numerator, denominator] : values) {
    exif_test_detail::AppendU32(value, numerator);
    exif_test_detail::AppendU32(value, denominator);
  }
  return ExifEntry(tag, 5, static_cast<uint32_t>(values.size()), std::move(value), false);
}

/// SRATIONAL entry @p tag with numerator and denominator pairs @p values.
inline auto SRationalEntry(uint16_t tag, std::initializer_list<std::pair<int32_t, int32_t>> values)
    -> ExifEntry {
  std::vector<uint8_t> value;
  for (const auto& [numerator, denominator] : values) {
    exif_test_detail::AppendU32(value, static_cast<uint32_t>(numerator));
    exif_test_detail::AppendU32(value, static_cast<uint32_t>(denominator));
  }
  return ExifEntry(tag, 10, static_cast<uint32_t>(values.size()), std::move(value), false);
}

/// FLOAT entry @p tag with @p values.
inline auto FloatEntry(uint16_t tag, std::initializer_list<float> values) -> ExifEntry {
  std::vector<uint8_t> value;
  for (const float item : values) exif_test_detail::AppendU32(value, std::bit_cast<uint32_t>(item));
  return ExifEntry(tag, 11, static_cast<uint32_t>(values.size()), std::move(value), false);
}

}  // namespace alcedo::test_support
