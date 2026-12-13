//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "image/lens_identity_resolver.hpp"

#include <optional>
#include <string>

#include "metadata_values.hpp"
#include "nikon_lens_id_table.hpp"

namespace alcedo {
namespace {
using metadata_detail::ContainsCaseInsensitive;
using metadata_detail::IsNikonCamera;
using metadata_detail::ResolveNikonLensModel;
using metadata_detail::TrimAscii;
using metadata_detail::TrimTrailingZeroPadded;

constexpr uint16_t kLensMakeTag          = 0xA433;
constexpr uint16_t kLensModelTag         = 0xA434;
constexpr uint16_t kPanasonicLensTypeTag = 0x0051;

/// Text of the tag @p tag of @p ifd without leading and trailing spaces, or empty when the tag is
/// absent.
auto               ExifText(const ExifData& exif_data, ExifIfd ifd, uint16_t tag) -> std::string {
  const ExifEntry* entry = exif_data.Find(ifd, tag);
  if (entry == nullptr) {
    return {};
  }
  return TrimAscii(entry->Text());
}

/// True when the lens name @p model names a Nikon lens: "NIKKOR Z 24-70mm f/4 S",
/// "AF-S DX Nikkor 18-55mm f/3.5-5.6G VR", or the "Nikon LensID" name of an unknown lens ID.
auto NamesNikonLens(const std::string& model) -> bool {
  return ContainsCaseInsensitive(model, "nikkor") || ContainsCaseInsensitive(model, "nikon");
}

/// Fill each name of @p lens that is still empty from the EXIF sources.
void FillFromExif(const ExifData& exif_data, LensIdentity& lens) {
  const LensIdentity exif_lens = LensIdentityResolver::FromExif(exif_data);
  if (lens.make.empty()) {
    lens.make = exif_lens.make;
  }
  if (lens.model.empty()) {
    lens.model = exif_lens.model;
  }
}

/// Fill the empty names of @p lens from @p metadata, when the container is known.
void FillFromFileMetadata(const std::optional<FileMetadata>& metadata, LensIdentity& lens) {
  if (metadata.has_value()) {
    FillFromExif(metadata->exif, lens);
  }
}
}  // namespace

auto LensIdentityResolver::FromLibRaw(const LibRaw& raw_processor) -> LensIdentity {
  const auto&  lens_info = raw_processor.imgdata.lens;
  LensIdentity lens;
  lens.make  = TrimTrailingZeroPadded(lens_info.LensMake);
  lens.model = TrimTrailingZeroPadded(lens_info.Lens);
  if (lens.model.empty()) {
    lens.model = TrimTrailingZeroPadded(lens_info.makernotes.Lens);
  }

  const std::string camera_make  = TrimAscii(raw_processor.imgdata.idata.make);
  const std::string camera_model = TrimAscii(raw_processor.imgdata.idata.model);
  if (IsNikonCamera(camera_make, camera_model)) {
    if (lens.model.empty()) {
      lens.model = ResolveNikonLensModel(lens_info);
    }
    // Nikon writes no LensMake. "Nikon" is the make only of a lens whose name says Nikon: a
    // third-party lens such as "TAMRON 35-150mm F/2-2.8 Di III VXD A058Z" keeps no make, because
    // Lensfun rejects every profile whose maker differs from the make (#1479).
    if (lens.make.empty() && NamesNikonLens(lens.model)) {
      lens.make = "Nikon";
    }
  }
  return lens;
}

auto LensIdentityResolver::Resolve(const LibRaw&                raw_processor,
                                   const std::filesystem::path& image_path) -> LensIdentity {
  LensIdentity lens = FromLibRaw(raw_processor);
  if (!lens.model.empty()) {
    return lens;
  }
  FillFromFileMetadata(ReadFileMetadataFromFile(image_path), lens);
  return lens;
}

auto LensIdentityResolver::Resolve(const LibRaw& raw_processor, std::span<const std::byte> encoded)
    -> LensIdentity {
  LensIdentity lens = FromLibRaw(raw_processor);
  if (!lens.model.empty() || encoded.empty()) {
    return lens;
  }
  FillFromFileMetadata(ReadFileMetadata(encoded), lens);
  return lens;
}

auto LensIdentityResolver::Resolve(const LibRaw& raw_processor, const ExifData& exif_data)
    -> LensIdentity {
  LensIdentity lens = FromLibRaw(raw_processor);
  FillFromExif(exif_data, lens);
  return lens;
}

auto LensIdentityResolver::FromExif(const ExifData& exif_data) -> LensIdentity {
  LensIdentity lens;
  lens.make  = ExifText(exif_data, ExifIfd::Exif, kLensMakeTag);
  lens.model = ExifText(exif_data, ExifIfd::PanasonicMakerNote, kPanasonicLensTypeTag);
  if (lens.model.empty()) {
    lens.model = ExifText(exif_data, ExifIfd::Exif, kLensModelTag);
  }
  return lens;
}

}  // namespace alcedo
