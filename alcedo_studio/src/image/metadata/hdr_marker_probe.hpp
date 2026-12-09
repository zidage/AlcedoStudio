//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <filesystem>

#include "image/file_metadata.hpp"
#include "type/type.hpp"

namespace alcedo::metadata_detail {

/// Ultra HDR, HDR gain map or Rec.2100 markers in the XMP of @p metadata (when not null), the
/// OpenImageIO header, or the first 4 MiB of the file.
auto DetectHdrMetadata(const image_path_t& image_path, const FileMetadata* metadata = nullptr)
    -> bool;

}  // namespace alcedo::metadata_detail
