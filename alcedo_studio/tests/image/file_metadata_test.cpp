//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// EXIF and XMP reader (#1443) on synthetic files: TIFF in both byte orders, JPEG, PNG, the RW2
// preview with its Panasonic maker note, RAF, CR3, and the RDF/XML forms of XMP.

#include "image/file_metadata.hpp"

#include <gtest/gtest.h>
#include <zlib.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "image/lens_identity_resolver.hpp"
#include "image/metadata_extractor.hpp"

namespace alcedo {
namespace {

using Bytes                   = std::vector<uint8_t>;

constexpr uint16_t kAscii     = 2;
constexpr uint16_t kShort     = 3;
constexpr uint16_t kLong      = 4;
constexpr uint16_t kRational  = 5;
constexpr uint16_t kUndefined = 7;
constexpr uint16_t kSRational = 10;

void               AppendU16(Bytes& out, uint16_t value, bool big_endian) {
  if (big_endian) {
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value & 0xFF));
  } else {
    out.push_back(static_cast<uint8_t>(value & 0xFF));
    out.push_back(static_cast<uint8_t>(value >> 8));
  }
}

void AppendU32(Bytes& out, uint32_t value, bool big_endian) {
  for (int i = 0; i < 4; ++i) {
    const int shift = big_endian ? 24 - 8 * i : 8 * i;
    out.push_back(static_cast<uint8_t>((value >> shift) & 0xFF));
  }
}

void AppendBe32(Bytes& out, uint32_t value) { AppendU32(out, value, true); }

void AppendText(Bytes& out, std::string_view text) {
  out.insert(out.end(), text.begin(), text.end());
}

/// One directory entry of TiffBuilder. The value is either fixed bytes in the byte order of the
/// structure, the offset of directory @c link, or bytes that depend on their own offset.
struct TestField {
  uint16_t                             tag   = 0;
  uint16_t                             type  = 0;
  uint32_t                             count = 0;
  Bytes                                value;
  int                                  link = -1;
  std::function<Bytes(uint32_t, bool)> value_at;
};

auto Ascii(uint16_t tag, std::string_view text) -> TestField {
  Bytes value(text.begin(), text.end());
  value.push_back(0);
  return {.tag = tag, .type = kAscii, .count = static_cast<uint32_t>(value.size()), .value = value};
}

auto Short(uint16_t tag, uint16_t number, bool big_endian) -> TestField {
  Bytes value;
  AppendU16(value, number, big_endian);
  return {.tag = tag, .type = kShort, .count = 1, .value = value};
}

auto RationalField(uint16_t tag, uint16_t type, uint32_t numerator, uint32_t denominator,
                   bool big_endian) -> TestField {
  Bytes value;
  AppendU32(value, numerator, big_endian);
  AppendU32(value, denominator, big_endian);
  return {.tag = tag, .type = type, .count = 1, .value = value};
}

auto Link(uint16_t tag, int ifd) -> TestField {
  return {.tag = tag, .type = kLong, .count = 1, .link = ifd};
}

auto Undefined(uint16_t tag, Bytes value) -> TestField {
  const auto count = static_cast<uint32_t>(value.size());
  return {.tag = tag, .type = kUndefined, .count = count, .value = std::move(value)};
}

/// A TIFF structure of the directories @p ifds: the header, every directory in order, then the
/// values longer than four bytes. Directory 0 is IFD0.
auto BuildTiff(bool big_endian, uint16_t magic, const std::vector<std::vector<TestField>>& ifds)
    -> Bytes {
  std::vector<uint32_t> ifd_offsets;
  uint32_t              offset = 8;
  for (const auto& ifd : ifds) {
    ifd_offsets.push_back(offset);
    offset += 2 + 12 * static_cast<uint32_t>(ifd.size()) + 4;
  }
  Bytes out;
  AppendText(out, big_endian ? "MM" : "II");
  AppendU16(out, magic, big_endian);
  AppendU32(out, ifd_offsets[0], big_endian);
  Bytes data;
  for (const auto& ifd : ifds) {
    AppendU16(out, static_cast<uint16_t>(ifd.size()), big_endian);
    for (const auto& field : ifd) {
      AppendU16(out, field.tag, big_endian);
      AppendU16(out, field.type, big_endian);
      AppendU32(out, field.count, big_endian);
      if (field.link >= 0) {
        AppendU32(out, ifd_offsets[static_cast<std::size_t>(field.link)], big_endian);
        continue;
      }
      const uint32_t value_offset = offset + static_cast<uint32_t>(data.size());
      const Bytes value = field.value_at ? field.value_at(value_offset, big_endian) : field.value;
      if (value.size() <= 4) {
        Bytes inline_value = value;
        inline_value.resize(4, 0);
        out.insert(out.end(), inline_value.begin(), inline_value.end());
      } else {
        AppendU32(out, value_offset, big_endian);
        data.insert(data.end(), value.begin(), value.end());
        if (data.size() % 2 != 0) data.push_back(0);
      }
    }
    AppendU32(out, 0, big_endian);
  }
  out.insert(out.end(), data.begin(), data.end());
  return out;
}

/// A Panasonic maker note at @p value_offset of its TIFF structure with the LensType tag.
auto PanasonicMakerNote(std::string_view lens_type) -> TestField {
  Bytes text(lens_type.begin(), lens_type.end());
  text.push_back(0);
  const auto count = static_cast<uint32_t>(12 + 18 + text.size());
  return {.tag      = 0x927C,
          .type     = kUndefined,
          .count    = count,
          .value_at = [text](uint32_t value_offset, bool big_endian) {
            Bytes note;
            AppendText(note, std::string_view("Panasonic\0\0\0", 12));
            AppendU16(note, 1, big_endian);
            AppendU16(note, 0x0051, big_endian);
            AppendU16(note, kAscii, big_endian);
            AppendU32(note, static_cast<uint32_t>(text.size()), big_endian);
            AppendU32(note, value_offset + 12 + 18, big_endian);
            AppendU32(note, 0, big_endian);
            note.insert(note.end(), text.begin(), text.end());
            return note;
          }};
}

auto Jpeg(const std::vector<Bytes>& app1_payloads) -> Bytes {
  Bytes out = {0xFF, 0xD8};
  for (const auto& payload : app1_payloads) {
    out.push_back(0xFF);
    out.push_back(0xE1);
    AppendU16(out, static_cast<uint16_t>(payload.size() + 2), true);
    out.insert(out.end(), payload.begin(), payload.end());
  }
  // A scan header ends the metadata segments.
  const Bytes scan = {0xFF, 0xDA, 0x00, 0x02, 0x00, 0xFF, 0xD9};
  out.insert(out.end(), scan.begin(), scan.end());
  return out;
}

auto ExifPayload(const Bytes& tiff) -> Bytes {
  Bytes payload;
  AppendText(payload, std::string_view("Exif\0\0", 6));
  payload.insert(payload.end(), tiff.begin(), tiff.end());
  return payload;
}

auto XmpPayload(std::string_view packet) -> Bytes {
  Bytes payload;
  AppendText(payload, std::string_view("http://ns.adobe.com/xap/1.0/\0", 29));
  AppendText(payload, packet);
  return payload;
}

auto Read(const Bytes& bytes) -> std::optional<FileMetadata> {
  return ReadFileMetadata(std::as_bytes(std::span(bytes)));
}

constexpr std::string_view kRatingPacket =
    "<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>"
    "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
    "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
    "<rdf:Description rdf:about=\"\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" xmp:Rating=\"3\"/>"
    "</rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>";

/// IFD0 with Make and the EXIF and GPS pointers; the EXIF directory with FNumber, ExposureTime
/// and LensModel; a GPS directory with GPSVersionID.
auto CameraTiff(bool big_endian) -> Bytes {
  return BuildTiff(
      big_endian, 42,
      {{Ascii(0x010F, "TestMake"), Short(0x4746, 2, big_endian), Link(0x8769, 1), Link(0x8825, 2)},
       {RationalField(0x829A, kRational, 1, 250, big_endian),
        RationalField(0x829D, kRational, 28, 10, big_endian), Ascii(0xA434, "Test Lens 50mm")},
       {{.tag = 0x0000, .type = 1, .count = 4, .value = {2, 3, 0, 0}}}});
}

void ExpectCameraTiffEntries(const ExifData& exif) {
  const ExifEntry* make = exif.Find(ExifIfd::Ifd0, 0x010F);
  ASSERT_NE(make, nullptr);
  EXPECT_EQ(make->Text(), "TestMake");
  EXPECT_EQ(exif.Find(ExifIfd::Ifd0, 0x4746)->Integer(), 2);
  const ExifEntry* exposure = exif.Find(ExifIfd::Exif, 0x829A);
  ASSERT_NE(exposure, nullptr);
  EXPECT_EQ(exposure->Rational(), (std::pair<int64_t, int64_t>{1, 250}));
  EXPECT_DOUBLE_EQ(*exif.Find(ExifIfd::Exif, 0x829D)->Number(), 2.8);
  EXPECT_EQ(exif.Find(ExifIfd::Exif, 0xA434)->Text(), "Test Lens 50mm");
  ASSERT_NE(exif.Find(ExifIfd::Gps, 0x0000), nullptr);
  EXPECT_EQ(exif.Find(ExifIfd::Gps, 0x0000)->Integer(1), 3);
}

TEST(FileMetadataTest, TiffDirectoriesReadInBothByteOrders) {
  for (const bool big_endian : {false, true}) {
    SCOPED_TRACE(big_endian ? "big-endian" : "little-endian");
    const auto metadata = Read(CameraTiff(big_endian));
    ASSERT_TRUE(metadata.has_value());
    ExpectCameraTiffEntries(metadata->exif);
    // The export copies little-endian values.
    EXPECT_EQ(metadata->exif.Find(ExifIfd::Exif, 0x829A)->LittleEndianValueBytes(),
              (Bytes{1, 0, 0, 0, 250, 0, 0, 0}));
  }
}

TEST(FileMetadataTest, SignedRationalAndZeroDenominatorValues) {
  const Bytes tiff =
      BuildTiff(false, 42,
                {{RationalField(0x9201, kSRational, static_cast<uint32_t>(-7), 1, false),
                  RationalField(0x920A, kRational, 5, 0, false)}});
  const auto metadata = Read(tiff);
  ASSERT_TRUE(metadata.has_value());
  EXPECT_EQ(metadata->exif.Find(ExifIfd::Ifd0, 0x9201)->Rational(),
            (std::pair<int64_t, int64_t>{-7, 1}));
  EXPECT_EQ(metadata->exif.Find(ExifIfd::Ifd0, 0x920A)->Number(), 0.0);
}

TEST(FileMetadataTest, JpegReadsFirstExifSegmentAndXmpRating) {
  const Bytes jpeg     = Jpeg({ExifPayload(CameraTiff(false)), XmpPayload(kRatingPacket),
                               ExifPayload(BuildTiff(false, 42, {{Ascii(0x010F, "SecondMake")}}))});
  const auto  metadata = Read(jpeg);
  ASSERT_TRUE(metadata.has_value());
  ExpectCameraTiffEntries(metadata->exif);
  const XmpProperty* rating = FindXmpProperty(metadata->xmp, kXmpBasicNamespace, "Rating");
  ASSERT_NE(rating, nullptr);
  EXPECT_EQ(rating->value, "3");

  // The XMP rating comes before the EXIF rating.
  const ExifDisplayMetaData display = MetadataExtractor::DisplayMetadataFromFileMetadata(*metadata);
  EXPECT_EQ(display.rating_, 3);
  EXPECT_EQ(display.make_, "TestMake");
  EXPECT_EQ(display.lens_, "Test Lens 50mm");
  EXPECT_FLOAT_EQ(display.aperture_, 2.8f);
  EXPECT_EQ(display.shutter_speed_, (std::pair<int, int>{1, 250}));
}

TEST(FileMetadataTest, JpegWithoutXmpTakesTheExifRating) {
  const auto metadata = Read(Jpeg({ExifPayload(CameraTiff(true))}));
  ASSERT_TRUE(metadata.has_value());
  EXPECT_TRUE(metadata->xmp.empty());
  EXPECT_EQ(MetadataExtractor::DisplayMetadataFromFileMetadata(*metadata).rating_, 2);
}

auto PngChunk(std::string_view type, const Bytes& data) -> Bytes {
  Bytes chunk;
  AppendBe32(chunk, static_cast<uint32_t>(data.size()));
  AppendText(chunk, type);
  chunk.insert(chunk.end(), data.begin(), data.end());
  // The reader does not check the CRC.
  AppendBe32(chunk, 0);
  return chunk;
}

auto PngXmpChunk(std::string_view packet, bool compressed) -> Bytes {
  Bytes data;
  AppendText(data, "XML:com.adobe.xmp");
  data.push_back(0);
  data.push_back(compressed ? 1 : 0);
  data.push_back(0);
  data.push_back(0);  // Empty language tag.
  data.push_back(0);  // Empty translated keyword.
  if (!compressed) {
    AppendText(data, packet);
    return PngChunk("iTXt", data);
  }
  uLongf compressed_size = compressBound(static_cast<uLong>(packet.size()));
  Bytes  deflated(compressed_size);
  EXPECT_EQ(
      compress(deflated.data(), &compressed_size, reinterpret_cast<const Bytef*>(packet.data()),
               static_cast<uLong>(packet.size())),
      Z_OK);
  deflated.resize(compressed_size);
  data.insert(data.end(), deflated.begin(), deflated.end());
  return PngChunk("iTXt", data);
}

TEST(FileMetadataTest, PngReadsExifChunkAndPlainOrCompressedXmp) {
  for (const bool compressed : {false, true}) {
    SCOPED_TRACE(compressed ? "compressed XMP" : "plain XMP");
    Bytes png;
    AppendText(png, std::string_view("\x89PNG\r\n\x1a\n", 8));
    const auto append = [&png](const Bytes& chunk) {
      png.insert(png.end(), chunk.begin(), chunk.end());
    };
    append(PngChunk("IHDR", Bytes(13, 0)));
    append(PngChunk("eXIf", CameraTiff(false)));
    append(PngChunk("IDAT", Bytes(4, 0)));
    append(PngXmpChunk(kRatingPacket, compressed));
    append(PngChunk("IEND", {}));
    const auto metadata = Read(png);
    ASSERT_TRUE(metadata.has_value());
    ExpectCameraTiffEntries(metadata->exif);
    ASSERT_NE(FindXmpProperty(metadata->xmp, kXmpBasicNamespace, "Rating"), nullptr);
  }
}

/// An RW2 file: Panasonic tags and Make in IFD0, and a JPEG preview whose EXIF has the lens, the
/// preview size and a Panasonic maker note with LensType.
auto Rw2File() -> Bytes {
  const Bytes preview_tiff =
      BuildTiff(false, 42,
                {{Ascii(0x010F, "PreviewMake"), Short(0x0100, 1920, false), Link(0x8769, 1)},
                 {Ascii(0xA434, "Exif Lens Name"), Short(0xA002, 1920, false),
                  PanasonicMakerNote("LEICA DG 12-60/F2.8-4.0")}});
  const Bytes preview = Jpeg({ExifPayload(preview_tiff)});
  return BuildTiff(
      false, 0x0055,
      {{Short(0x0002, 5776, false), Ascii(0x010F, "Panasonic"), Undefined(0x002E, preview)}});
}

TEST(FileMetadataTest, Rw2AddsPreviewExifAndPanasonicMakerNote) {
  const auto metadata = Read(Rw2File());
  ASSERT_TRUE(metadata.has_value());
  const ExifData& exif = metadata->exif;
  // Panasonic's own numbers below the TIFF range keep their own directory.
  ASSERT_NE(exif.Find(ExifIfd::PanasonicRaw, 0x0002), nullptr);
  EXPECT_EQ(exif.Find(ExifIfd::Ifd0, 0x0002), nullptr);
  // The RW2 directory wins over the preview; the preview adds what it lacks.
  EXPECT_EQ(exif.Find(ExifIfd::Ifd0, 0x010F)->Text(), "Panasonic");
  EXPECT_EQ(exif.Find(ExifIfd::Exif, 0xA434)->Text(), "Exif Lens Name");
  // Entries that describe the preview image are not the photo's.
  EXPECT_EQ(exif.Find(ExifIfd::Ifd0, 0x0100), nullptr);
  EXPECT_EQ(exif.Find(ExifIfd::Exif, 0xA002), nullptr);
  EXPECT_EQ(exif.Find(ExifIfd::Exif, 0x927C), nullptr);
  ASSERT_NE(exif.Find(ExifIfd::PanasonicMakerNote, 0x0051), nullptr);
  EXPECT_EQ(exif.Find(ExifIfd::PanasonicMakerNote, 0x0051)->Text(), "LEICA DG 12-60/F2.8-4.0");

  // Issue #714: the maker note LensType is the lens name before the EXIF LensModel.
  const LensIdentity lens = LensIdentityResolver::FromExif(exif);
  EXPECT_EQ(lens.model, "LEICA DG 12-60/F2.8-4.0");
}

TEST(FileMetadataTest, RafReadsTheExifOfItsJpegPreview) {
  const Bytes preview = Jpeg({ExifPayload(CameraTiff(true))});
  Bytes       raf;
  AppendText(raf, "FUJIFILMCCD-RAW 0201FF383501");
  raf.resize(84, 0);
  AppendBe32(raf, 100);
  AppendBe32(raf, static_cast<uint32_t>(preview.size()));
  raf.resize(100, 0);
  raf.insert(raf.end(), preview.begin(), preview.end());
  const auto metadata = Read(raf);
  ASSERT_TRUE(metadata.has_value());
  ExpectCameraTiffEntries(metadata->exif);
}

auto BmffBox(std::string_view type, const Bytes& payload) -> Bytes {
  Bytes box;
  AppendBe32(box, static_cast<uint32_t>(8 + payload.size()));
  AppendText(box, type);
  box.insert(box.end(), payload.begin(), payload.end());
  return box;
}

auto UuidBox(const Bytes& uuid, const Bytes& payload) -> Bytes {
  Bytes content = uuid;
  content.insert(content.end(), payload.begin(), payload.end());
  return BmffBox("uuid", content);
}

TEST(FileMetadataTest, Cr3ReadsCmtBoxesAndXmpBox) {
  const Bytes canon_uuid = {0x85, 0xC0, 0xB6, 0x87, 0x82, 0x0F, 0x11, 0xE0,
                            0x81, 0x11, 0xF4, 0xCE, 0x46, 0x2B, 0x6A, 0x48};
  const Bytes xmp_uuid   = {0xBE, 0x7A, 0xCF, 0xCB, 0x97, 0xA9, 0x42, 0xE8,
                            0x9C, 0x71, 0x99, 0x94, 0x91, 0xE3, 0xAF, 0xAC};
  Bytes       cmt;
  for (const Bytes& box :
       {BmffBox("CMT1", BuildTiff(false, 42, {{Ascii(0x010F, "Canon")}})),
        BmffBox("CMT2", BuildTiff(false, 42, {{Ascii(0xA434, "RF24-105mm F4 L IS USM")}})),
        BmffBox("CMT4", BuildTiff(false, 42,
                                  {{{.tag = 0, .type = 1, .count = 4, .value = {2, 3, 0, 0}}}}))}) {
    cmt.insert(cmt.end(), box.begin(), box.end());
  }
  Bytes ftyp;
  AppendText(ftyp, "crx ");
  AppendBe32(ftyp, 1);
  Bytes cr3 = BmffBox("ftyp", ftyp);
  for (const Bytes& box : {BmffBox("moov", UuidBox(canon_uuid, cmt)),
                           UuidBox(xmp_uuid, Bytes(kRatingPacket.begin(), kRatingPacket.end())),
                           BmffBox("mdat", Bytes(16, 0))}) {
    cr3.insert(cr3.end(), box.begin(), box.end());
  }
  const auto metadata = Read(cr3);
  ASSERT_TRUE(metadata.has_value());
  EXPECT_EQ(metadata->exif.Find(ExifIfd::Ifd0, 0x010F)->Text(), "Canon");
  EXPECT_EQ(metadata->exif.Find(ExifIfd::Exif, 0xA434)->Text(), "RF24-105mm F4 L IS USM");
  EXPECT_NE(metadata->exif.Find(ExifIfd::Gps, 0x0000), nullptr);
  EXPECT_NE(FindXmpProperty(metadata->xmp, kXmpBasicNamespace, "Rating"), nullptr);
}

TEST(FileMetadataTest, UnknownContentHasNoMetadataAndBrokenTiffThrows) {
  EXPECT_FALSE(Read(Bytes{'G', 'I', 'F', '8', '9', 'a', 0, 0}).has_value());
  EXPECT_FALSE(Read(Bytes{}).has_value());
  // TIFF header whose first directory lies past the end.
  const Bytes broken = {'I', 'I', 42, 0, 0xFF, 0, 0, 0};
  EXPECT_THROW(Read(broken), FileMetadataError);
  // A JPEG whose EXIF segment has no TIFF header.
  EXPECT_THROW(Read(Jpeg({ExifPayload(Bytes{'X', 'X', 0, 0, 0, 0, 0, 0})})), FileMetadataError);
}

TEST(FileMetadataTest, EmptyFirstDirectoryGivesEmptyExif) {
  // OpenImageIO writes a JPEG Exif segment whose IFD0 has no entries.
  const Bytes tiff     = {'I', 'I', 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  const auto  metadata = Read(Jpeg({ExifPayload(tiff)}));
  ASSERT_TRUE(metadata.has_value());
  EXPECT_TRUE(metadata->exif.Empty());
}

TEST(FileMetadataTest, SubDirectoryOutsideTheFileIsSkipped) {
  // The EXIF pointer of IFD0 points past the end; IFD0 stays readable.
  const Bytes tiff = BuildTiff(false, 42, {{Ascii(0x010F, "Make"), Short(0x8769, 0xFFF0, false)}});
  const auto  metadata = Read(tiff);
  ASSERT_TRUE(metadata.has_value());
  EXPECT_NE(metadata->exif.Find(ExifIfd::Ifd0, 0x010F), nullptr);
  EXPECT_TRUE(metadata->exif.Entries(ExifIfd::Exif).empty());
}

TEST(FileMetadataTest, XmpPropertiesFromAttributesElementsArraysAndStructures) {
  constexpr std::string_view     kPacket    = R"(<x:xmpmeta xmlns:x="adobe:ns:meta/">
 <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
  <rdf:Description rdf:about="" xmlns:b="http://ns.adobe.com/xap/1.0/"
      xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:hdrgm="http://ns.adobe.com/hdr-gain-map/1.0/"
      xmlns:mm="http://ns.adobe.com/xap/1.0/mm/" xmlns:evt="http://ns.adobe.com/xap/1.0/sType/ResourceEvent#"
      hdrgm:Version="1.0">
   <b:Rating>4</b:Rating>
   <dc:subject><rdf:Bag><rdf:li>sea &amp; sky</rdf:li><rdf:li>&#x4E91;</rdf:li></rdf:Bag></dc:subject>
   <mm:History><rdf:Seq><rdf:li rdf:parseType="Resource"><evt:action>saved</evt:action></rdf:li></rdf:Seq></mm:History>
   <!-- comment --><dc:title><![CDATA[a <b> title]]></dc:title>
  </rdf:Description>
 </rdf:RDF>
</x:xmpmeta>)";
  const std::vector<XmpProperty> properties = ParseXmpPacket(kPacket);

  // The prefix of the document does not matter; the namespace URI does.
  const XmpProperty*             rating = FindXmpProperty(properties, kXmpBasicNamespace, "Rating");
  ASSERT_NE(rating, nullptr);
  EXPECT_EQ(rating->value, "4");
  EXPECT_EQ(rating->path, "b:Rating");

  const XmpProperty* version =
      FindXmpProperty(properties, "http://ns.adobe.com/hdr-gain-map/1.0/", "Version");
  ASSERT_NE(version, nullptr);
  EXPECT_EQ(version->value, "1.0");

  std::vector<std::string> subjects;
  std::string              action_path;
  std::string              title;
  for (const auto& property : properties) {
    if (property.name == "subject") subjects.push_back(property.value);
    if (property.name == "action") {
      action_path = property.path;
      EXPECT_FALSE(property.top_level);
    }
    if (property.name == "title") title = property.value;
  }
  EXPECT_EQ(subjects, (std::vector<std::string>{"sea & sky", "\xE4\xBA\x91"}));
  EXPECT_EQ(action_path, "mm:History/evt:action");
  EXPECT_EQ(title, "a <b> title");
  // A structure field is not a top-level property.
  EXPECT_EQ(
      FindXmpProperty(properties, "http://ns.adobe.com/xap/1.0/sType/ResourceEvent#", "action"),
      nullptr);
}

TEST(FileMetadataTest, MalformedXmpThrowsAndLeavesTheFileXmpEmpty) {
  EXPECT_THROW(ParseXmpPacket("<x:xmpmeta><rdf:RDF></x:xmpmeta>"), FileMetadataError);
  EXPECT_THROW(ParseXmpPacket("<a b=c/>"), FileMetadataError);
  const auto metadata = Read(Jpeg({XmpPayload("<x:xmpmeta><unclosed>")}));
  ASSERT_TRUE(metadata.has_value());
  EXPECT_TRUE(metadata->xmp.empty());
}

}  // namespace
}  // namespace alcedo
