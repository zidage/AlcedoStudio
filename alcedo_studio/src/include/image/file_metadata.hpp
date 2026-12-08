//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// Reader for the EXIF and XMP metadata of image files.
//
// The reader knows these containers:
// - TIFF with classic 32-bit offsets, in either byte order. This covers DNG and the RAW formats
//   built on TIFF (NEF, CR2, ARW, PEF, SRW, ...), the Olympus ORF variants and Panasonic RW2.
// - JPEG (APP1 `Exif` and XMP segments), PNG (`eXIf` and `iTXt` XMP chunks).
// - Fujifilm RAF, through the JPEG preview that the file holds.
// - Canon CR3 (ISO base media file with the CMT1, CMT2 and CMT4 TIFF boxes and an XMP box).
//
// A Panasonic RW2 file stores most of its EXIF, and its maker note, only in the JPEG preview
// (tag 0x002E). The reader adds the entries of that preview that the RW2 directories do not hold,
// except those that describe the preview image itself.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace alcedo {

/// A container that the reader knows holds a structure it cannot read, for example a TIFF header
/// whose first directory lies outside the file.
class FileMetadataError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

/// Directory of an EXIF entry.
enum class ExifIfd : uint8_t {
  /// First image file directory: camera names, capture date, rating, DNG tags.
  Ifd0,
  /// EXIF directory (IFD0 tag 0x8769): exposure, lens, capture time.
  Exif,
  /// GPS directory (IFD0 tag 0x8825).
  Gps,
  /// Interoperability directory (EXIF tag 0xA005).
  Interop,
  /// Tags of the first directory of a Panasonic RW2 file below 0x00FE. Panasonic defines these
  /// numbers itself; they are not TIFF tags.
  PanasonicRaw,
  /// Panasonic maker note (EXIF tag 0x927C, `Panasonic` header).
  PanasonicMakerNote,
};

inline constexpr std::size_t kExifIfdCount = 6;

/// Size in bytes of one value of TIFF field type @p type (1 to 13), or 0 for another type.
auto                         TiffFieldTypeSize(uint16_t type) -> uint32_t;

/// One EXIF entry with the value bytes as the file stores them.
class ExifEntry {
 public:
  ExifEntry(uint16_t tag, uint16_t type, uint32_t count, std::vector<uint8_t> value,
            bool big_endian);

  [[nodiscard]] auto Tag() const -> uint16_t { return tag_; }
  /// TIFF field type (1 BYTE ... 12 DOUBLE, 13 IFD).
  [[nodiscard]] auto Type() const -> uint16_t { return type_; }
  [[nodiscard]] auto Count() const -> uint32_t { return count_; }
  /// Value bytes in the byte order of the file.
  [[nodiscard]] auto ValueBytes() const -> std::span<const uint8_t> { return value_; }
  /// Value bytes with each value in little-endian byte order.
  [[nodiscard]] auto LittleEndianValueBytes() const -> std::vector<uint8_t>;

  /// Text of an ASCII, BYTE or UNDEFINED entry up to the first NUL byte; empty for other types.
  [[nodiscard]] auto Text() const -> std::string;
  /// Value @p index of an integer, rational or floating-point entry. A rational with denominator
  /// 0 reads as 0. Empty for another type or an index past the count.
  [[nodiscard]] auto Number(std::size_t index = 0) const -> std::optional<double>;
  /// Value @p index of an integer entry (BYTE, SHORT, LONG, their signed forms, IFD). Empty for
  /// another type or an index past the count.
  [[nodiscard]] auto Integer(std::size_t index = 0) const -> std::optional<int64_t>;
  /// Value @p index of a RATIONAL or SRATIONAL entry as numerator and denominator, or of an
  /// integer entry with denominator 1. Empty for another type or an index past the count.
  [[nodiscard]] auto Rational(std::size_t index = 0) const
      -> std::optional<std::pair<int64_t, int64_t>>;

 private:
  [[nodiscard]] auto   U16(std::size_t offset) const -> uint16_t;
  [[nodiscard]] auto   U32(std::size_t offset) const -> uint32_t;
  [[nodiscard]] auto   U64(std::size_t offset) const -> uint64_t;

  uint16_t             tag_   = 0;
  uint16_t             type_  = 0;
  uint32_t             count_ = 0;
  std::vector<uint8_t> value_;
  bool                 big_endian_ = false;
};

/// The EXIF entries of one file by directory, each directory in file order.
class ExifData {
 public:
  /// Append @p entry to @p ifd. An entry with the same tag already in @p ifd stays, and @p entry
  /// is dropped.
  void               Add(ExifIfd ifd, ExifEntry entry);
  [[nodiscard]] auto Find(ExifIfd ifd, uint16_t tag) const -> const ExifEntry*;
  [[nodiscard]] auto Entries(ExifIfd ifd) const -> std::span<const ExifEntry>;
  [[nodiscard]] auto Empty() const -> bool;

 private:
  std::array<std::vector<ExifEntry>, kExifIfdCount> entries_;
};

/// One simple value of an XMP packet: an attribute or a text element under `rdf:Description`, or
/// one `rdf:li` item of an array.
struct XmpProperty {
  /// Namespace URI of the value's name, for example `http://ns.adobe.com/xap/1.0/`.
  std::string namespace_uri;
  /// Local name, for example `Rating`.
  std::string name;
  /// Qualified names from the top-level property down to this value, separated by `/`, for
  /// example `xmp:Rating` or `xmpMM:History/stEvt:action`.
  std::string path;
  std::string value;
  /// True for a property of `rdf:Description` itself, false for a field of a structure.
  bool        top_level = false;
};

/// Namespace URI of the XMP basic schema (`xmp:` prefix).
inline constexpr std::string_view kXmpBasicNamespace = "http://ns.adobe.com/xap/1.0/";

/**
 * @brief Read the properties of an XMP packet.
 *
 * Reads the RDF/XML forms that XMP writers use: properties as attributes or elements of
 * `rdf:Description`, structures (nested elements, `rdf:parseType="Resource"`, attributes of a
 * property element), and `rdf:Seq`, `rdf:Bag` and `rdf:Alt` arrays.
 *
 * @throws FileMetadataError when the packet is not well-formed XML.
 */
auto ParseXmpPacket(std::string_view packet) -> std::vector<XmpProperty>;

/// The first top-level property @p name of namespace @p namespace_uri, or null.
auto FindXmpProperty(std::span<const XmpProperty> properties, std::string_view namespace_uri,
                     std::string_view name) -> const XmpProperty*;

/// EXIF entries and XMP properties of one file.
struct FileMetadata {
  ExifData                 exif;
  /// Empty when the file has no XMP packet or its packet is not well-formed XML.
  std::vector<XmpProperty> xmp;
};

/**
 * @brief Read the EXIF and XMP metadata of the file content @p bytes.
 *
 * Directories after the first one, the maker note and the RW2 and RAF previews are read when
 * their structure is valid and skipped otherwise.
 *
 * @return The metadata, or empty when @p bytes is no container that the reader knows.
 * @throws FileMetadataError when the main TIFF structure of a known container is invalid.
 */
auto ReadFileMetadata(std::span<const std::byte> bytes) -> std::optional<FileMetadata>;

/// ReadFileMetadata of the content of the file @p path.
/// @throws FileMetadataError when the file cannot be read, or as ReadFileMetadata.
auto ReadFileMetadataFromFile(const std::filesystem::path& path) -> std::optional<FileMetadata>;

}  // namespace alcedo
