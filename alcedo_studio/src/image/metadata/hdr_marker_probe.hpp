//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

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
