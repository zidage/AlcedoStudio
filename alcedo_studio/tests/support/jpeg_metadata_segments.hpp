//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// Writers that put metadata segments into an existing JPEG file, for tests that import a JPEG
// with a known rating.

#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace alcedo::test_support {

/// Insert the APP1 segment with @p payload directly after the SOI marker of the JPEG file
/// @p path. A reader that takes the first segment of its kind reads this one.
inline void InsertJpegApp1Segment(const std::filesystem::path& path,
                                  const std::vector<uint8_t>&  payload) {
  std::vector<uint8_t> bytes;
  {
    std::ifstream in(path, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  if (bytes.size() < 2 || bytes[0] != 0xFF || bytes[1] != 0xD8) {
    throw std::runtime_error("not a JPEG file: " + path.string());
  }
  const std::size_t length = payload.size() + 2;
  if (length > 0xFFFF) throw std::runtime_error("APP1 payload is too large");
  std::vector<uint8_t> segment = {0xFF, 0xE1, static_cast<uint8_t>(length >> 8),
                                  static_cast<uint8_t>(length & 0xFF)};
  segment.insert(segment.end(), payload.begin(), payload.end());
  bytes.insert(bytes.begin() + 2, segment.begin(), segment.end());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  if (!out) throw std::runtime_error("Failed to write " + path.string());
}

/// Insert an APP1 Exif segment whose IFD0 holds only the Rating tag (0x4746, SHORT) with
/// @p rating.
inline void InsertJpegExifRating(const std::filesystem::path& path, uint16_t rating) {
  const std::vector<uint8_t> payload = {
      'E', 'x', 'i', 'f', 0, 0,
      // Little-endian TIFF header with the first directory at offset 8.
      'I', 'I', 42, 0, 8, 0, 0, 0,
      // One entry: tag 0x4746, type 3 (SHORT), count 1, value.
      1, 0, 0x46, 0x47, 3, 0, 1, 0, 0, 0, static_cast<uint8_t>(rating & 0xFF),
      static_cast<uint8_t>(rating >> 8), 0, 0,
      // No next directory.
      0, 0, 0, 0};
  InsertJpegApp1Segment(path, payload);
}

/// Insert an APP1 XMP segment with the packet @p packet.
inline void InsertJpegXmpPacket(const std::filesystem::path& path, std::string_view packet) {
  constexpr std::string_view kXmpPrefix("http://ns.adobe.com/xap/1.0/\0", 29);
  std::vector<uint8_t>       payload(kXmpPrefix.begin(), kXmpPrefix.end());
  payload.insert(payload.end(), packet.begin(), packet.end());
  InsertJpegApp1Segment(path, payload);
}

}  // namespace alcedo::test_support
