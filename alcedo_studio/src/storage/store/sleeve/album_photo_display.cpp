// Copyright 2026 Alcedo Studio contributors
// SPDX-License-Identifier: Apache-2.0
#include "storage/store/sleeve/album_photo_display.hpp"

#include <cstdint>
#include <json.hpp>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "image/metadata.hpp"
#include "storage/mapper/duckorm/duckdb_expr.hpp"
#include "storage/mapper/duckorm/duckdb_orm.hpp"

namespace alcedo::album_photo_display {
namespace {
namespace expr = duckorm::expr;

/// `Image.id`, `Image.metadata`.
struct ImageMetadataRow {
  int64_t                    image_id = 0;
  std::optional<std::string> metadata;
  using Columns = duckorm::RowColumns<&ImageMetadataRow::image_id, &ImageMetadataRow::metadata>;
};

/// `SemanticImageLabel.file_id`, `.label`, `.top_scores`.
struct LabelRow {
  int64_t                    file_id = 0;
  std::optional<std::string> label;
  std::optional<std::string> top_scores;
  using Columns = duckorm::RowColumns<&LabelRow::file_id, &LabelRow::label, &LabelRow::top_scores>;
};

/// The EXIF values of one stored metadata document; the empty values when it does not decode.
auto DecodeMetadata(const std::string& metadata) -> AlbumPhotoDisplayValues {
  AlbumPhotoDisplayValues values;
  const auto              json = nlohmann::json::parse(metadata, nullptr, false);
  if (!json.is_object()) {
    return values;
  }
  try {
    ExifDisplayMetaData exif;
    exif.FromJson(json);
    values.iso_          = exif.iso_;
    values.aperture_     = exif.aperture_;
    values.focal_length_ = exif.focal_;
    values.width_        = exif.width_;
    values.height_       = exif.height_;
    values.is_hdr_       = exif.is_hdr_;
  } catch (const nlohmann::json::exception&) {
    // A value of another type: the card shows no EXIF values, as for a photo without metadata.
    return {};
  }
  return values;
}

void ReadExifValues(duckorm::Connection connection, std::span<AlbumQueryRow* const> rows) {
  std::vector<image_id_t>        image_ids;
  std::unordered_set<image_id_t> seen;
  for (const auto* row : rows) {
    if (row->photo_.image_id_ != 0 && seen.insert(row->photo_.image_id_).second) {
      image_ids.push_back(row->photo_.image_id_);
    }
  }
  if (image_ids.empty()) {
    return;
  }
  auto query = expr::raw("SELECT id, metadata FROM Image WHERE ");
  query.append(expr::in_list(expr::col("id"), std::span<const image_id_t>(image_ids)));
  std::unordered_map<image_id_t, AlbumPhotoDisplayValues> values;
  values.reserve(image_ids.size());
  for (const auto& row : duckorm::query<ImageMetadataRow>(connection, query)) {
    if (row.metadata.has_value()) {
      values.emplace(static_cast<image_id_t>(row.image_id), DecodeMetadata(*row.metadata));
    }
  }
  // Before ReadLabels: the decoded values hold no label.
  for (auto* row : rows) {
    if (const auto it = values.find(row->photo_.image_id_); it != values.end()) {
      row->display_ = it->second;
    }
  }
}

void ReadLabels(duckorm::Connection connection, const std::string& model_key,
                std::span<AlbumQueryRow* const> rows) {
  std::vector<sl_element_id_t> file_ids;
  file_ids.reserve(rows.size());
  for (const auto* row : rows) {
    file_ids.push_back(row->photo_.file_id_);
  }
  auto query = expr::raw("SELECT file_id, label, top_scores FROM SemanticImageLabel WHERE ");
  query.append(expr::and_(
      {expr::column_eq("model_key", model_key),
       expr::in_list(expr::col("file_id"), std::span<const sl_element_id_t>(file_ids))}));
  std::unordered_map<sl_element_id_t, LabelRow> labels;
  labels.reserve(file_ids.size());
  for (auto& row : duckorm::query<LabelRow>(connection, query)) {
    const auto file_id = static_cast<sl_element_id_t>(row.file_id);
    labels.emplace(file_id, std::move(row));
  }
  for (auto* row : rows) {
    if (const auto it = labels.find(row->photo_.file_id_); it != labels.end()) {
      row->display_.label_                 = it->second.label.value_or(std::string{});
      row->display_.label_top_scores_json_ = it->second.top_scores.value_or(std::string{});
    }
  }
}

}  // namespace

void ReadDisplayValues(duckorm::Connection connection, const std::string& model_key,
                       std::span<AlbumQueryRow* const> rows) {
  if (rows.empty()) {
    return;
  }
  ReadExifValues(connection, rows);
  if (!model_key.empty()) {
    ReadLabels(connection, model_key, rows);
  }
}

}  // namespace alcedo::album_photo_display
