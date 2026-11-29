//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QDate>
#include <QString>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "image/color_label.hpp"
#include "image/photo_flag.hpp"
#include "type/type.hpp"

namespace alcedo::ui {

/// Album grid item shown to the user.
struct AlbumItem {
  sl_element_id_t       element_id = 0;
  sl_element_id_t       file_id    = 0;
  image_id_t            image_id   = 0;
  sl_element_id_t       folder_id  = 0;
  QString               scope_type{};
  std::filesystem::path file_path_{};
  QString               file_name{};
  QString               camera_model{};
  QString               lens{};
  QString               extension{};
  int                   iso          = 0;
  double                aperture     = 0.0;
  double                focal_length = 0.0;
  QDate                 capture_date{};
  QDate                 import_date{};
  int                   rating = 0;
  /// Library marks (#768): color label code bits and the Delete mark.
  ColorLabelMask        color_labels = 0;
  PhotoFlag                   photo_flag   = PhotoFlag::kUnflagged;
  bool                  is_hdr = false;
  /// Width / height of the oriented photo (ExifDisplayMetaData::width_ / height_ are the
  /// dimensions of the oriented image); 0 when the dimensions are unknown.
  double                aspect_ratio = 0.0;
  /// Creation time (UTC epoch nanoseconds) of the head commit of the active Version; empty
  /// when the photo is unedited (the active Version's head is the image root).
  std::optional<std::int64_t> edited_at_ns{};
  /// Display name of the active Version of an edited photo; empty when unedited.
  QString                     edit_version_name{};
  QString               tags{};
  QString               accent{};
  QString               thumb_url{};
  bool                  thumb_loading        = false;
  bool                  thumb_missing_source = false;
  QString               thumb_error_text{};
};

/// Folder entry in the sleeve tree.
struct ExistingFolderEntry {
  uint32_t                  ui_id_      = 0;
  sl_element_id_t           element_id_ = 0;
  file_name_t               folder_name_{};
  std::filesystem::path     folder_path_{};
  int                       depth_    = 0;
  bool                      expanded_ = false;
  /// The mount of a mounted folder; empty for an ordinary folder.
  std::optional<mount_id_t> mount_id_{};
};

/// UI-only display cache state. No filesystem or DB ownership.
struct AlbumViewState {
  std::vector<AlbumItem> all_images_{};
  size_t                 total_count_ = 0;
};

/// Key for (element, image) pairs used in export.
using ExportTarget = std::pair<sl_element_id_t, image_id_t>;

/// Summary returned after queueing export tasks.
struct ExportQueueBuildResult {
  int                       queued_count_  = 0;
  int                       skipped_count_ = 0;
  QString                   first_error_{};
  std::vector<ExportTarget> queued_targets_{};
};

}  // namespace alcedo::ui
