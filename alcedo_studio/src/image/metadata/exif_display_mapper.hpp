//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include "image/file_metadata.hpp"
#include "image/metadata.hpp"

/// EXIF and XMP to ExifDisplayMetaData.
namespace alcedo::metadata_detail {

/// Camera, lens, exposure, size and capture time from the standard EXIF tags.
void GetDisplayMetadataFromExif(const ExifData& exif_data, ExifDisplayMetaData& display_metadata);

/// Rating from the XMP `xmp:Rating` property, then the IFD0 Rating tag (0x4746).
void PopulateStandardRating(const FileMetadata& metadata, ExifDisplayMetaData& display_metadata);

}  // namespace alcedo::metadata_detail
