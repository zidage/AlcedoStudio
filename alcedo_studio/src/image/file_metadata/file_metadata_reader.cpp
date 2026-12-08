//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "../metadata/read_only_file_mapping.hpp"
#include "image/file_metadata.hpp"

namespace alcedo {
namespace {

using ByteSpan                                          = std::span<const uint8_t>;

constexpr uint16_t                kExifIfdPointerTag    = 0x8769;
constexpr uint16_t                kGpsIfdPointerTag     = 0x8825;
constexpr uint16_t                kInteropIfdPointerTag = 0xA005;
constexpr uint16_t                kMakerNoteTag         = 0x927C;
constexpr uint16_t                kXmpPacketTag         = 0x02BC;
/// Panasonic RW2: the JPEG preview with the EXIF of the file (JpgFromRaw).
constexpr uint16_t                kRw2JpegPreviewTag    = 0x002E;
/// Tags below the TIFF range (0x00FE NewSubfileType is the first TIFF tag).
constexpr uint16_t                kFirstTiffTag         = 0x00FE;

constexpr uint16_t                kTiffMagic            = 42;
constexpr uint16_t                kOrfMagic             = 0x4F52;  // "RO" in either byte order
constexpr uint16_t                kOrfSMagic            = 0x5352;  // "RS"
constexpr uint16_t                kRw2Magic             = 0x0055;

constexpr std::string_view        kExifSegmentPrefix("Exif\0\0", 6);
constexpr std::string_view        kXmpSegmentPrefix("http://ns.adobe.com/xap/1.0/\0", 29);
constexpr std::string_view        kPanasonicMakerNotePrefix("Panasonic\0\0\0", 12);
constexpr std::string_view        kPngSignature("\x89PNG\r\n\x1a\n", 8);
constexpr std::string_view        kPngXmpKeyword     = "XML:com.adobe.xmp";
constexpr std::string_view        kRafMagic          = "FUJIFILMCCD-RAW ";

/// User type of the CR3 box that holds the CMT boxes.
constexpr std::array<uint8_t, 16> kCanonMetadataUuid = {
    0x85, 0xC0, 0xB6, 0x87, 0x82, 0x0F, 0x11, 0xE0, 0x81, 0x11, 0xF4, 0xCE, 0x46, 0x2B, 0x6A, 0x48};
/// User type of the XMP box of an ISO base media file.
constexpr std::array<uint8_t, 16> kXmpBoxUuid = {0xBE, 0x7A, 0xCF, 0xCB, 0x97, 0xA9, 0x42, 0xE8,
                                                 0x9C, 0x71, 0x99, 0x94, 0x91, 0xE3, 0xAF, 0xAC};

/// Upper bound of an inflated PNG XMP packet.
constexpr std::size_t             kMaxInflatedXmpBytes = 16u << 20;

auto                              HasPrefix(ByteSpan bytes, std::string_view prefix) -> bool {
  return bytes.size() >= prefix.size() &&
         std::memcmp(bytes.data(), prefix.data(), prefix.size()) == 0;
}

auto ReadBe16(ByteSpan bytes, std::size_t offset) -> uint16_t {
  return static_cast<uint16_t>((bytes[offset] << 8) | bytes[offset + 1]);
}

auto ReadBe32(ByteSpan bytes, std::size_t offset) -> uint32_t {
  return (static_cast<uint32_t>(bytes[offset]) << 24) |
         (static_cast<uint32_t>(bytes[offset + 1]) << 16) |
         (static_cast<uint32_t>(bytes[offset + 2]) << 8) | static_cast<uint32_t>(bytes[offset + 3]);
}

auto ReadBe64(ByteSpan bytes, std::size_t offset) -> uint64_t {
  return (static_cast<uint64_t>(ReadBe32(bytes, offset)) << 32) | ReadBe32(bytes, offset + 4);
}

auto InRange(ByteSpan bytes, uint64_t offset, uint64_t length) -> bool {
  return offset <= bytes.size() && length <= bytes.size() - offset;
}

auto AsText(ByteSpan bytes) -> std::string_view {
  return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

/// XMP properties of @p packet; none when the packet is not well-formed.
auto ReadXmpProperties(std::string_view packet) -> std::vector<XmpProperty> {
  try {
    return ParseXmpPacket(packet);
  } catch (const FileMetadataError&) {
    return {};
  }
}

// -------------------------------------------------------------------------------------------
// TIFF
// -------------------------------------------------------------------------------------------

/// An entry and the offset of its value bytes in the TIFF structure.
struct TiffDirectoryEntry {
  ExifEntry entry;
  uint32_t  value_offset = 0;
};

/// A TIFF structure with classic 32-bit offsets. Offsets count from the byte-order mark.
class TiffStructure {
 public:
  /// The structure that starts at @p bytes, or empty without a TIFF header.
  static auto Open(ByteSpan bytes) -> std::optional<TiffStructure> {
    if (bytes.size() < 8) return std::nullopt;
    bool big_endian = false;
    if (bytes[0] == 'I' && bytes[1] == 'I') {
      big_endian = false;
    } else if (bytes[0] == 'M' && bytes[1] == 'M') {
      big_endian = true;
    } else {
      return std::nullopt;
    }
    TiffStructure  tiff(bytes, big_endian);
    const uint16_t magic = tiff.U16(2);
    if (magic != kTiffMagic && magic != kOrfMagic && magic != kOrfSMagic && magic != kRw2Magic) {
      return std::nullopt;
    }
    tiff.magic_ = magic;
    return tiff;
  }

  [[nodiscard]] auto Magic() const -> uint16_t { return magic_; }
  [[nodiscard]] auto BigEndian() const -> bool { return big_endian_; }
  [[nodiscard]] auto FirstIfdOffset() const -> uint32_t { return U32(4); }
  [[nodiscard]] auto Bytes() const -> ByteSpan { return bytes_; }

  /// Entries of the directory at @p offset. An entry of an unknown type or with a value outside
  /// the structure is left out.
  /// @throws FileMetadataError when the directory lies outside the structure.
  [[nodiscard]] auto ReadIfd(uint64_t offset) const -> std::vector<TiffDirectoryEntry> {
    if (!InRange(bytes_, offset, 2)) {
      throw FileMetadataError("a TIFF directory lies outside the file");
    }
    const uint16_t count = U16(static_cast<std::size_t>(offset));
    if (!InRange(bytes_, offset + 2, uint64_t{count} * 12u)) {
      throw FileMetadataError("a TIFF directory lies outside the file");
    }
    std::vector<TiffDirectoryEntry> entries;
    entries.reserve(count);
    for (uint16_t i = 0; i < count; ++i) {
      const auto     base       = static_cast<std::size_t>(offset + 2 + uint64_t{i} * 12u);
      const uint16_t tag        = U16(base);
      const uint16_t type       = U16(base + 2);
      const uint32_t value_size = TiffFieldTypeSize(type);
      const uint32_t count_val  = U32(base + 4);
      if (value_size == 0) continue;
      const uint64_t length       = uint64_t{value_size} * count_val;
      const uint64_t value_offset = length <= 4 ? base + 8 : U32(base + 8);
      if (!InRange(bytes_, value_offset, length)) continue;
      const auto value =
          bytes_.subspan(static_cast<std::size_t>(value_offset), static_cast<std::size_t>(length));
      entries.push_back(
          {.entry        = ExifEntry(tag, type, count_val,
                                     std::vector<uint8_t>(value.begin(), value.end()), big_endian_),
           .value_offset = static_cast<uint32_t>(value_offset)});
    }
    return entries;
  }

 private:
  TiffStructure(ByteSpan bytes, bool big_endian) : bytes_(bytes), big_endian_(big_endian) {}

  [[nodiscard]] auto U16(std::size_t offset) const -> uint16_t {
    const uint16_t a = bytes_[offset];
    const uint16_t b = bytes_[offset + 1];
    return big_endian_ ? static_cast<uint16_t>((a << 8) | b) : static_cast<uint16_t>(a | (b << 8));
  }

  [[nodiscard]] auto U32(std::size_t offset) const -> uint32_t {
    const uint32_t value = ReadBe32(bytes_, offset);
    return big_endian_ ? value
                       : ((value & 0xFFu) << 24) | ((value & 0xFF00u) << 8) |
                             ((value >> 8) & 0xFF00u) | (value >> 24);
  }

  ByteSpan bytes_;
  bool     big_endian_ = false;
  uint16_t magic_      = 0;
};

/// The directory that the pointer entry @p tag of @p entries points to; empty when the entry is
/// absent or the directory is not readable.
auto ReadPointedIfd(const TiffStructure& tiff, const std::vector<TiffDirectoryEntry>& entries,
                    uint16_t tag) -> std::vector<TiffDirectoryEntry> {
  for (const auto& item : entries) {
    if (item.entry.Tag() != tag) continue;
    const auto offset = item.entry.Integer(0);
    if (!offset.has_value() || *offset <= 0) return {};
    try {
      return tiff.ReadIfd(static_cast<uint64_t>(*offset));
    } catch (const FileMetadataError&) {
      return {};
    }
  }
  return {};
}

void AddEntries(ExifIfd ifd, const std::vector<TiffDirectoryEntry>& entries, ExifData& exif) {
  for (const auto& item : entries) {
    exif.Add(ifd, item.entry);
  }
}

/// Entries of the Panasonic maker note @p maker_note. Its directory follows the 12-byte header,
/// and its offsets count from the byte-order mark of the EXIF structure.
auto ReadPanasonicMakerNote(const TiffStructure& tiff, const TiffDirectoryEntry& maker_note)
    -> std::vector<TiffDirectoryEntry> {
  if (!HasPrefix(maker_note.entry.ValueBytes(), kPanasonicMakerNotePrefix)) return {};
  try {
    return tiff.ReadIfd(uint64_t{maker_note.value_offset} + kPanasonicMakerNotePrefix.size());
  } catch (const FileMetadataError&) {
    return {};
  }
}

/// The EXIF directory, its interoperability directory and maker note, and the GPS directory that
/// @p ifd0 points to.
void ReadExifDirectories(const TiffStructure& tiff, const std::vector<TiffDirectoryEntry>& ifd0,
                         ExifData& exif) {
  const auto exif_ifd = ReadPointedIfd(tiff, ifd0, kExifIfdPointerTag);
  AddEntries(ExifIfd::Exif, exif_ifd, exif);
  AddEntries(ExifIfd::Interop, ReadPointedIfd(tiff, exif_ifd, kInteropIfdPointerTag), exif);
  for (const auto& item : exif_ifd) {
    if (item.entry.Tag() == kMakerNoteTag) {
      AddEntries(ExifIfd::PanasonicMakerNote, ReadPanasonicMakerNote(tiff, item), exif);
    }
  }
  AddEntries(ExifIfd::Gps, ReadPointedIfd(tiff, ifd0, kGpsIfdPointerTag), exif);
}

/// Metadata of the TIFF structure @p tiff and the directories it points to.
/// @throws FileMetadataError when the first directory is not readable.
auto ReadTiffMetadata(const TiffStructure& tiff, FileMetadata& metadata)
    -> std::vector<TiffDirectoryEntry> {
  auto       ifd0 = tiff.ReadIfd(tiff.FirstIfdOffset());
  const bool rw2  = tiff.Magic() == kRw2Magic;
  for (const auto& item : ifd0) {
    const bool panasonic_tag = rw2 && item.entry.Tag() < kFirstTiffTag;
    metadata.exif.Add(panasonic_tag ? ExifIfd::PanasonicRaw : ExifIfd::Ifd0, item.entry);
    if (item.entry.Tag() == kXmpPacketTag && metadata.xmp.empty()) {
      metadata.xmp = ReadXmpProperties(AsText(item.entry.ValueBytes()));
    }
  }
  ReadExifDirectories(tiff, ifd0, metadata.exif);
  return ifd0;
}

// -------------------------------------------------------------------------------------------
// Previews
// -------------------------------------------------------------------------------------------

/// True when the entry @p tag of the directory @p ifd of a preview JPEG describes the preview
/// image (size, layout, compression, directory offsets) and not the photo.
auto DescribesPreviewImage(ExifIfd ifd, uint16_t tag) -> bool {
  if (ifd == ExifIfd::Ifd0) {
    switch (tag) {
      case 0x0100:  // ImageWidth
      case 0x0101:  // ImageLength
      case 0x0102:  // BitsPerSample
      case 0x0103:  // Compression
      case 0x0106:  // PhotometricInterpretation
      case 0x0111:  // StripOffsets
      case 0x0115:  // SamplesPerPixel
      case 0x0116:  // RowsPerStrip
      case 0x0117:  // StripByteCounts
      case 0x011A:  // XResolution
      case 0x011B:  // YResolution
      case 0x011C:  // PlanarConfiguration
      case 0x0128:  // ResolutionUnit
      case 0x014A:  // SubIFDs
      case 0x0201:  // JPEGInterchangeFormat
      case 0x0202:  // JPEGInterchangeFormatLength
      case 0x0211:  // YCbCrCoefficients
      case 0x0212:  // YCbCrSubSampling
      case 0x0213:  // YCbCrPositioning
      case 0x0214:  // ReferenceBlackWhite
      case kXmpPacketTag:
      case kExifIfdPointerTag:
      case kGpsIfdPointerTag:
        return true;
      default:
        return false;
    }
  }
  if (ifd == ExifIfd::Exif) {
    switch (tag) {
      case 0x9101:  // ComponentsConfiguration
      case 0x9102:  // CompressedBitsPerPixel
      case 0xA002:  // PixelXDimension
      case 0xA003:  // PixelYDimension
      case kInteropIfdPointerTag:
      case kMakerNoteTag:  // Its offsets count from the preview's EXIF structure.
        return true;
      default:
        return false;
    }
  }
  return false;
}

/// Add the entries of the preview metadata @p preview that @p metadata does not hold, except
/// those that describe the preview image.
void AddPreviewMetadata(const FileMetadata& preview, FileMetadata& metadata) {
  for (const ExifIfd ifd : {ExifIfd::Ifd0, ExifIfd::Exif, ExifIfd::Gps, ExifIfd::Interop,
                            ExifIfd::PanasonicMakerNote}) {
    for (const auto& entry : preview.exif.Entries(ifd)) {
      if (!DescribesPreviewImage(ifd, entry.Tag())) metadata.exif.Add(ifd, entry);
    }
  }
  if (metadata.xmp.empty()) metadata.xmp = preview.xmp;
}

// -------------------------------------------------------------------------------------------
// JPEG and PNG
// -------------------------------------------------------------------------------------------

/// Metadata of the JPEG @p jpeg: the first APP1 `Exif` and APP1 XMP segments before the first
/// scan. The segment scan ends at a segment that runs past the data.
/// @throws FileMetadataError when the EXIF segment has no readable TIFF structure.
auto ReadJpegMetadata(ByteSpan jpeg) -> FileMetadata {
  FileMetadata metadata;
  bool         have_exif = false;
  bool         have_xmp  = false;
  std::size_t  pos       = 2;
  while (pos + 4 <= jpeg.size()) {
    if (jpeg[pos] != 0xFF) break;
    const uint8_t marker = jpeg[pos + 1];
    if (marker == 0xFF) {
      ++pos;  // Fill byte.
      continue;
    }
    if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
      pos += 2;  // Markers without a length field.
      continue;
    }
    if (marker == 0xD9 || marker == 0xDA) break;  // EOI or the first scan.
    const uint16_t length = ReadBe16(jpeg, pos + 2);
    if (length < 2 || !InRange(jpeg, pos + 2, length)) break;
    const ByteSpan segment = jpeg.subspan(pos + 4, length - 2u);
    pos += 2u + length;
    if (marker != 0xE1) continue;
    if (!have_exif && HasPrefix(segment, kExifSegmentPrefix)) {
      const auto tiff = TiffStructure::Open(segment.subspan(kExifSegmentPrefix.size()));
      if (!tiff.has_value()) {
        throw FileMetadataError("the EXIF segment of a JPEG has no TIFF header");
      }
      ReadTiffMetadata(*tiff, metadata);
      have_exif = true;
    } else if (!have_xmp && HasPrefix(segment, kXmpSegmentPrefix)) {
      metadata.xmp = ReadXmpProperties(AsText(segment.subspan(kXmpSegmentPrefix.size())));
      have_xmp     = true;
    }
  }
  return metadata;
}

auto InflateZlib(ByteSpan compressed, std::size_t max_bytes) -> std::optional<std::string> {
  z_stream stream{};
  if (inflateInit(&stream) != Z_OK) return std::nullopt;
  stream.next_in  = const_cast<Bytef*>(compressed.data());
  stream.avail_in = static_cast<uInt>(compressed.size());
  std::string             output;
  std::array<char, 16384> chunk{};
  int                     status = Z_OK;
  while (status == Z_OK) {
    stream.next_out  = reinterpret_cast<Bytef*>(chunk.data());
    stream.avail_out = static_cast<uInt>(chunk.size());
    status           = inflate(&stream, Z_NO_FLUSH);
    if (status != Z_OK && status != Z_STREAM_END) break;
    const std::size_t produced = chunk.size() - stream.avail_out;
    if (output.size() + produced > max_bytes) {
      status = Z_MEM_ERROR;
      break;
    }
    output.append(chunk.data(), produced);
    if (status == Z_OK && stream.avail_in == 0 && produced == 0) break;
  }
  inflateEnd(&stream);
  if (status != Z_STREAM_END) return std::nullopt;
  return output;
}

/// XMP packet of a PNG `iTXt` chunk with the keyword `XML:com.adobe.xmp`, or empty.
auto ReadPngXmpPacket(ByteSpan data) -> std::optional<std::string> {
  if (!HasPrefix(data, kPngXmpKeyword) || data.size() < kPngXmpKeyword.size() + 3 ||
      data[kPngXmpKeyword.size()] != 0) {
    return std::nullopt;
  }
  // Keyword, NUL, compression flag, compression method, language tag, NUL, translated keyword,
  // NUL, text.
  std::size_t pos        = kPngXmpKeyword.size() + 1;
  const bool  compressed = data[pos] != 0;
  pos += 2;
  for (int field = 0; field < 2; ++field) {
    const auto end = std::find(data.begin() + static_cast<std::ptrdiff_t>(pos), data.end(), 0);
    if (end == data.end()) return std::nullopt;
    pos = static_cast<std::size_t>(end - data.begin()) + 1;
  }
  const ByteSpan text = data.subspan(pos);
  if (compressed) return InflateZlib(text, kMaxInflatedXmpBytes);
  return std::string(AsText(text));
}

/// Metadata of the PNG @p png: the `eXIf` chunk and the XMP `iTXt` chunk. The chunk scan ends at
/// a chunk that runs past the data.
/// @throws FileMetadataError when the `eXIf` chunk has no readable TIFF structure.
auto ReadPngMetadata(ByteSpan png) -> FileMetadata {
  FileMetadata metadata;
  bool         have_exif = false;
  bool         have_xmp  = false;
  std::size_t  pos       = kPngSignature.size();
  while (InRange(png, pos, 8)) {
    const uint32_t         length = ReadBe32(png, pos);
    const std::string_view type   = AsText(png.subspan(pos + 4, 4));
    if (!InRange(png, pos + 8, uint64_t{length} + 4u)) break;
    const ByteSpan data = png.subspan(pos + 8, length);
    pos += 12u + length;
    if (type == "IEND") break;
    if (type == "eXIf" && !have_exif) {
      const auto tiff = TiffStructure::Open(data);
      if (!tiff.has_value()) throw FileMetadataError("the eXIf chunk of a PNG has no TIFF header");
      ReadTiffMetadata(*tiff, metadata);
      have_exif = true;
    } else if (type == "iTXt" && !have_xmp) {
      if (const auto packet = ReadPngXmpPacket(data); packet.has_value()) {
        metadata.xmp = ReadXmpProperties(*packet);
        have_xmp     = true;
      }
    }
  }
  return metadata;
}

// -------------------------------------------------------------------------------------------
// RAF and CR3
// -------------------------------------------------------------------------------------------

/// Metadata of a Fujifilm RAF file, from the JPEG preview that the header points to.
/// @throws FileMetadataError when the preview lies outside the file or has no JPEG header.
auto ReadRafMetadata(ByteSpan raf) -> FileMetadata {
  // The header stores the offset and length of the JPEG preview as big-endian values at 84 and
  // 88.
  if (raf.size() < 92) throw FileMetadataError("the RAF header is truncated");
  const uint32_t offset = ReadBe32(raf, 84);
  const uint32_t length = ReadBe32(raf, 88);
  if (!InRange(raf, offset, length) || length < 2 || raf[offset] != 0xFF ||
      raf[offset + 1] != 0xD8) {
    throw FileMetadataError("the RAF preview is not a JPEG inside the file");
  }
  const FileMetadata preview = ReadJpegMetadata(raf.subspan(offset, length));
  FileMetadata       metadata;
  AddPreviewMetadata(preview, metadata);
  return metadata;
}

struct BmffBox {
  std::string_view        type;
  std::array<uint8_t, 16> user_type{};
  ByteSpan                payload;
};

/// The boxes of @p data in order. The scan ends at a box that runs past the data.
auto ReadBmffBoxes(ByteSpan data) -> std::vector<BmffBox> {
  std::vector<BmffBox> boxes;
  std::size_t          pos = 0;
  while (InRange(data, pos, 8)) {
    uint64_t    size   = ReadBe32(data, pos);
    std::size_t header = 8;
    if (size == 1) {
      if (!InRange(data, pos, 16)) break;
      size   = ReadBe64(data, pos + 8);
      header = 16;
    } else if (size == 0) {
      size = data.size() - pos;
    }
    if (size < header || !InRange(data, pos, size)) break;
    BmffBox box{.type = AsText(data.subspan(pos + 4, 4))};
    if (box.type == "uuid") {
      if (size < header + 16) break;
      std::copy_n(data.begin() + static_cast<std::ptrdiff_t>(pos + header), 16,
                  box.user_type.begin());
      header += 16;
    }
    box.payload = data.subspan(pos + header, static_cast<std::size_t>(size) - header);
    boxes.push_back(box);
    pos += static_cast<std::size_t>(size);
  }
  return boxes;
}

/// Add the entries of the first directory of the TIFF box @p payload to @p ifd.
void AddCr3TiffBox(ByteSpan payload, ExifIfd ifd, ExifData& exif) {
  const auto tiff = TiffStructure::Open(payload);
  if (!tiff.has_value()) throw FileMetadataError("a CR3 metadata box has no TIFF header");
  AddEntries(ifd, tiff->ReadIfd(tiff->FirstIfdOffset()), exif);
}

/// Metadata of a Canon CR3 file: the CMT1 (IFD0), CMT2 (EXIF) and CMT4 (GPS) boxes, and the XMP
/// box.
auto ReadCr3Metadata(ByteSpan cr3) -> FileMetadata {
  FileMetadata metadata;
  for (const auto& box : ReadBmffBoxes(cr3)) {
    if (box.type == "uuid" && box.user_type == kXmpBoxUuid && metadata.xmp.empty()) {
      metadata.xmp = ReadXmpProperties(AsText(box.payload));
    }
    if (box.type != "moov") continue;
    for (const auto& child : ReadBmffBoxes(box.payload)) {
      if (child.type != "uuid" || child.user_type != kCanonMetadataUuid) continue;
      for (const auto& cmt : ReadBmffBoxes(child.payload)) {
        if (cmt.type == "CMT1") {
          AddCr3TiffBox(cmt.payload, ExifIfd::Ifd0, metadata.exif);
        } else if (cmt.type == "CMT2") {
          AddCr3TiffBox(cmt.payload, ExifIfd::Exif, metadata.exif);
        } else if (cmt.type == "CMT4") {
          AddCr3TiffBox(cmt.payload, ExifIfd::Gps, metadata.exif);
        }
      }
    }
  }
  return metadata;
}

auto IsCr3(ByteSpan bytes) -> bool {
  return bytes.size() >= 12 && AsText(bytes.subspan(4, 4)) == "ftyp" &&
         AsText(bytes.subspan(8, 4)) == "crx ";
}

}  // namespace

auto ReadFileMetadata(std::span<const std::byte> file_bytes) -> std::optional<FileMetadata> {
  const ByteSpan bytes(reinterpret_cast<const uint8_t*>(file_bytes.data()), file_bytes.size());
  if (const auto tiff = TiffStructure::Open(bytes); tiff.has_value()) {
    FileMetadata metadata;
    const auto   ifd0 = ReadTiffMetadata(*tiff, metadata);
    if (tiff->Magic() == kRw2Magic) {
      for (const auto& item : ifd0) {
        if (item.entry.Tag() != kRw2JpegPreviewTag) continue;
        const ByteSpan preview = item.entry.ValueBytes();
        if (preview.size() < 2 || preview[0] != 0xFF || preview[1] != 0xD8) break;
        try {
          AddPreviewMetadata(ReadJpegMetadata(preview), metadata);
        } catch (const FileMetadataError&) {
          // The RW2 directories stay the metadata of a file whose preview EXIF is not readable.
        }
        break;
      }
    }
    return metadata;
  }
  if (bytes.size() >= 3 && bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[2] == 0xFF) {
    return ReadJpegMetadata(bytes);
  }
  if (HasPrefix(bytes, kPngSignature)) {
    return ReadPngMetadata(bytes);
  }
  if (HasPrefix(bytes, kRafMagic)) {
    return ReadRafMetadata(bytes);
  }
  if (IsCr3(bytes)) {
    return ReadCr3Metadata(bytes);
  }
  return std::nullopt;
}

auto ReadFileMetadataFromFile(const std::filesystem::path& path) -> std::optional<FileMetadata> {
  std::error_code error;
  const auto      size = std::filesystem::file_size(path, error);
  if (error) {
    throw FileMetadataError("cannot read the file '" + path.string() + "': " + error.message());
  }
  if (size == 0) return std::nullopt;
  const metadata_detail::ReadOnlyFileMapping mapping(path);
  if (mapping.Bytes().empty()) {
    throw FileMetadataError("cannot map the file '" + path.string() + "' for reading");
  }
  return ReadFileMetadata(std::as_bytes(mapping.Bytes()));
}

}  // namespace alcedo
