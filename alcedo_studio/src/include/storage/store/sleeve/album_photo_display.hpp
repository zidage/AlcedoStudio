// Copyright 2026 Alcedo Studio contributors
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>
#include <string>

#include "storage/mapper/duckorm/duckdb_types.hpp"
#include "storage/store/sleeve/element_store.hpp"

namespace alcedo::album_photo_display {

/**
 * @brief Fill AlbumQueryRow::display_ of each row of @p rows.
 *
 * One statement reads the Image metadata of the rows, and, when @p model_key is not empty, one
 * statement reads their semantic labels of that model. The metadata is decoded with
 * ExifDisplayMetaData::FromJson, the decoder of ImageMapper. A row whose Image has no metadata,
 * or metadata that does not decode, keeps the empty values.
 *
 * The caller holds the lock of @p connection and calls this inside the transaction that read the
 * rows, so the values belong to the same state as the rows. Both page reads call it: the photo
 * page of ElementStore::ReadAlbumQuery and the display page of album_stack_query::ReadDisplay.
 *
 * @throws std::runtime_error when a statement fails.
 */
void ReadDisplayValues(duckorm::Connection connection, const std::string& model_key,
                       std::span<AlbumQueryRow* const> rows);

}  // namespace alcedo::album_photo_display
