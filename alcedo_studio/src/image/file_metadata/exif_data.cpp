//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>

#include "image/file_metadata.hpp"

namespace alcedo {
namespace {
constexpr uint16_t kByteType      = 1;
constexpr uint16_t kAsciiType     = 2;
constexpr uint16_t kShortType     = 3;
constexpr uint16_t kLongType      = 4;
constexpr uint16_t kRationalType  = 5;
constexpr uint16_t kSByteType     = 6;
constexpr uint16_t kUndefinedType = 7;
constexpr uint16_t kSShortType    = 8;
constexpr uint16_t kSLongType     = 9;
constexpr uint16_t kSRationalType = 10;
constexpr uint16_t kFloatType     = 11;
constexpr uint16_t kDoubleType    = 12;
constexpr uint16_t kIfdType       = 13;
}  // namespace

auto TiffFieldTypeSize(uint16_t type) -> uint32_t {
  switch (type) {
    case kByteType:
    case kAsciiType:
    case kSByteType:
    case kUndefinedType:
      return 1;
    case kShortType:
    case kSShortType:
      return 2;
    case kLongType:
    case kSLongType:
    case kFloatType:
    case kIfdType:
      return 4;
    case kRationalType:
    case kSRationalType:
    case kDoubleType:
      return 8;
    default:
      return 0;
  }
}

ExifEntry::ExifEntry(uint16_t tag, uint16_t type, uint32_t count, std::vector<uint8_t> value,
                     bool big_endian)
    : tag_(tag), type_(type), count_(count), value_(std::move(value)), big_endian_(big_endian) {
  // The accessors read count values; a shorter value holds fewer.
  const uint32_t type_size = TiffFieldTypeSize(type_);
  if (type_size != 0 && static_cast<uint64_t>(count_) * type_size > value_.size()) {
    count_ = static_cast<uint32_t>(value_.size() / type_size);
  }
}

auto ExifEntry::U16(std::size_t offset) const -> uint16_t {
  const uint16_t a = value_[offset];
  const uint16_t b = value_[offset + 1];
  return big_endian_ ? static_cast<uint16_t>((a << 8) | b) : static_cast<uint16_t>(a | (b << 8));
}

auto ExifEntry::U32(std::size_t offset) const -> uint32_t {
  uint32_t value = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    const uint32_t byte = value_[offset + (big_endian_ ? i : 3 - i)];
    value               = (value << 8) | byte;
  }
  return value;
}

auto ExifEntry::U64(std::size_t offset) const -> uint64_t {
  uint64_t value = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    const uint64_t byte = value_[offset + (big_endian_ ? i : 7 - i)];
    value               = (value << 8) | byte;
  }
  return value;
}

auto ExifEntry::LittleEndianValueBytes() const -> std::vector<uint8_t> {
  std::vector<uint8_t> bytes = value_;
  if (!big_endian_) {
    return bytes;
  }
  // A rational is two 32-bit values; every other type has one value per component.
  const std::size_t component =
      (type_ == kRationalType || type_ == kSRationalType) ? 4 : TiffFieldTypeSize(type_);
  if (component <= 1) {
    return bytes;
  }
  for (std::size_t offset = 0; offset + component <= bytes.size(); offset += component) {
    std::reverse(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                 bytes.begin() + static_cast<std::ptrdiff_t>(offset + component));
  }
  return bytes;
}

auto ExifEntry::Text() const -> std::string {
  if (type_ != kAsciiType && type_ != kByteType && type_ != kUndefinedType) {
    return {};
  }
  const auto end = std::find(value_.begin(), value_.end(), uint8_t{0});
  return {value_.begin(), end};
}

auto ExifEntry::Integer(std::size_t index) const -> std::optional<int64_t> {
  if (index >= count_) {
    return std::nullopt;
  }
  switch (type_) {
    case kByteType:
      return value_[index];
    case kSByteType:
      return static_cast<int8_t>(value_[index]);
    case kShortType:
      return U16(index * 2);
    case kSShortType:
      return static_cast<int16_t>(U16(index * 2));
    case kLongType:
    case kIfdType:
      return U32(index * 4);
    case kSLongType:
      return static_cast<int32_t>(U32(index * 4));
    default:
      return std::nullopt;
  }
}

auto ExifEntry::Rational(std::size_t index) const -> std::optional<std::pair<int64_t, int64_t>> {
  if (index >= count_) {
    return std::nullopt;
  }
  if (type_ == kRationalType) {
    return std::pair<int64_t, int64_t>{U32(index * 8), U32(index * 8 + 4)};
  }
  if (type_ == kSRationalType) {
    return std::pair<int64_t, int64_t>{static_cast<int32_t>(U32(index * 8)),
                                       static_cast<int32_t>(U32(index * 8 + 4))};
  }
  if (const auto integer = Integer(index); integer.has_value()) {
    return std::pair<int64_t, int64_t>{*integer, 1};
  }
  return std::nullopt;
}

auto ExifEntry::Number(std::size_t index) const -> std::optional<double> {
  if (index >= count_) {
    return std::nullopt;
  }
  if (type_ == kFloatType) {
    return static_cast<double>(std::bit_cast<float>(U32(index * 4)));
  }
  if (type_ == kDoubleType) {
    return std::bit_cast<double>(U64(index * 8));
  }
  const auto rational = Rational(index);
  if (!rational.has_value()) {
    return std::nullopt;
  }
  if (rational->second == 0) {
    return 0.0;
  }
  return static_cast<double>(rational->first) / static_cast<double>(rational->second);
}

void ExifData::Add(ExifIfd ifd, ExifEntry entry) {
  auto&      entries = entries_[static_cast<std::size_t>(ifd)];
  const bool present =
      std::any_of(entries.begin(), entries.end(),
                  [&entry](const ExifEntry& existing) { return existing.Tag() == entry.Tag(); });
  if (!present) {
    entries.push_back(std::move(entry));
  }
}

auto ExifData::Find(ExifIfd ifd, uint16_t tag) const -> const ExifEntry* {
  const auto& entries = entries_[static_cast<std::size_t>(ifd)];
  const auto  it      = std::find_if(entries.begin(), entries.end(),
                                     [tag](const ExifEntry& entry) { return entry.Tag() == tag; });
  return it == entries.end() ? nullptr : &*it;
}

auto ExifData::Entries(ExifIfd ifd) const -> std::span<const ExifEntry> {
  return entries_[static_cast<std::size_t>(ifd)];
}

auto ExifData::Empty() const -> bool {
  return std::all_of(entries_.begin(), entries_.end(),
                     [](const std::vector<ExifEntry>& entries) { return entries.empty(); });
}

}  // namespace alcedo
