//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/stats_engine.hpp"

#include <QLocale>
#include <QSettings>
#include <optional>
#include <string>
#include <vector>

#include "sleeve/sleeve_filter/filter_factory.hpp"
#include "storage/store/semantic/semantic_label_config.hpp"
#include "ui/alcedo_main/album_backend/stats_engine.hpp"
#include "ui/alcedo_main/album_backend/project_module.hpp"
#include "ui/alcedo_main/album_backend/library_module.hpp"
#include "ui/alcedo_main/album_backend/folder_controller.hpp"
#include "ui/alcedo_main/album_backend/search_controller.hpp"
#include "ui/alcedo_main/album_backend/semantic_generation_controller.hpp"
#include "ui/alcedo_main/album_backend/path_utils.hpp"

namespace alcedo::ui {

#define PL_TEXT(text, ...)                     \
  i18n::MakeLocalizedText(ALCEDO_I18N_CONTEXT, \
                          QT_TRANSLATE_NOOP(ALCEDO_I18N_CONTEXT, text) __VA_OPT__(, ) __VA_ARGS__)

namespace {
auto ToStatsRows(const std::vector<alcedo::StatsBucket>& buckets, bool uppercase_labels = false,
                 bool semantic_labels = false) -> QVariantList {
  QString code =
      QSettings{}.value(QStringLiteral("ui/language"), QStringLiteral("system")).toString();
  if (code.compare(QStringLiteral("system"), Qt::CaseInsensitive) == 0) {
    code = QLocale::system().bcp47Name();
  }
  const auto   label_language = code.startsWith(QStringLiteral("zh"), Qt::CaseInsensitive)
                                    ? SemanticLabelLanguage::kChinese
                                    : SemanticLabelLanguage::kEnglish;
  QVariantList rows;
  rows.reserve(static_cast<qsizetype>(buckets.size()));
  for (const auto& bucket : buckets) {
    QString label =
        bucket.label_.empty() ? PL_TEXT("(unknown)").Render()
        : semantic_labels
            ? QString::fromUtf8(SemanticLabelDisplayText(bucket.label_, label_language).c_str())
            : QString::fromUtf8(bucket.label_.c_str());
    if (uppercase_labels) {
      label = label.toUpper();
    }
    rows.push_back(QVariantMap{{"label", label}, {"count", bucket.count_}});
  }
  return rows;
}

auto SearchCategoryLabel(const QString& category) -> QString {
  if (category == u"camera") {
    return PL_TEXT("Camera").Render();
  }
  if (category == u"date") {
    return PL_TEXT("Date").Render();
  }
  if (category == u"lens") {
    return PL_TEXT("Lens").Render();
  }
  if (category == u"label") {
    return PL_TEXT("Label").Render();
  }
  return PL_TEXT("Metadata").Render();
}

void AppendRecommendationRows(QVariantList& out, const QVariantList& buckets,
                              const QString& category, int limit) {
  for (const auto& bucket : buckets) {
    if (out.size() >= limit) {
      return;
    }
    const auto row   = bucket.toMap();
    const auto label = row.value(QStringLiteral("label")).toString();
    if (label.isEmpty() || label == PL_TEXT("(unknown)").Render()) {
      continue;
    }
    out.push_back(QVariantMap{{"category", category},
                              {"categoryLabel", SearchCategoryLabel(category)},
                              {"label", label},
                              {"query", label},
                              {"count", row.value(QStringLiteral("count")).toInt()}});
  }
}
}  // namespace

StatsEngine::StatsEngine(ProjectModule* project, LibraryModule* library,
                         FolderController* folders, QObject* parent)
    : QObject(parent), project_(project), library_(library), folders_(folders) {}

void StatsEngine::BindCollaborators(SearchController* search,
                                    SemanticGenerationController* semantic) {
  search_ = search;
  semantic_ = semantic;
}

void StatsEngine::ToggleStatsFilter(const QString& category, const QString& label) {
  ToggleFilter(category, label);
  // The grid, the groups, and the statistics apply the same merged predicate in one read.
  library_->RequestLibraryRefresh();
  emit StatsFilterChanged();
}

void StatsEngine::ClearStatsFilter() {
  ClearFilters();
  library_->RequestLibraryRefresh();
  emit StatsFilterChanged();
}

void StatsEngine::RebuildThumbnailView() { library_->RequestLibraryRefresh(); }

bool StatsEngine::LoadMoreThumbnailView() { return library_->LoadMoreThumbnails(); }

void StatsEngine::RefreshStats() { library_->RequestLibraryRefresh(); }

void StatsEngine::ClearStats() {
  date_stats_.clear();
  camera_stats_.clear();
  lens_stats_.clear();
  label_stats_.clear();
  rating_stats_.clear();
  import_date_stats_.clear();
  color_label_counts_.clear();
  photo_flag_counts_ = {};
  total_photo_count_ = 0;
  emit StatsChanged();
}

auto StatsEngine::ActiveSemanticModelKey() const -> std::string {
  return semantic_ ? semantic_->ActiveModelKey() : std::string{};
}

void StatsEngine::ApplyFolderStats(const AlbumStatsView& stats, bool emit_changed) {
  total_photo_count_ = stats.total_photo_count_;
  date_stats_        = ToStatsRows(stats.date_stats_);
  camera_stats_      = ToStatsRows(stats.camera_stats_);
  lens_stats_        = ToStatsRows(stats.lens_stats_);
  label_stats_       = ToStatsRows(stats.label_stats_, true, true);
  rating_stats_      = ToStatsRows(stats.rating_stats_);
  import_date_stats_ = ToStatsRows(stats.import_date_stats_);
  color_label_counts_.clear();
  color_label_counts_.reserve(kColorLabelCount);
  for (const int count : stats.color_label_counts_) {
    color_label_counts_.push_back(count);
  }
  photo_flag_counts_ = stats.photo_flag_counts_;
  if (emit_changed) {
    emit StatsChanged();
  }
}

auto StatsEngine::MakeThumbMap(const AlbumItem& image, int index) const -> QVariantMap {
  const QString aperture = image.aperture > 0.0 ? QString::number(image.aperture, 'f', 1) : "--";
  const QString focal =
      image.focal_length > 0.0 ? QString::number(image.focal_length, 'f', 0) : "--";

  return QVariantMap{
      {"elementId", static_cast<uint>(image.element_id)},
      {"fileId", static_cast<uint>(image.file_id)},
      {"imageId", static_cast<uint>(image.image_id)},
      {"folderId", static_cast<uint>(image.folder_id)},
      {"scopeType", image.scope_type},
      {"fileName", image.file_name.isEmpty() ? PL_TEXT("(unnamed)").Render() : image.file_name},
      {"cameraModel",
       image.camera_model.isEmpty() ? PL_TEXT("Unknown").Render() : image.camera_model},
      {"extension", image.extension.isEmpty() ? "--" : image.extension},
      {"iso", image.iso},
      {"aperture", aperture},
      {"focalLength", focal},
      {"captureDate",
       image.capture_date.isValid() ? image.capture_date.toString("yyyy-MM-dd") : "--"},
      {"rating", image.rating},
      {"colorLabels", static_cast<int>(image.color_labels)},
      {"deleteMark", image.photo_flag == PhotoFlag::kMarkedForDeletion},
      {"photoFlag", static_cast<int>(image.photo_flag)},
      {"tags", image.tags},
      {"accent", image.accent.isEmpty() ? album_util::AccentForIndex(static_cast<size_t>(index))
                                        : image.accent},
      {"thumbUrl", image.thumb_url},
      {"thumbLoading", image.thumb_loading},
      {"thumbMissingSource", image.thumb_missing_source},
      {"thumbErrorText", image.thumb_error_text}};
}

auto StatsEngine::BuildSearchRecommendations(int limit) const -> QVariantList {
  QVariantList rows;
  if (limit <= 0) {
    return rows;
  }
  rows.reserve(limit);
  AppendRecommendationRows(rows, camera_stats_, QStringLiteral("camera"), limit);
  AppendRecommendationRows(rows, date_stats_, QStringLiteral("date"), limit);
  AppendRecommendationRows(rows, lens_stats_, QStringLiteral("lens"), limit);
  AppendRecommendationRows(rows, label_stats_, QStringLiteral("label"), limit);
  return rows;
}

void StatsEngine::ToggleFilter(const QString& category, const QString& label) {
  if (category == u"date") {
    filter_date_ = (filter_date_ == label) ? QString{} : label;
  } else if (category == u"camera") {
    filter_camera_ = (filter_camera_ == label) ? QString{} : label;
  } else if (category == u"lens") {
    filter_lens_ = (filter_lens_ == label) ? QString{} : label;
  } else if (category == u"label") {
    filter_label_ = (filter_label_ == label) ? QString{} : label;
  } else if (category == u"rating") {
    filter_rating_ = (filter_rating_ == label) ? QString{} : label;
  } else if (category == u"import") {
    filter_import_date_ = (filter_import_date_ == label) ? QString{} : label;
  } else if (category == u"colorLabel") {
    bool       ok   = false;
    const auto code = ColorLabelFromIndex(label.toInt(&ok));
    if (!ok || !code.has_value()) {
      return;
    }
    filter_color_label_ = filter_color_label_ == code ? std::optional<ColorLabel>{} : code;
  } else if (category == u"photoFlag" || category == u"deleted") {
    bool       valid = false;
    const auto flag  = category == u"deleted" ? std::optional{PhotoFlag::kMarkedForDeletion}
                                              : PhotoFlagFromCode(label.toInt(&valid));
    if (flag && (valid || category == u"deleted")) {
      filter_photo_flag_ = filter_photo_flag_ == flag ? std::nullopt : flag;
    }
  }
}

auto StatsEngine::PhotoFlagCounts() const -> QVariantList {
  QVariantList counts;
  for (const int count : photo_flag_counts_) {
    counts.push_back(count);
  }
  return counts;
}

void StatsEngine::ClearFilters() {
  filter_date_.clear();
  filter_camera_.clear();
  filter_lens_.clear();
  filter_label_.clear();
  filter_rating_.clear();
  filter_import_date_.clear();
  filter_color_label_.reset();
  filter_photo_flag_.reset();
}

bool StatsEngine::HasActiveFilter() const {
  return !filter_date_.isEmpty() || !filter_camera_.isEmpty() || !filter_lens_.isEmpty() ||
         !filter_label_.isEmpty() || !filter_rating_.isEmpty() || !filter_import_date_.isEmpty() ||
         filter_color_label_.has_value() || filter_photo_flag_.has_value();
}

auto StatsEngine::BuildStatsFilterNode() const -> std::optional<FilterNode> {
  std::vector<FilterNode> children;

  if (!filter_date_.isEmpty()) {
    if (filter_date_ == PL_TEXT("(unknown)").Render()) {
      children.push_back(sleeve_filter::BuildCaptureDateUnknownFilter());
    } else {
      children.push_back(
          sleeve_filter::BuildCaptureDateBucketFilter(filter_date_.toStdWString()));
    }
  }

  if (!filter_camera_.isEmpty()) {
    children.push_back(
        sleeve_filter::BuildCameraModelBucketFilter(filter_camera_.toStdWString()));
  }

  if (!filter_lens_.isEmpty()) {
    children.push_back(sleeve_filter::BuildLensBucketFilter(filter_lens_.toStdWString()));
  }

  if (!filter_label_.isEmpty()) {
    const auto active_model_key = semantic_ ? semantic_->ActiveModelKey() : std::string{};
    // The bar shows the translated text of the stored key; StoredSemanticLabel maps a
    // translated text back to that key (a label outside the taxonomy stays its own key).
    const auto label_key        = StoredSemanticLabel(filter_label_.toUtf8().toStdString());
    children.push_back(sleeve_filter::BuildSemanticLabelBucketFilter(active_model_key, label_key));
  }

  if (!filter_rating_.isEmpty()) {
    children.push_back(sleeve_filter::BuildRatingBucketFilter(filter_rating_.toStdWString()));
  }

  if (!filter_import_date_.isEmpty()) {
    if (filter_import_date_ == PL_TEXT("(unknown)").Render()) {
      children.push_back(sleeve_filter::BuildImportDateUnknownFilter());
    } else {
      children.push_back(sleeve_filter::BuildImportDateBucketFilter(
          filter_import_date_.toStdWString(), CurrentLocalDayTimeZone()));
    }
  }

  if (filter_color_label_.has_value()) {
    children.push_back(sleeve_filter::BuildColorLabelFilter(*filter_color_label_));
  }

  if (filter_photo_flag_) {
    children.push_back(sleeve_filter::BuildPhotoFlagFilter(*filter_photo_flag_));
  }

  if (children.empty()) {
    return std::nullopt;
  }
  return FilterNode{FilterNode::Type::Logical, FilterOp::AND, std::move(children), std::nullopt,
                    std::nullopt};
}

bool StatsEngine::MatchesActiveFilters(const AlbumItem& image) const {
  if (!HasActiveFilter()) return true;

  if (!filter_date_.isEmpty()) {
    const QString imageDate =
        image.capture_date.isValid() ? image.capture_date.toString("yyyy-MM-dd") : QString{};
    if (filter_date_ == PL_TEXT("(unknown)").Render()) {
      if (image.capture_date.isValid()) return false;
    } else {
      if (imageDate != filter_date_) return false;
    }
  }

  if (!filter_camera_.isEmpty()) {
    if (filter_camera_ == PL_TEXT("(unknown)").Render()) {
      if (!image.camera_model.isEmpty()) return false;
    } else {
      if (image.camera_model != filter_camera_) return false;
    }
  }

  if (!filter_lens_.isEmpty()) {
    if (filter_lens_ == PL_TEXT("(unknown)").Render()) {
      if (!image.lens.isEmpty()) return false;
    } else {
      if (image.lens != filter_lens_) return false;
    }
  }

  if (!filter_label_.isEmpty()) {
    if (!image.tags.contains(filter_label_, Qt::CaseInsensitive)) return false;
  }

  if (!filter_rating_.isEmpty()) {
    bool ok        = false;
    int  filterVal = filter_rating_.toInt(&ok);
    if (ok && image.rating != filterVal) return false;
  }

  if (filter_color_label_.has_value() &&
      !HasColorLabel(image.color_labels, *filter_color_label_)) {
    return false;
  }

  if (filter_photo_flag_ && image.photo_flag != *filter_photo_flag_) {
    return false;
  }

  return true;
}

}  // namespace alcedo::ui

#undef PL_TEXT
