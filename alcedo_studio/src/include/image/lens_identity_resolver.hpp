//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <libraw/libraw.h>

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>

#include "image/file_metadata.hpp"

namespace alcedo {

/// Lens maker and lens model names of one RAW file. An empty string means that no source has the
/// name.
struct LensIdentity {
  std::string make;
  std::string model;
};

/**
 * @brief Reads the lens name of a RAW file for import and for Develop.
 *
 * Import (`MetadataExtractor`) and Develop (`RawInputLoader::LoadEncoded`) both call it, so the
 * library and Lens Correction use the same lens name.
 *
 * The lens model comes from the first source that has a name:
 * 1. LibRaw `lens.Lens`.
 * 2. LibRaw `lens.makernotes.Lens`.
 * 3. Nikon cameras: the lens ID table `config/nikon_lens/id_map.json`.
 * 4. The LensType tag (0x0051) of the Panasonic maker note. In a Panasonic RW2 file, only the
 *    maker note of the embedded JPEG preview has this name; ReadFileMetadata adds the EXIF of that
 *    preview when it reads the RW2 file.
 * 5. The EXIF LensModel tag (0xA434).
 *
 * The lens maker is LibRaw `lens.LensMake`, then `Nikon` for a Nikon camera when the lens model
 * from sources 1 to 3 contains "Nikkor" or "Nikon", then the EXIF LensMake tag (0xA433). A
 * third-party lens on a Nikon camera thus has no maker unless the file states one: Lensfun
 * matches its profile by the lens name.
 *
 * Sources 1 to 3 read the opened LibRaw state. Sources 4 and 5 read the EXIF of ReadFileMetadata.
 * The overloads that take a file or an encoded buffer read the EXIF only when sources 1 to 3 give
 * no lens model, and only when ReadFileMetadata knows the container. Thus the import time of a
 * file that LibRaw names does not change.
 */
class LensIdentityResolver {
 public:
  /// Lens of an opened LibRaw file from the LibRaw sources and the Nikon lens ID table only.
  [[nodiscard]] static auto FromLibRaw(const LibRaw& raw_processor) -> LensIdentity;

  /// Lens of the file at @p image_path, which @p raw_processor opened.
  /// @throws FileMetadataError when the file cannot be read or its known container is invalid.
  [[nodiscard]] static auto Resolve(const LibRaw&                raw_processor,
                                    const std::filesystem::path& image_path) -> LensIdentity;

  /// Lens of the encoded file @p encoded, which @p raw_processor opened.
  /// @throws FileMetadataError when the known container of @p encoded is invalid.
  [[nodiscard]] static auto Resolve(const LibRaw& raw_processor, std::span<const std::byte> encoded)
      -> LensIdentity;

  /// Lens of a file whose EXIF @p exif_data is already read. The EXIF sources fill each name
  /// that the LibRaw sources leave empty.
  [[nodiscard]] static auto Resolve(const LibRaw& raw_processor, const ExifData& exif_data)
      -> LensIdentity;

  /// Lens of the EXIF sources only: the Panasonic maker note LensType, then the EXIF LensModel
  /// for the model, and the EXIF LensMake for the maker.
  [[nodiscard]] static auto FromExif(const ExifData& exif_data) -> LensIdentity;
};

}  // namespace alcedo
