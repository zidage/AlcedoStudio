//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/library_module.hpp"

#include <QDate>
#include <QDateTime>
#include <QInputDialog>
#include <QSettings>
#include <QTimeZone>
#include <algorithm>
#include <cstddef>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>

#include "app/project_service.hpp"
#include "image/image.hpp"
#include "sleeve/sleeve_filter/filter_combo.hpp"
#include "sleeve/storage.hpp"
#include "ui/alcedo_main/album_backend/folder_controller.hpp"
#include "ui/alcedo_main/album_backend/path_utils.hpp"
#include "ui/alcedo_main/album_backend/project_module.hpp"
#include "ui/alcedo_main/album_backend/search_controller.hpp"
#include "ui/alcedo_main/album_backend/semantic_generation_controller.hpp"
#include "ui/alcedo_main/album_backend/stats_engine.hpp"
#include "utils/diagnostics/app_logging.hpp"
#include "utils/string/convert.hpp"

namespace alcedo::ui {

using namespace album_util;
#define PL_TEXT(text, ...)                     \
  i18n::MakeLocalizedText(ALCEDO_I18N_CONTEXT, \
                          QT_TRANSLATE_NOOP(ALCEDO_I18N_CONTEXT, text) __VA_OPT__(, ) __VA_ARGS__)

namespace {
constexpr size_t kAlbumMetadataPageSize  = 1000;
constexpr size_t kSearchMetadataPageSize = 120;
/// Occurrence pages that a grouped view keeps loaded near its viewport.
constexpr size_t kMaxRetainedSectionPages = 3;

auto FormatCacheSize(size_t bytes) -> QString {
  if (bytes == 0) {
    return QStringLiteral("0 KiB");
  }
  if (bytes < 1024) {
    return QStringLiteral("< 1 KiB");
  }
  static constexpr const char* kUnits[] = {"KiB", "MiB", "GiB", "TiB"};
  double value = static_cast<double>(bytes) / 1024.0;
  int unit_idx = 0;
  while (value >= 1024.0 && unit_idx < 3) {
    value /= 1024.0;
    ++unit_idx;
  }
  const int decimals = value >= 10.0 ? 1 : 2;
  return QStringLiteral("%1 %2").arg(value, 0, 'f', decimals).arg(QLatin1String(kUnits[unit_idx]));
}

class ThumbnailModelLoadingGuard {
 public:
  explicit ThumbnailModelLoadingGuard(AlbumThumbnailModel& model) : model_(model) {
    model_.setLoading(true);
  }
  ~ThumbnailModelLoadingGuard() { model_.setLoading(false); }
  ThumbnailModelLoadingGuard(const ThumbnailModelLoadingGuard&) = delete;
  ThumbnailModelLoadingGuard& operator=(const ThumbnailModelLoadingGuard&) = delete;
 private:
  AlbumThumbnailModel& model_;
};
}  // namespace

LibraryModule::LibraryModule(ProjectModule* project, QObject* parent)
    : QObject(parent),
      project_(project),
      thumbs_(*this),
      query_worker_(std::make_unique<SearchRequestWorker>()) {
  LoadThumbnailDiskCacheSettings();
  connect(&selection_, &LibrarySelection::SelectionChanged, this,
          [this]() { ScheduleSelectionMarksRead(); });
}

LibraryModule::~LibraryModule() { query_worker_.reset(); }

void LibraryModule::BindCollaborators(FolderController* folders, SearchController* search,
                                       StatsEngine* stats) {
  folders_ = folders;
  search_ = search;
  stats_ = stats;
}

void LibraryModule::SetDisplayWindow(QWindow* window) {
  QObject::disconnect(display_connection_);
  display_source_ = window != nullptr ? WindowDisplayDestination::ForWindow(window) : nullptr;
  if (display_source_ != nullptr) {
    display_connection_ = connect(display_source_, &WindowDisplayDestination::DestinationChanged,
                                  this, &LibraryModule::ApplyDisplayDestination);
  }
  ApplyDisplayDestination();
}

void LibraryModule::ApplyDisplayDestination() {
  SetDisplayDestination(display_source_ != nullptr ? display_source_->Destination() : nullptr);
}

void LibraryModule::SetDisplayDestination(std::shared_ptr<const DisplayDestination> destination) {
  thumbs_.SetDisplayDestination(std::move(destination));
  // Search previews can show a tier that no library row shows.
  if (search_ != nullptr) {
    search_->RepublishSearchPreviewThumbnails();
  }
}

void LibraryModule::SetSemanticLabelProvider(
    std::function<QString(sl_element_id_t)> provider) {
  semantic_label_provider_ = std::move(provider);
}

void LibraryModule::NotifyThumbnailsChanged() {
  emit ThumbnailsChanged();
  emit thumbnailsChanged();
}

void LibraryModule::NotifyCountsChanged() { emit CountsChanged(); }

void LibraryModule::EmitThumbnailUpdated(uint elementId, const QString& thumbUrl, bool loading,
                                         bool missingSource, const QString& errorText) {
  emit ThumbnailUpdated(elementId, thumbUrl, loading, missingSource, errorText);
  emit thumbnailUpdated(elementId, thumbUrl, loading, missingSource, errorText);
}


int LibraryModule::TotalCount() const {
  return static_cast<int>(
      std::min<size_t>(view_state_.total_count_, std::numeric_limits<int>::max()));
}

QVariantList LibraryModule::Thumbnails() const {
  QVariantList rows;
  rows.reserve(static_cast<qsizetype>(thumbnail_model_.items().size()));
  int index = 0;
  for (const AlbumItem& image : thumbnail_model_.items()) {
    rows.push_back(stats_->MakeThumbMap(image, index++));
  }
  return rows;
}

// ── Q_INVOKABLE: Folder delegation ──────────────────────────────────────────


void LibraryModule::SetThumbnailVisible(uint elementId, uint imageId, bool visible, uint maxEdge) {
  thumbs().SetThumbnailVisible(elementId, imageId, visible, maxEdge);
}


void LibraryModule::SetThumbnailCacheHint(uint visibleCells, uint maxEdge) {
  auto thumb_svc = project_->handler().thumbnail_service();
  if (!thumb_svc) {
    return;
  }

  // Cache by count, but cap high-resolution tiers aggressively because
  // thumbnails are stored as float RGBA ImageBuffers before QML conversion.
  const uint32_t scroll_buffer = std::max<uint32_t>(visibleCells * 3, visibleCells + 4);
  uint32_t       tier_cap      = 96;
  if (maxEdge > 1024) {
    tier_cap = 8;
  } else if (maxEdge > 512) {
    tier_cap = 16;
  } else if (maxEdge > 256) {
    tier_cap = 48;
  }
  const uint32_t desired = std::clamp<uint32_t>(scroll_buffer, 4, tier_cap);
  try {
    thumb_svc->ResizeCache(desired);
  } catch (...) {
  }
}


bool LibraryModule::LoadMoreThumbnails() {
  if (refresh_in_flight_ || page_in_flight_ || !thumbnail_model_.hasMore() || !accepted_input_) {
    return false;
  }
  if (accepted_options_.group_field_ != AlbumGroupField::kNone) {
    // Grouped mode: the page after the last loaded page.
    const auto next = section_model_.LoadedEnd();
    if (next >= occurrence_count_) {
      return false;
    }
    requested_begin_ = next;
    requested_end_   = std::min(occurrence_count_, next + accepted_input_->page_size_);
    SubmitPage(next);
    return true;
  }
  SubmitPage(loaded_occurrence_end_);
  return true;
}

bool LibraryModule::LoadThumbnailsThroughIndex(int index) {
  if (index < 0) {
    return false;
  }
  load_through_ = std::max<int64_t>(load_through_, index);
  if (accepted_options_.group_field_ != AlbumGroupField::kNone) {
    // Grouped mode: load the page that holds the occurrence, not every earlier page.
    if (accepted_input_ && index < occurrence_count_) {
      const auto page  = accepted_input_->page_size_;
      requested_begin_ = (index / page) * page;
      requested_end_   = std::min(occurrence_count_, requested_begin_ + page);
      ContinuePaging();
      return true;
    }
    return false;
  }
  if (loaded_occurrence_end_ > index) {
    return false;
  }
  return LoadMoreThumbnails();
}

void LibraryModule::SelectAllInCurrentView() {
  if (refresh_in_flight_) {
    // The ids must come from the result that the next refresh accepts.
    RunAfterRefresh([this]() { SelectAllInCurrentView(); });
    return;
  }
  auto input = occurrence_count_ > 0 ? AcceptedReadInput({}) : nullptr;
  if (!input) {
    query_worker_->Invalidate(SearchRequestKind::kSelectAll);
    selection_.Clear();
    return;
  }
  // Every occurrence: all unique files of the query, also those of collapsed groups.
  const int64_t occurrence_end = occurrence_count_;
  query_worker_->Submit(SearchRequestKind::kSelectAll, [this, input,
                                                        occurrence_end](std::uint64_t generation) {
    std::vector<LibrarySelection::SelectedImage> images;
    QString                                      error;
    try {
      const auto filter = MergeFilterNodes(input->stats_filter_, input->search_.filter_);
      const auto ids    = input->browse_->ReadAlbumFileIds(input->Scope(), filter, input->options_,
                                                           input->active_model_key_, 0, occurrence_end,
                                                           input->search_.semantic_query_);
      // Ids and names from typed columns, no thumbnail metadata.
      const auto rows = input->browse_->ReadAlbumFileRows(ids);
      images.reserve(rows.size());
      for (const auto& row : rows) {
        images.push_back(LibrarySelection::SelectedImage{
            row.file_id_, row.image_id_, QString::fromUtf8(row.file_name_.c_str()), false});
      }
    } catch (const std::exception& e) {
      error = QString::fromUtf8(e.what());
    }
    QMetaObject::invokeMethod(
        this,
        [this, generation, images = std::move(images), error]() mutable {
          if (!query_worker_->IsCurrent(SearchRequestKind::kSelectAll, generation)) {
            return;
          }
          if (!error.isEmpty()) {
            SetQueryError(error);
            return;
          }
          if (refresh_in_flight_) {
            // A refresh started after this read: its result may hide some of these photos.
            RunAfterRefresh([this]() { SelectAllInCurrentView(); });
            return;
          }
          selection_.Replace(std::move(images));
        },
        Qt::QueuedConnection);
  });
}

// ── Q_INVOKABLE: Project I/O ────────────────────────────────────────────────


void LibraryModule::ReloadFolderTree(const std::filesystem::path& preferredFolderPath) {
  auto proj = project_->handler().project();
  if (!proj) {
    folders_->ClearState();
    if (folders_) emit folders_->FoldersChanged();
    if (folders_) emit folders_->FolderSelectionChanged();
    if (folders_) emit folders_->folderSelectionChanged();
    return;
  }

  auto browse = proj->GetAlbumBrowseService();
  if (!browse) {
    return;
  }

  folders_->ReloadTree(preferredFolderPath);
}

void LibraryModule::ReloadCurrentFolder() { RequestLibraryRefresh(); }

bool LibraryModule::LoadThumbnailWindow(const std::optional<FilterNode>& /*statsFilter*/,
                                        bool reset) {
  if (reset) {
    RequestLibraryRefresh();
    return true;
  }
  return LoadMoreThumbnails();
}

void LibraryModule::ResetThumbnailWindow() {
  thumbs().ReleaseVisibleThumbnailPins();
  view_state_.all_images_.clear();
  view_state_.total_count_ = 0;
  occurrence_count_        = 0;
  loaded_occurrence_end_   = 0;
  load_through_            = -1;
  accepted_input_.reset();
  thumbnail_model_.resetModel({}, 0);
  section_model_.Clear();
  emit CountsChanged();
}

// ── Library query ───────────────────────────────────────────────────────────

auto CurrentLocalDayTimeZone() -> std::string {
  return QTimeZone::systemTimeZoneId().toStdString();
}

auto InspectorFieldName(AlbumSortField field) -> QString {
  switch (field) {
    case AlbumSortField::kCaptureTime:
      return QStringLiteral("date");
    case AlbumSortField::kImportTime:
      return QStringLiteral("import");
    case AlbumSortField::kCameraModel:
      return QStringLiteral("camera");
    case AlbumSortField::kLens:
      return QStringLiteral("lens");
    case AlbumSortField::kRating:
      return QStringLiteral("rating");
    case AlbumSortField::kLabels:
      return QStringLiteral("label");
    case AlbumSortField::kEditTime:
      return QStringLiteral("edited");
    case AlbumSortField::kNone:
      break;
  }
  return {};
}

auto InspectorFieldName(AlbumGroupField field) -> QString {
  switch (field) {
    case AlbumGroupField::kCaptureDay:
      return QStringLiteral("date");
    case AlbumGroupField::kImportDay:
      return QStringLiteral("import");
    case AlbumGroupField::kCameraModel:
      return QStringLiteral("camera");
    case AlbumGroupField::kLens:
      return QStringLiteral("lens");
    case AlbumGroupField::kRating:
      return QStringLiteral("rating");
    case AlbumGroupField::kLabels:
      return QStringLiteral("label");
    case AlbumGroupField::kEditDay:
      return QStringLiteral("edited");
    case AlbumGroupField::kNone:
      break;
  }
  return {};
}

namespace {

auto SortFieldFromName(const QString& name) -> std::optional<AlbumSortField> {
  for (const auto field :
       {AlbumSortField::kCaptureTime, AlbumSortField::kImportTime, AlbumSortField::kCameraModel,
        AlbumSortField::kLens, AlbumSortField::kRating, AlbumSortField::kLabels,
        AlbumSortField::kEditTime}) {
    if (InspectorFieldName(field) == name) {
      return field;
    }
  }
  return std::nullopt;
}

auto GroupFieldFromName(const QString& name) -> std::optional<AlbumGroupField> {
  for (const auto field :
       {AlbumGroupField::kCaptureDay, AlbumGroupField::kImportDay, AlbumGroupField::kCameraModel,
        AlbumGroupField::kLens, AlbumGroupField::kRating, AlbumGroupField::kLabels,
        AlbumGroupField::kEditDay}) {
    if (InspectorFieldName(field) == name) {
      return field;
    }
  }
  return std::nullopt;
}

/// Runs on the query worker: the pending search WHERE build, then one library read.
/// Fill output.row_display_ for the rows of output.result_ on the query worker: the image pool
/// fields that SQL does not return and the semantic label text. A cold image pool reads each
/// Image from the database, so doing this on the UI thread stalled the window for large folders.
void ReadRowDisplayValues(const LibraryQueryInput& input, LibraryQueryOutput& output) {
  const auto& rows = output.result_.rows_;
  output.row_display_.assign(rows.size(), AlbumItem{});
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto& row     = rows[i].photo_;
    auto&       display = output.row_display_[i];
    if (row.file_id_ == 0 || row.image_id_ == 0) {
      continue;
    }
    if (input.image_pool_) {
      try {
        input.image_pool_->Read<void>(row.image_id_, [&display](std::shared_ptr<Image> image) {
          if (!image) return;
          if (!image->image_path_.empty()) {
            display.extension = ExtensionUpper(image->image_path_);
          }
          const auto& exif     = image->exif_display_;
          display.iso          = static_cast<int>(exif.iso_);
          display.aperture     = static_cast<double>(exif.aperture_);
          display.focal_length = static_cast<double>(exif.focal_);
          display.is_hdr       = exif.is_hdr_;
          // The stored dimensions are those of the oriented image (see
          // SetDisplayDimensionsFromLibRaw and PopulateRasterDimensionsFromHeader).
          if (exif.width_ > 0 && exif.height_ > 0) {
            display.aspect_ratio =
                static_cast<double>(exif.width_) / static_cast<double>(exif.height_);
          }
        });
      } catch (...) {
      }
    }
    if (input.storage_ && !input.active_model_key_.empty()) {
      try {
        display.tags = ReadSemanticLabelDisplayText(*input.storage_, row.file_id_,
                                                    input.active_model_key_,
                                                    input.label_language_);
      } catch (...) {
      }
    }
  }
}

// A calendar lists dates that match the other filters. Only omit its own
// Inspector bucket. A date in the search expression must still restrict the list.
void ReadCalendarChoices(const LibraryQueryInput& input, LibraryQueryOutput& output) {
  if (!input.stats_filter_ || !output.result_.statistics_) {
    return;
  }
  for (const auto dimension : {StatsDimensionId::kCaptureDate, StatsDimensionId::kImportDay}) {
    const auto& children = input.stats_filter_->children_;
    const auto selected = std::find_if(children.begin(), children.end(), [dimension](const auto& n) {
      return n.stats_bucket_ && n.stats_bucket_->dimension == dimension;
    });
    if (selected == children.end()) {
      continue;
    }
    std::optional<FilterNode> others;
    if (children.size() > 1) {
      others = input.stats_filter_;
      others->children_.erase(others->children_.begin() + (selected - children.begin()));
    }
    auto choices = input.browse_->ReadAlbumQuery(
        input.Scope(), MergeFilterNodes(others, output.search_filter_), input.options_,
        input.active_model_key_, AlbumQueryRead{.read_statistics_ = true}, output.semantic_query_);
    auto& stats = output.result_.statistics_.value();
    if (dimension == StatsDimensionId::kCaptureDate) {
      stats.date_stats_ = std::move(choices.statistics_.value().date_stats_);
    } else {
      stats.import_date_stats_ = std::move(choices.statistics_.value().import_date_stats_);
    }
  }
}

auto RunLibraryQuery(const LibraryQueryInput& input) -> LibraryQueryOutput {
  LibraryQueryOutput output;
  try {
    output.search_filter_  = input.search_.filter_;
    output.semantic_query_ = input.search_.semantic_query_;
    if (input.search_.pending_text_.has_value()) {
      if (!input.filter_service_) {
        throw std::runtime_error("Search requires the project filter service.");
      }
      output.search_filter_ = input.filter_service_->BuildFuzzySearchWhere(
          *input.search_.pending_text_, input.search_.field_mask_);
    }
    if (input.search_.semantic_text_.has_value()) {
      // The only library path that reaches the semantic provider. A failure is the error of
      // this read: the search does not change to field search.
      if (!input.filter_service_) {
        throw std::runtime_error("Search requires the project filter service.");
      }
      output.semantic_query_ =
          input.filter_service_->EmbedSemanticQuery(*input.search_.semantic_text_);
    }
    output.result_ = input.browse_->ReadAlbumQuery(
        input.Scope(), MergeFilterNodes(input.stats_filter_, output.search_filter_), input.options_,
        input.active_model_key_, input.read_, output.semantic_query_);
    ReadCalendarChoices(input, output);
    ReadRowDisplayValues(input, output);
  } catch (const std::exception& e) {
    output.error_ = QString::fromUtf8(e.what());
  } catch (...) {
    output.error_ = QStringLiteral("Unknown library query error.");
  }
  return output;
}

auto GroupKeyFromTitle(AlbumGroupField field, const QString& title, bool unknown)
    -> std::optional<AlbumGroupKey> {
  if (field == AlbumGroupField::kNone) {
    return std::nullopt;
  }
  if (unknown) {
    return AlbumGroupKey{std::monostate{}};
  }
  if (title.isEmpty()) {
    return std::nullopt;
  }
  if (field == AlbumGroupField::kRating) {
    bool       ok    = false;
    const auto value = title.toLongLong(&ok);
    return ok ? std::optional<AlbumGroupKey>(AlbumGroupKey{static_cast<int64_t>(value)})
              : std::nullopt;
  }
  return AlbumGroupKey{title.toStdString()};
}

/// True when @p node is a stats bucket of @p dimension.
auto IsStatsBucketOf(const FilterNode& node, StatsDimensionId dimension) -> bool {
  return node.stats_bucket_.has_value() && node.stats_bucket_->dimension == dimension;
}

/// True when @p node has a condition on the rating (a typed condition or a rating bucket).
auto FilterReadsRating(const FilterNode& node) -> bool {
  if (node.condition_.has_value() && node.condition_->field_ == FilterField::Rating) {
    return true;
  }
  if (IsStatsBucketOf(node, StatsDimensionId::kRating)) {
    return true;
  }
  return std::any_of(node.children_.begin(), node.children_.end(),
                     [](const FilterNode& child) { return FilterReadsRating(child); });
}

/// True when @p node reads a library mark (a color label or Delete mark bucket).
auto FilterReadsMarks(const FilterNode& node) -> bool {
  if (IsStatsBucketOf(node, StatsDimensionId::kColorLabel) ||
      IsStatsBucketOf(node, StatsDimensionId::kDeleteMark)) {
    return true;
  }
  return std::any_of(node.children_.begin(), node.children_.end(),
                     [](const FilterNode& child) { return FilterReadsMarks(child); });
}

auto OptionsReadRating(const AlbumQueryOptions& options) -> bool {
  return options.sort_field_ == AlbumSortField::kRating ||
         options.group_field_ == AlbumGroupField::kRating;
}

auto SamePresentation(const AlbumQueryOptions& left, const AlbumQueryOptions& right) -> bool {
  return left.sort_field_ == right.sort_field_ && left.sort_direction_ == right.sort_direction_ &&
         left.group_field_ == right.group_field_;
}

}  // namespace

auto LibraryModule::RequestedOptions() const -> AlbumQueryOptions {
  return pending_options_.value_or(accepted_options_);
}

void LibraryModule::ToggleInspectorSort(const QString& field, bool descending) {
  const auto sort_field = SortFieldFromName(field);
  if (!sort_field.has_value()) {
    SetQueryError(PL_TEXT("Unknown sort field: %1", field).Render());
    return;
  }
  auto       options   = RequestedOptions();
  const auto direction = descending ? SortDirection::kDescending : SortDirection::kAscending;
  if (options.sort_field_ == *sort_field && options.sort_direction_ == direction) {
    options.sort_field_     = AlbumSortField::kNone;
    options.sort_direction_ = SortDirection::kAscending;
  } else {
    options.sort_field_     = *sort_field;
    options.sort_direction_ = direction;
  }
  pending_options_ = options;
  RequestLibraryRefresh();
}

void LibraryModule::SetInspectorGrouping(const QString& field, bool enabled) {
  const auto group_field = GroupFieldFromName(field);
  if (!group_field.has_value()) {
    SetQueryError(PL_TEXT("Unknown group field: %1", field).Render());
    return;
  }
  auto options = RequestedOptions();
  if (enabled) {
    options.group_field_ = *group_field;
  } else if (options.group_field_ == *group_field) {
    options.group_field_ = AlbumGroupField::kNone;
  } else {
    return;
  }
  pending_options_ = options;
  RequestLibraryRefresh();
}

void LibraryModule::RetryLibraryQuery() { RequestLibraryRefresh(); }

void LibraryModule::SetQueryError(const QString& message) {
  query_error_ = message;
  emit QueryStateChanged();
}

void LibraryModule::RunAfterRefresh(std::function<void()> action) {
  after_refresh_.push_back(std::move(action));
}

void LibraryModule::RequestLibraryRefresh() { ScheduleRefresh(RefreshKind::kReplace); }

void LibraryModule::RequestLibraryContentRefresh() { ScheduleRefresh(RefreshKind::kInPlace); }

void LibraryModule::ScheduleRefresh(RefreshKind kind) {
  const bool was_updating  = refresh_in_flight_;
  const bool was_replacing = QueryReplacing();
  refresh_in_flight_       = true;
  if (refresh_scheduled_) {
    if (kind == RefreshKind::kReplace) {
      scheduled_refresh_kind_ = RefreshKind::kReplace;
    }
    if (!was_updating || was_replacing != QueryReplacing()) {
      emit QueryStateChanged();
    }
    return;
  }
  refresh_scheduled_      = true;
  scheduled_refresh_kind_ = kind;
  if (!was_updating || was_replacing != QueryReplacing()) {
    emit QueryStateChanged();
  }
  // Combine the requests of this event loop turn: a caller that clears a filter and then
  // reloads the folder gets one read with both changes.
  QMetaObject::invokeMethod(this, [this]() { SubmitPendingRefresh(); }, Qt::QueuedConnection);
}

void LibraryModule::NoteRatingsChanged() {
  RefreshAfterColumnWrite(PresentationReadsRating());
  ScheduleSelectionMarksRead();
}

void LibraryModule::NoteMarksChanged() {
  RefreshAfterColumnWrite(PresentationReadsMarks());
  ScheduleSelectionMarksRead();
}

void LibraryModule::ScheduleSelectionMarksRead() {
  if (selection_marks_read_scheduled_) {
    return;
  }
  selection_marks_read_scheduled_ = true;
  // A rubber band drag changes the selection many times in one turn; one read follows.
  QMetaObject::invokeMethod(
      this,
      [this]() {
        selection_marks_read_scheduled_ = false;
        SubmitSelectionMarksRead();
      },
      Qt::QueuedConnection);
}

void LibraryModule::SubmitSelectionMarksRead() {
  auto       proj   = project_ ? project_->handler().project() : nullptr;
  auto       browse = proj ? proj->GetAlbumBrowseService() : nullptr;
  const auto ids    = selection_.SelectedElementIds();
  if (ids.empty() || !browse) {
    query_worker_->Invalidate(SearchRequestKind::kSelectionMarks);
    selection_marks_.Clear();
    return;
  }
  const auto revision = selection_marks_.LocalChangeRevision();
  query_worker_->Submit(SearchRequestKind::kSelectionMarks, [this, browse, ids,
                                                             revision](std::uint64_t generation) {
    std::vector<SearchResultRow> rows;
    bool                         ok = true;
    try {
      rows = browse->ReadAlbumFileRows(ids);
    } catch (const std::exception&) {
      ok = false;
    }
    QMetaObject::invokeMethod(
        this,
        [this, generation, revision, ok, rows = std::move(rows)]() {
          if (!ok || !query_worker_->IsCurrent(SearchRequestKind::kSelectionMarks, generation) ||
              selection_marks_.LocalChangeRevision() != revision) {
            return;
          }
          selection_marks_.Replace(rows);
        },
        Qt::QueuedConnection);
  });
}

auto LibraryModule::PresentationReadsMarks() const -> bool {
  if (!accepted_input_) {
    return false;
  }
  const auto& stats_filter  = accepted_input_->stats_filter_;
  const auto& search_filter = accepted_input_->search_.filter_;
  return (stats_filter.has_value() && FilterReadsMarks(*stats_filter)) ||
         (search_filter.has_value() && FilterReadsMarks(*search_filter));
}

void LibraryModule::RefreshAfterColumnWrite(bool reads_changed_column) {
  if (!accepted_input_ || reads_changed_column) {
    RequestLibraryRefresh();
    return;
  }
  if (refresh_in_flight_ || refresh_scheduled_) {
    // The refresh after the running one reads the new statistics; the rows stay.
    RequestLibraryContentRefresh();
    return;
  }
  SubmitStatisticsRead();
}

auto LibraryModule::PresentationReadsRating() const -> bool {
  if (OptionsReadRating(accepted_options_) || OptionsReadRating(RequestedOptions())) {
    return true;
  }
  if (!accepted_input_) {
    return false;
  }
  const auto& stats_filter  = accepted_input_->stats_filter_;
  const auto& search_filter = accepted_input_->search_.filter_;
  return (stats_filter.has_value() && FilterReadsRating(*stats_filter)) ||
         (search_filter.has_value() && FilterReadsRating(*search_filter));
}

void LibraryModule::SubmitStatisticsRead() {
  auto input = AcceptedReadInput(AlbumQueryRead{.read_statistics_ = true});
  if (!input) {
    return;
  }
  query_worker_->Submit(SearchRequestKind::kStatistics, [this, input](std::uint64_t generation) {
    auto output = RunLibraryQuery(*input);
    QMetaObject::invokeMethod(
        this,
        [this, generation, output = std::move(output)]() {
          if (!query_worker_->IsCurrent(SearchRequestKind::kStatistics, generation) ||
              refresh_in_flight_) {
            // A newer read of the same query, or a refresh that brings its own statistics.
            return;
          }
          if (!output.error_.isEmpty()) {
            qCWarning(alcedo::diag::libraryLog).noquote()
                << "Library statistics read failed:" << output.error_;
            SetQueryError(output.error_);
            return;
          }
          if (output.result_.statistics_.has_value()) {
            stats_->ApplyFolderStats(ToAlbumStatsView(*output.result_.statistics_), false);
            emit stats_->StatsChanged();
          }
        },
        Qt::QueuedConnection);
  });
}

void LibraryModule::SubmitPendingRefresh() {
  refresh_scheduled_   = false;
  const auto requested_kind = std::exchange(scheduled_refresh_kind_, RefreshKind::kInPlace);
  // This read sees every edit written so far.
  edit_order_stale_    = false;
  auto       proj      = project_ ? project_->handler().project() : nullptr;
  const auto folder_id = folders_ ? folders_->CurrentFolderElementId() : std::nullopt;
  auto       browse    = proj ? proj->GetAlbumBrowseService() : nullptr;
  if (!proj || !browse || !folder_id.has_value() || !search_ || !stats_) {
    // No scope: show no content and run no SQL.
    query_worker_->Invalidate(SearchRequestKind::kApply);
    query_worker_->Invalidate(SearchRequestKind::kLibraryPage);
    query_worker_->Invalidate(SearchRequestKind::kLibraryIds);
    query_worker_->Invalidate(SearchRequestKind::kEditorList);
    query_worker_->Invalidate(SearchRequestKind::kSelectAll);
    query_worker_->Invalidate(SearchRequestKind::kStatistics);
    ResetThumbnailWindow();
    // No list: no photo stays selected for a batch action.
    selection_.Clear();
    if (stats_) {
      stats_->ClearStats();
    }
    pending_options_.reset();
    after_refresh_.clear();
    refresh_in_flight_   = false;
    unpublished_replace_ = false;
    query_error_.clear();
    emit QueryStateChanged();
    return;
  }

  auto input                            = std::make_shared<LibraryQueryInput>();
  input->folder_id_                     = folder_id.value();
  // The Library row of the Collections tree reads the photos directly in the root (#1078).
  input->library_root_ =
      folder_id.value() == kLibraryRootFolderId && folders_->LibraryRootSelected();
  input->stats_filter_                  = stats_->BuildStatsFilterNode();
  input->search_                        = search_->LibrarySearch();
  input->options_                       = RequestedOptions();
  input->options_.local_day_time_zone_  = CurrentLocalDayTimeZone();
  input->active_model_key_              = stats_->ActiveSemanticModelKey();
  input->page_size_                     = static_cast<int64_t>(
      input->search_.pending_text_.has_value() || input->search_.semantic_text_.has_value() ||
              input->search_.filter_.has_value() || input->search_.semantic_query_.has_value()
          ? kSearchMetadataPageSize
          : kAlbumMetadataPageSize);
  // The match ids keep the selection inside the accepted result (PruneSelectionToResult).
  input->read_ = AlbumQueryRead{.offset_              = 0,
                                .limit_               = input->page_size_,
                                .read_groups_         = true,
                                .read_statistics_     = true,
                                .read_match_file_ids_ = true};
  input->browse_         = std::move(browse);
  input->filter_service_ = proj->GetSleeveFilterService();
  input->image_pool_     = proj->GetImagePoolService();
  input->storage_        = proj->GetStorage();
  input->label_language_ = CurrentUiSemanticLabelLanguage();

  // In place only for the same query: the same scope, presentation, and semantic model, no
  // pending search text, and no query change that a superseded read carried. The Inspector
  // filter and the search change only through RequestLibraryRefresh (a replacement). An
  // in-place change installs exactly the new result in any case; the kind decides only whether
  // the views keep their position and animate.
  const bool in_place =
      requested_kind == RefreshKind::kInPlace && !unpublished_replace_ && accepted_input_ &&
      !pending_options_.has_value() && accepted_input_->Scope() == input->Scope() &&
      SamePresentation(accepted_input_->options_, input->options_) &&
      accepted_input_->options_.local_day_time_zone_ == input->options_.local_day_time_zone_ &&
      accepted_input_->active_model_key_ == input->active_model_key_ &&
      accepted_input_->page_size_ == input->page_size_ &&
      !input->search_.pending_text_.has_value() && !input->search_.semantic_text_.has_value();
  if (in_place) {
    // Counts, groups, statistics, and the file id of every occurrence from one transaction;
    // the photo rows that the change needs are read after the change is planned.
    input->read_ = AlbumQueryRead{.offset_                   = 0,
                                  .limit_                    = 0,
                                  .read_groups_              = true,
                                  .read_statistics_          = true,
                                  .read_occurrence_file_ids_ = true,
                                  .read_match_file_ids_      = true};
  } else if (!std::exchange(unpublished_replace_, true) &&
             requested_kind == RefreshKind::kInPlace) {
    // A content refresh that must replace (a pending presentation or search change): the
    // Library now shows the loading grid.
    emit QueryStateChanged();
  }

  // A different scope must not show the previous scope's photos while the new read runs.
  if (accepted_input_ && accepted_input_->Scope() != input->Scope()) {
    ResetThumbnailWindow();
    stats_->ClearStats();
  }

  // Later reads of the old result must not publish after this refresh. The loaded pages and
  // rows stay as they are until this refresh publishes: no page read runs meanwhile
  // (refresh_in_flight_), so an in-place change is planned against the state it changes.
  query_worker_->Invalidate(SearchRequestKind::kLibraryPage);
  // An editor list check of the old result is dropped; the check asks again after this
  // refresh is accepted.
  query_worker_->Invalidate(SearchRequestKind::kEditorList);
  page_in_flight_                                    = false;
  std::shared_ptr<const LibraryQueryInput> submitted = input;
  query_worker_->Submit(
      SearchRequestKind::kApply, [this, submitted, in_place](std::uint64_t generation) {
        auto output = RunLibraryQuery(*submitted);
        QMetaObject::invokeMethod(
            this,
            [this, submitted, generation, in_place, output = std::move(output)]() mutable {
              if (!query_worker_->IsCurrent(SearchRequestKind::kApply, generation)) {
                return;
              }
              if (in_place) {
                PublishInPlaceRefresh(submitted, std::move(output));
              } else {
                PublishRefresh(*submitted, std::move(output));
              }
            },
            Qt::QueuedConnection);
      });
}

auto LibraryModule::ItemFromRow(const AlbumQueryRow& query_row, const AlbumItem& display,
                                sl_element_id_t folderId) -> AlbumItem {
  const auto&   row         = query_row.photo_;
  const QString scope_type  = folderId == 0 ? QStringLiteral("root") : QStringLiteral("album");
  const auto    folder_path = folders_ ? folders_->CurrentFolderFsPath() : std::filesystem::path{};
  const auto    file_name   = conv::FromBytes(row.file_name_);
  auto& item = UpsertAlbumItem(row.file_id_, row.image_id_, folderId, scope_type, file_name,
                               folder_path / file_name);
  // The query worker read these from the image pool and the label store (row_display_).
  item.extension    = display.extension;
  item.iso          = display.iso;
  item.aperture     = display.aperture;
  item.focal_length = display.focal_length;
  item.is_hdr       = display.is_hdr;
  item.aspect_ratio = display.aspect_ratio;
  item.tags         = display.tags;
  // SQL supplies these display values.
  item.file_name    = QString::fromUtf8(row.file_name_.c_str());
  item.camera_model = QString::fromUtf8(row.camera_model_.c_str());
  item.lens         = QString::fromUtf8(row.lens_.c_str());
  item.rating       = row.rating_;
  item.color_labels = row.color_labels_;
  item.delete_mark  = row.delete_mark_;
  item.edited_at_ns      = query_row.edited_at_ns_;
  item.edit_version_name = query_row.edited_at_ns_.has_value()
                               ? QString::fromUtf8(query_row.edit_version_name_.c_str())
                               : QString{};
  item.capture_date = QDate::fromString(QString::fromUtf8(row.capture_date_.c_str()), Qt::ISODate);
  item.import_date =
      row.added_time_.has_value()
          ? QDateTime::fromSecsSinceEpoch(*row.added_time_, QTimeZone::utc()).toLocalTime().date()
          : QDate{};
  if (item.extension.isEmpty()) {
    item.extension = ExtensionFromFileName(item.file_name);
  }
  return item;
}

void LibraryModule::FailRefresh(const QString& error) {
  // The accepted content and settings stay; the pending changes stay for Retry.
  qCWarning(alcedo::diag::libraryLog).noquote() << "Library query failed:" << error;
  refresh_in_flight_ = refresh_scheduled_;
  after_refresh_.clear();
  SetQueryError(error);
}

void LibraryModule::FinishRefresh(const LibraryQueryOutput& output, bool search_changed) {
  if (output.result_.statistics_.has_value()) {
    stats_->ApplyFolderStats(ToAlbumStatsView(*output.result_.statistics_), false);
  }
  emit CountsChanged();
  emit PresentationChanged();
  emit QueryStateChanged();
  emit stats_->StatsChanged();
  emit stats_->StatsFilterChanged();
  if (search_changed) {
    emit search_->SearchStateChanged();
  }
  NotifyThumbnailsChanged();

  auto actions = std::move(after_refresh_);
  after_refresh_.clear();
  for (auto& action : actions) {
    action();
  }
}

void LibraryModule::PublishRefresh(const LibraryQueryInput& input, LibraryQueryOutput output) {
  if (!output.error_.isEmpty()) {
    FailRefresh(output.error_);
    return;
  }
  unpublished_replace_     = false;
  auto&      result        = output.result_;
  const bool grouped       = input.options_.group_field_ != AlbumGroupField::kNone;
  const bool same_grouping = input.options_.group_field_ == accepted_options_.group_field_;

  // Begin the resets while every owner still exposes the previous accepted result.
  thumbnail_model_.beginReplace();
  section_model_.BeginReplace();
  thumbs().ReleaseVisibleThumbnailPins();
  view_state_.all_images_.clear();

  std::vector<sl_element_id_t> page_ids;
  page_ids.reserve(result.rows_.size());
  std::vector<AlbumItem>              items;
  std::unordered_set<sl_element_id_t> seen;
  for (std::size_t i = 0; i < result.rows_.size(); ++i) {
    const auto& row = result.rows_[i];
    page_ids.push_back(row.photo_.file_id_);
    if (row.photo_.file_id_ == 0 || row.photo_.image_id_ == 0 ||
        !seen.insert(row.photo_.file_id_).second) {
      continue;
    }
    items.push_back(ItemFromRow(row, output.row_display_[i], input.folder_id_));
  }

  accepted_options_ = input.options_;
  // A change requested after this read was submitted stays pending for its own refresh.
  if (pending_options_.has_value() && SamePresentation(*pending_options_, input.options_)) {
    pending_options_.reset();
  }
  accepted_input_ = std::make_shared<const LibraryQueryInput>(LibraryQueryInput{
      .folder_id_        = input.folder_id_,
      .library_root_     = input.library_root_,
      .stats_filter_     = input.stats_filter_,
      .search_           = LibrarySearchInput{.display_query_  = input.search_.display_query_,
                                              .filter_         = output.search_filter_,
                                              .semantic_query_ = output.semantic_query_,
                                              .pending_        = false,
                                              .field_mask_     = input.search_.field_mask_},
      .options_          = input.options_,
      .active_model_key_ = input.active_model_key_,
      .page_size_        = input.page_size_});
  const bool search_changed =
      search_->AcceptLibrarySearch(input.search_, output.search_filter_, output.semantic_query_);
  occurrence_count_        = result.occurrence_count_;
  loaded_occurrence_end_   = static_cast<int64_t>(result.rows_.size());
  load_through_            = -1;
  view_state_.total_count_ = static_cast<size_t>(result.unique_file_count_);
  section_model_.InstallGroups(grouped ? result.groups_ : std::vector<AlbumGroupDescriptor>{},
                               result.unique_file_count_, grouped ? result.occurrence_count_ : 0,
                               same_grouping);
  view_state_.all_images_ = items;
  query_error_.clear();
  refresh_in_flight_ = refresh_scheduled_;

  // End the resets after every owner holds the new result, then notify.
  thumbnail_model_.endReplace(std::move(items), view_state_.total_count_,
                              loaded_occurrence_end_ < occurrence_count_);
  section_model_.EndReplace();
  if (grouped) {
    section_model_.StorePage(0, page_ids, kMaxRetainedSectionPages);
    requested_begin_ = 0;
    requested_end_   = static_cast<int64_t>(page_ids.size());
  }
  PruneSelectionToResult(result.match_file_ids_);
  FinishRefresh(output, search_changed);
}

void LibraryModule::PruneSelectionToResult(const std::vector<sl_element_id_t>& match_file_ids) {
  // The selection holds only photos that the shown list holds, so a batch action (Delete,
  // Paste, Rating, marks, Add to) never reaches a photo that a filter or a search hides.
  std::vector<sl_element_id_t> hidden;
  for (const auto element_id : selection_.SelectedElementIds()) {
    if (!std::binary_search(match_file_ids.begin(), match_file_ids.end(), element_id)) {
      hidden.push_back(element_id);
    }
  }
  selection_.Prune(hidden);
}

auto LibraryModule::PlanInPlaceChange(const LibraryQueryInput&  input,
                                      const LibraryQueryOutput& output) const -> InPlaceChange {
  const auto&   ids      = output.result_.occurrence_file_ids_;
  const int64_t id_count = static_cast<int64_t>(ids.size());
  const auto&   loaded   = thumbnail_model_.items();
  InPlaceChange change;
  if (accepted_options_.group_field_ != AlbumGroupField::kNone) {
    change.pages_ = section_model_.RetainedPagesInResult(output.result_.groups_, ids);
    std::unordered_set<sl_element_id_t> page_ids;
    for (const auto& [start, page] : change.pages_) {
      page_ids.insert(page.begin(), page.end());
    }
    // The item store of the cells: the loaded photos that stay keep their rows; the photos
    // that are new in the moved pages follow.
    for (const auto& item : loaded) {
      if (page_ids.contains(item.element_id)) {
        change.loaded_order_.push_back(item.element_id);
      }
    }
    std::unordered_set<sl_element_id_t> unread;
    for (const auto& [start, page] : change.pages_) {
      for (size_t offset = 0; offset < page.size(); ++offset) {
        const auto id = page[offset];
        if (thumbnail_model_.rowByElementId(id) < 0 && unread.insert(id).second) {
          change.unread_occurrences_.push_back(start + static_cast<int64_t>(offset));
          change.loaded_order_.push_back(id);
        }
      }
    }
    return change;
  }

  // Flat mode: the loaded prefix ends after the last loaded photo that stays. A complete prefix
  // also takes up to one page of the photos after it (an import at the end of the order).
  std::unordered_set<sl_element_id_t> loaded_ids;
  for (const auto& item : loaded) {
    loaded_ids.insert(item.element_id);
  }
  int64_t end = 0;
  for (int64_t occurrence = 0; occurrence < id_count; ++occurrence) {
    if (loaded_ids.contains(ids[static_cast<size_t>(occurrence)])) {
      end = occurrence + 1;
    }
  }
  if (end == 0) {
    end = std::min(id_count, input.page_size_);
  } else if (loaded_occurrence_end_ >= occurrence_count_) {
    end = std::min(id_count, end + input.page_size_);
  }
  change.loaded_end_ = end;
  change.loaded_order_.assign(ids.begin(), ids.begin() + end);
  for (int64_t occurrence = 0; occurrence < end; ++occurrence) {
    if (!loaded_ids.contains(ids[static_cast<size_t>(occurrence)])) {
      change.unread_occurrences_.push_back(occurrence);
    }
  }
  return change;
}

void LibraryModule::PublishInPlaceRefresh(std::shared_ptr<const LibraryQueryInput> input,
                                          LibraryQueryOutput                       output) {
  if (!output.error_.isEmpty()) {
    FailRefresh(output.error_);
    return;
  }
  auto change = PlanInPlaceChange(*input, output);
  if (change.unread_occurrences_.empty()) {
    ApplyInPlaceChange(*input, std::move(output), std::move(change), LibraryQueryOutput{});
    return;
  }

  // Step 2: read the rows of the unread photos, in ranges of at most one page. It runs as the
  // same refresh (kApply): a newer refresh request replaces it, and the pages and rows that the
  // change was planned against stay as they are until it publishes.
  std::vector<std::pair<int64_t, int64_t>> ranges;
  const auto                               limit =
      std::max<int64_t>(1, std::min<int64_t>(input->page_size_, kMaxAlbumQueryPageRows));
  for (const auto occurrence : change.unread_occurrences_) {
    if (ranges.empty() || occurrence >= ranges.back().first + limit) {
      ranges.emplace_back(occurrence, occurrence + 1);
    } else {
      ranges.back().second = occurrence + 1;
    }
  }
  query_worker_->Submit(
      SearchRequestKind::kApply, [this, input, ranges, output = std::move(output),
                                  change = std::move(change)](std::uint64_t generation) mutable {
        LibraryQueryOutput rows;
        for (const auto& [begin, end] : ranges) {
          auto range_input  = *input;
          range_input.read_ = AlbumQueryRead{.offset_ = begin, .limit_ = end - begin};
          auto range_output = RunLibraryQuery(range_input);
          if (!range_output.error_.isEmpty()) {
            rows.error_ = range_output.error_;
            break;
          }
          std::move(range_output.result_.rows_.begin(), range_output.result_.rows_.end(),
                    std::back_inserter(rows.result_.rows_));
          std::move(range_output.row_display_.begin(), range_output.row_display_.end(),
                    std::back_inserter(rows.row_display_));
        }
        QMetaObject::invokeMethod(
            this,
            [this, input, generation, output = std::move(output), change = std::move(change),
             rows = std::move(rows)]() mutable {
              if (!query_worker_->IsCurrent(SearchRequestKind::kApply, generation)) {
                return;
              }
              if (!rows.error_.isEmpty()) {
                FailRefresh(rows.error_);
                return;
              }
              // The rows were read in a later transaction than the occurrence ids. A photo that
              // left between the two reads was removed by a write that requests its own refresh;
              // read the change again so it is planned against one state.
              std::unordered_set<sl_element_id_t> read_ids;
              for (const auto& row : rows.result_.rows_) {
                read_ids.insert(row.photo_.file_id_);
              }
              const auto& ids = output.result_.occurrence_file_ids_;
              for (const auto occurrence : change.unread_occurrences_) {
                if (!read_ids.contains(ids[static_cast<size_t>(occurrence)])) {
                  RequestLibraryContentRefresh();
                  return;
                }
              }
              ApplyInPlaceChange(*input, std::move(output), std::move(change), rows);
            },
            Qt::QueuedConnection);
      });
}

void LibraryModule::ApplyInPlaceChange(const LibraryQueryInput& input, LibraryQueryOutput output,
                                       InPlaceChange change, const LibraryQueryOutput& rows) {
  auto&      result    = output.result_;
  const bool grouped   = accepted_options_.group_field_ != AlbumGroupField::kNone;
  unpublished_replace_ = false;

  // Views read the previous result here (scroll anchor, cell positions).
  emit                                           LibraryChangeAboutToApply();
  emit                                           libraryChangeAboutToApply();

  std::unordered_map<sl_element_id_t, AlbumItem> new_items;
  for (size_t index = 0; index < rows.result_.rows_.size(); ++index) {
    const auto& row = rows.result_.rows_[index];
    const auto  id  = row.photo_.file_id_;
    if (id == 0 || row.photo_.image_id_ == 0 || new_items.contains(id) ||
        thumbnail_model_.rowByElementId(id) >= 0) {
      continue;
    }
    new_items.emplace(id, ItemFromRow(row, rows.row_display_[index], input.folder_id_));
  }
  // A row without an image has no item, as in a replacement; its cell shows no photo.
  std::erase_if(change.loaded_order_, [&](sl_element_id_t id) {
    return !new_items.contains(id) && thumbnail_model_.rowByElementId(id) < 0;
  });

  occurrence_count_        = result.occurrence_count_;
  view_state_.total_count_ = static_cast<size_t>(result.unique_file_count_);
  load_through_            = -1;
  if (grouped) {
    const int64_t loaded_end =
        change.pages_.empty() ? 0
                              : change.pages_.rbegin()->first +
                                    static_cast<int64_t>(change.pages_.rbegin()->second.size());
    thumbnail_model_.applyOrder(change.loaded_order_, new_items, view_state_.total_count_,
                                loaded_end < occurrence_count_);
    section_model_.ApplyResultChange(std::move(result.groups_), result.unique_file_count_,
                                     result.occurrence_count_, std::move(change.pages_));
  } else {
    loaded_occurrence_end_ = change.loaded_end_;
    thumbnail_model_.applyOrder(change.loaded_order_, new_items, view_state_.total_count_,
                                loaded_occurrence_end_ < occurrence_count_);
  }
  view_state_.all_images_ = thumbnail_model_.items();
  requested_begin_        = std::min(requested_begin_, occurrence_count_);
  requested_end_          = std::min(requested_end_, occurrence_count_);
  query_error_.clear();
  refresh_in_flight_ = refresh_scheduled_;

  emit LibraryChangeApplied();
  emit libraryChangeApplied();
  PruneSelectionToResult(result.match_file_ids_);
  FinishRefresh(output, false);
  ContinuePaging();
}

auto LibraryModule::AcceptedReadInput(AlbumQueryRead read) const
    -> std::shared_ptr<const LibraryQueryInput> {
  auto proj = project_ ? project_->handler().project() : nullptr;
  if (!accepted_input_ || !proj) {
    return nullptr;
  }
  // The accepted input keeps no service: holding one would keep a closed project's database
  // open. Each read takes the services of the open project when it is submitted.
  auto input             = std::make_shared<LibraryQueryInput>(*accepted_input_);
  input->read_           = read;
  input->browse_         = proj->GetAlbumBrowseService();
  input->filter_service_ = proj->GetSleeveFilterService();
  input->image_pool_     = proj->GetImagePoolService();
  input->storage_        = proj->GetStorage();
  input->label_language_ = CurrentUiSemanticLabelLanguage();
  if (!input->browse_) {
    return nullptr;
  }
  return input;
}

void LibraryModule::SubmitPage(int64_t offset, int64_t limit) {
  if (refresh_in_flight_ || !accepted_input_ || offset < 0 || offset >= occurrence_count_) {
    return;
  }
  const auto page  = accepted_input_->page_size_;
  limit            = std::min(limit > 0 ? std::min(limit, page) : page, occurrence_count_ - offset);
  auto input       = AcceptedReadInput(AlbumQueryRead{.offset_ = offset, .limit_ = limit});
  page_in_flight_  = true;
  thumbnail_model_.setLoading(true);
  query_worker_->Submit(SearchRequestKind::kLibraryPage, [this, input](std::uint64_t generation) {
    auto output = RunLibraryQuery(*input);
    QMetaObject::invokeMethod(
        this,
        [this, input, generation, output = std::move(output)]() mutable {
          if (!query_worker_->IsCurrent(SearchRequestKind::kLibraryPage, generation)) {
            return;
          }
          PublishPage(*input, std::move(output));
        },
        Qt::QueuedConnection);
  });
}

void LibraryModule::PublishPage(const LibraryQueryInput& input, LibraryQueryOutput output) {
  page_in_flight_ = false;
  thumbnail_model_.setLoading(false);
  if (!output.error_.isEmpty()) {
    SetQueryError(output.error_);
    return;
  }
  const auto& rows = output.result_.rows_;
  if (accepted_options_.group_field_ == AlbumGroupField::kNone) {
    // Flat mode: append the next part of the ordered unique stream.
    std::vector<AlbumItem> batch;
    batch.reserve(rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i) {
      const auto& row = rows[i];
      if (row.photo_.file_id_ == 0 || row.photo_.image_id_ == 0 ||
          FindAlbumItem(row.photo_.file_id_) != nullptr) {
        continue;
      }
      batch.push_back(ItemFromRow(row, output.row_display_[i], input.folder_id_));
    }
    loaded_occurrence_end_ = input.read_.offset_ + static_cast<int64_t>(rows.size());
    if (!batch.empty()) {
      thumbnail_model_.appendPage(batch);
    }
    thumbnail_model_.setHasMore(loaded_occurrence_end_ < occurrence_count_);
    emit CountsChanged();
    if (load_through_ >= loaded_occurrence_end_ && thumbnail_model_.hasMore()) {
      LoadMoreThumbnails();
    }
    return;
  }

  // Grouped mode: keep the pages near the requested rows; the photo rows are the unique
  // files of those pages in occurrence order.
  std::vector<sl_element_id_t> ids;
  ids.reserve(rows.size());
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows[i];
    ids.push_back(row.photo_.file_id_);
    if (row.photo_.file_id_ != 0 && row.photo_.image_id_ != 0) {
      (void)ItemFromRow(row, output.row_display_[i], input.folder_id_);
    }
  }
  section_model_.StorePage(input.read_.offset_, ids, kMaxRetainedSectionPages);
  std::vector<AlbumItem> items;
  for (const auto id : section_model_.LoadedUniqueFileIds()) {
    if (const auto* item = FindAlbumItem(id)) {
      items.push_back(*item);
    }
  }
  view_state_.all_images_ = items;
  const bool has_more     = section_model_.LoadedEnd() < occurrence_count_;
  thumbnail_model_.beginReplace();
  thumbnail_model_.endReplace(std::move(items), view_state_.total_count_, has_more);
  emit CountsChanged();
  ContinuePaging();
}

void LibraryModule::ContinuePaging() {
  if (page_in_flight_ || refresh_in_flight_ || !accepted_input_ ||
      accepted_options_.group_field_ == AlbumGroupField::kNone) {
    return;
  }
  // The first occurrence of the requested range (from its page boundary) that no page holds.
  // After an in-place change the loaded pages need not start at page boundaries, so the read
  // ends at the next loaded page.
  const auto page = accepted_input_->page_size_;
  const auto missing =
      section_model_.FirstUnloadedOccurrence((requested_begin_ / page) * page, requested_end_);
  if (missing < 0) {
    return;
  }
  SubmitPage(missing, section_model_.NextLoadedPageStart(missing) - missing);
}

void LibraryModule::RequestSectionRows(int firstRow, int lastRow) {
  const auto range = section_model_.OccurrenceRangeForRows(firstRow, lastRow);
  const auto begin = range.value(QStringLiteral("begin")).toLongLong();
  const auto end   = range.value(QStringLiteral("end")).toLongLong();
  if (begin >= end) {
    return;
  }
  requested_begin_ = begin;
  requested_end_   = end;
  ContinuePaging();
}

auto LibraryModule::RequestOrderedFileIds(const QVariantList& ranges) -> qulonglong {
  std::vector<std::pair<int64_t, int64_t>> occurrence_ranges;
  for (const auto& value : ranges) {
    const auto map   = value.toMap();
    const auto begin = map.value(QStringLiteral("begin")).toLongLong();
    const auto end   = map.value(QStringLiteral("end")).toLongLong();
    if (begin >= 0 && end > begin) {
      occurrence_ranges.emplace_back(begin, end);
    }
  }
  if (refresh_in_flight_) {
    // The ids must come from the result that the next refresh accepts.
    RunAfterRefresh([this, ranges]() { RequestOrderedFileIds(ranges); });
    return 0;
  }
  auto input = AcceptedReadInput({});
  if (!input) {
    return 0;
  }
  const auto request_id = query_worker_->Submit(
      SearchRequestKind::kLibraryIds, [this, input, occurrence_ranges](std::uint64_t generation) {
        QVariantList ids;
        QString      error;
        try {
          std::unordered_set<sl_element_id_t> seen;
          std::vector<sl_element_id_t>        ordered;
          const auto filter = MergeFilterNodes(input->stats_filter_, input->search_.filter_);
          const auto relevance = input->search_.semantic_query_;
          for (const auto& [begin, end] : occurrence_ranges) {
            for (const auto id : input->browse_->ReadAlbumFileIds(
                     input->Scope(), filter, input->options_, input->active_model_key_, begin, end,
                     input->search_.semantic_query_)) {
              if (seen.insert(id).second) {
                ordered.push_back(id);
              }
            }
          }
          // Selection items: ids and names from typed columns, no thumbnail metadata.
          for (const auto& row : input->browse_->ReadAlbumFileRows(ordered)) {
            ids.push_back(QVariantMap{
                {QStringLiteral("elementId"), static_cast<uint>(row.file_id_)},
                {QStringLiteral("fileId"), static_cast<uint>(row.file_id_)},
                {QStringLiteral("imageId"), static_cast<uint>(row.image_id_)},
                {QStringLiteral("fileName"), QString::fromUtf8(row.file_name_.c_str())}});
          }
        } catch (const std::exception& e) {
          error = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(
            this,
            [this, generation, ids = std::move(ids), error]() {
              if (!query_worker_->IsCurrent(SearchRequestKind::kLibraryIds, generation)) {
                return;
              }
              if (!error.isEmpty()) {
                SetQueryError(error);
                return;
              }
              emit OrderedFileIdsReady(static_cast<qulonglong>(generation), ids);
              emit orderedFileIdsReady(static_cast<qulonglong>(generation), ids);
            },
            Qt::QueuedConnection);
      });
  return static_cast<qulonglong>(request_id);
}

void LibraryModule::RequestFocusPosition(uint fileId, const QString& preferredGroupTitle,
                                         bool preferredGroupUnknown) {
  if (fileId == 0) {
    return;
  }
  if (refresh_in_flight_) {
    RunAfterRefresh([this, fileId, preferredGroupTitle, preferredGroupUnknown]() {
      RequestFocusPosition(fileId, preferredGroupTitle, preferredGroupUnknown);
    });
    return;
  }
  auto input = AcceptedReadInput({});
  if (!input) {
    return;
  }
  const auto preferred =
      GroupKeyFromTitle(input->options_.group_field_, preferredGroupTitle, preferredGroupUnknown);
  query_worker_->Submit(SearchRequestKind::kLibraryIds, [this, input, fileId,
                                                         preferred](std::uint64_t generation) {
    std::optional<AlbumFilePosition> position;
    QString                          error;
    try {
      position = input->browse_->ReadAlbumFilePosition(
          input->Scope(), MergeFilterNodes(input->stats_filter_, input->search_.filter_),
          input->options_, input->active_model_key_, static_cast<sl_element_id_t>(fileId),
          preferred, input->search_.semantic_query_);
    } catch (const std::exception& e) {
      error = QString::fromUtf8(e.what());
    }
    QMetaObject::invokeMethod(
        this,
        [this, generation, fileId, position, error]() {
          if (!query_worker_->IsCurrent(SearchRequestKind::kLibraryIds, generation)) {
            return;
          }
          if (!error.isEmpty()) {
            SetQueryError(error);
            return;
          }
          if (SettlePendingReveal(fileId, position.has_value())) {
            return;
          }
          if (!position.has_value()) {
            emit FocusPositionReady(fileId, -1, -1);
            emit focusPositionReady(fileId, -1, -1);
            return;
          }
          const auto occurrence = position->occurrence_index_;
          LoadThumbnailsThroughIndex(static_cast<int>(occurrence));
          const int row = section_model_.RowForOccurrence(occurrence);
          emit      FocusPositionReady(fileId, occurrence, row);
          emit      focusPositionReady(fileId, occurrence, row);
        },
        Qt::QueuedConnection);
  });
}

auto LibraryModule::RequestEditorListPosition(uint fileId, bool loadPage) -> qulonglong {
  if (fileId == 0) {
    return 0;
  }
  const qulonglong request_id = ++editor_list_request_id_;
  SubmitEditorListPosition(request_id, fileId, loadPage);
  return request_id;
}

void LibraryModule::SubmitEditorListPosition(qulonglong requestId, uint fileId, bool loadPage) {
  if (requestId != editor_list_request_id_) {
    return;
  }
  if (refresh_in_flight_) {
    RunAfterRefresh([this, requestId, fileId, loadPage]() {
      SubmitEditorListPosition(requestId, fileId, loadPage);
    });
    return;
  }
  auto input = AcceptedReadInput({});
  if (!input) {
    // No accepted result: the list holds no file. Answer on the next event, like a read.
    QMetaObject::invokeMethod(
        this,
        [this, requestId, fileId]() {
          if (requestId == editor_list_request_id_) {
            emit editorListPositionReady(requestId, fileId, -1);
          }
        },
        Qt::QueuedConnection);
    return;
  }
  query_worker_->Submit(SearchRequestKind::kEditorList, [this, input, requestId, fileId,
                                                         loadPage](std::uint64_t generation) {
    std::optional<AlbumFilePosition> position;
    QString                          error;
    try {
      position = input->browse_->ReadAlbumFilePosition(
          input->Scope(), MergeFilterNodes(input->stats_filter_, input->search_.filter_),
          input->options_, input->active_model_key_, static_cast<sl_element_id_t>(fileId),
          std::nullopt, input->search_.semantic_query_);
    } catch (const std::exception& e) {
      error = QString::fromUtf8(e.what());
    }
    QMetaObject::invokeMethod(
        this,
        [this, generation, requestId, fileId, loadPage, position, error]() {
          if (!query_worker_->IsCurrent(SearchRequestKind::kEditorList, generation) ||
              requestId != editor_list_request_id_) {
            return;
          }
          if (!error.isEmpty()) {
            SetQueryError(error);
            emit editorListPositionReady(requestId, fileId, -2);
            return;
          }
          if (!position.has_value()) {
            emit editorListPositionReady(requestId, fileId, -1);
            return;
          }
          const auto occurrence = position->occurrence_index_;
          if (loadPage) {
            LoadThumbnailsThroughIndex(static_cast<int>(occurrence));
          }
          emit editorListPositionReady(requestId, fileId, occurrence);
        },
        Qt::QueuedConnection);
  });
}

void LibraryModule::SetOccurrenceThumbnailVisible(const QString& groupTitle, bool groupUnknown,
                                                  uint elementId, uint imageId, bool visible,
                                                  uint maxEdge) {
  // The view's group title (or the unknown flag) identifies the occurrence of the photo.
  thumbs().SetOccurrenceThumbnailVisible(
      groupUnknown ? std::string("u:") : "t:" + groupTitle.toStdString(), elementId, imageId,
      visible, maxEdge);
}

auto LibraryModule::UpsertAlbumItem(sl_element_id_t elementId, image_id_t imageId,
                                    sl_element_id_t folderId, const QString& scopeType,
                                    const file_name_t&           fallbackName,
                                    const std::filesystem::path& filePath) -> AlbumItem& {
  AlbumItem* item = FindAlbumItem(elementId);

  if (!item) {
    AlbumItem next;
    next.element_id = elementId;
    next.file_id    = elementId;
    next.image_id   = imageId;
    next.folder_id  = folderId;
    next.scope_type = scopeType;
    next.file_path_ = filePath;
    next.file_name  = WStringToQString(fallbackName);
    next.extension  = ExtensionFromFileName(next.file_name);
    next.accent     = AccentForIndex(view_state_.all_images_.size());

    view_state_.all_images_.push_back(std::move(next));
    item = &view_state_.all_images_.back();
  }

  item->element_id = elementId;
  item->file_id    = elementId;
  item->image_id   = imageId;
  item->folder_id  = folderId;
  item->scope_type = scopeType;
  item->file_path_ = filePath;
  return *item;
}

void LibraryModule::AddOrUpdateAlbumItem(sl_element_id_t elementId, image_id_t imageId,
                                        sl_element_id_t folderId, const QString& scopeType,
                                        const file_name_t&           fallbackName,
                                        const std::filesystem::path& filePath) {
  AlbumItem* item =
      &UpsertAlbumItem(elementId, imageId, folderId, scopeType, fallbackName, filePath);

  auto proj        = project_->handler().project();
  if (proj) {
    try {
      proj->GetImagePoolService()->Read<void>(imageId, [item](std::shared_ptr<Image> image) {
        if (!image) return;
        if (!image->image_name_.empty()) {
          item->file_name = WStringToQString(image->image_name_);
        }
        if (!image->image_path_.empty()) {
          item->extension = ExtensionUpper(image->image_path_);
        }

        const auto& exif        = image->exif_display_;
        item->camera_model      = QString::fromUtf8(exif.model_.c_str());
        item->lens              = QString::fromUtf8(exif.lens_.c_str());
        item->iso               = static_cast<int>(exif.iso_);
        item->aperture          = static_cast<double>(exif.aperture_);
        item->focal_length      = static_cast<double>(exif.focal_);
        item->rating            = exif.rating_;
        item->color_labels      = image->color_labels_;
        item->delete_mark       = image->delete_mark_;
        item->is_hdr            = exif.is_hdr_;
        const QDate captureDate = DateFromExifString(exif.date_time_str_);
        if (captureDate.isValid()) {
          item->capture_date = captureDate;
        }
      });
    } catch (...) {
    }
  }

  if (item->extension.isEmpty()) {
    item->extension = ExtensionFromFileName(item->file_name);
  }
  item->tags = semantic_label_provider_ ? semantic_label_provider_(elementId) : QString{};
}


void LibraryModule::SetAlbumItemHdrFlag(sl_element_id_t elementId, image_id_t imageId, bool isHdr) {
  if (auto* item = FindAlbumItem(elementId);
      item != nullptr && (imageId == 0 || item->image_id == imageId)) {
    item->is_hdr = isHdr;
  }
  thumbnail_model_.updateHdrFlag(elementId, imageId, isHdr);
}

void LibraryModule::SetAlbumItemEditState(sl_element_id_t elementId, image_id_t imageId,
                                          std::optional<std::int64_t> editedAtNs,
                                          const QString&              versionName) {
  const QString name = editedAtNs.has_value() ? versionName : QString{};
  if (auto* item = FindAlbumItem(elementId);
      item != nullptr && (imageId == 0 || item->image_id == imageId)) {
    item->edited_at_ns      = editedAtNs;
    item->edit_version_name = name;
  }
  thumbnail_model_.updateEditState(elementId, imageId, editedAtNs, name);
}

void LibraryModule::PersistImageHdrFlag(sl_element_id_t elementId, image_id_t imageId, bool isHdr) {
  auto proj = project_->handler().project();
  if (!proj || imageId == 0) {
    return;
  }

  try {
    proj->GetImagePoolService()->Write_NoSync<void>(imageId,
                                                    [isHdr](const std::shared_ptr<Image>& image) {
                                                      if (image) {
                                                        image->SetHdrDisplayMetadata(isHdr);
                                                      }
                                                    });
    SetAlbumItemHdrFlag(elementId, imageId, isHdr);
  } catch (...) {
  }
}


auto LibraryModule::FindAlbumItem(sl_element_id_t elementId) -> AlbumItem* {
  for (auto& item : view_state_.all_images_) {
    if (item.element_id == elementId) {
      return &item;
    }
  }
  return nullptr;
}

auto LibraryModule::FindAlbumItem(sl_element_id_t elementId) const -> const AlbumItem* {
  for (const auto& item : view_state_.all_images_) {
    if (item.element_id == elementId) {
      return &item;
    }
  }

  const auto& visible_items = thumbnail_model_.items();
  for (const auto& item : visible_items) {
    if (item.element_id == elementId) {
      return &item;
    }
  }
  return nullptr;
}

// ── Phase 4: Thumbnail disk cache settings ─────────────────────────────────


void LibraryModule::LoadThumbnailDiskCacheSettings() {
  QSettings settings;
  thumbnail_disk_cache_enabled_ =
      settings.value(QStringLiteral("thumbnailCache/enabled"), true).toBool();
  thumbnail_disk_cache_root_ =
      settings.value(QStringLiteral("thumbnailCache/rootPath"), QString{}).toString();
  thumbnail_disk_cache_max_entries_ =
      settings.value(QStringLiteral("thumbnailCache/maxEntries"), 10000).toInt();
  thumbnail_disk_cache_jpeg_quality_ =
      settings.value(QStringLiteral("thumbnailCache/jpegQuality"), 85).toInt();
}


void LibraryModule::SaveThumbnailDiskCacheSettings() {
  QSettings settings;
  settings.setValue(QStringLiteral("thumbnailCache/enabled"), thumbnail_disk_cache_enabled_);
  settings.setValue(QStringLiteral("thumbnailCache/rootPath"), thumbnail_disk_cache_root_);
  settings.setValue(QStringLiteral("thumbnailCache/maxEntries"), thumbnail_disk_cache_max_entries_);
  settings.setValue(QStringLiteral("thumbnailCache/jpegQuality"),
                    thumbnail_disk_cache_jpeg_quality_);
}


void LibraryModule::ApplyThumbnailDiskCacheSettingsToService() {
  auto thumb_svc = project_->handler().thumbnail_service();
  if (!thumb_svc) return;

  thumb_svc->SetDiskCacheEnabled(thumbnail_disk_cache_enabled_);
  if (!thumbnail_disk_cache_root_.isEmpty()) {
    thumb_svc->SetDiskCacheRoot(std::filesystem::path(thumbnail_disk_cache_root_.toStdWString()));
  }
  thumb_svc->SetDiskCacheMaxEntries(static_cast<size_t>(thumbnail_disk_cache_max_entries_));
  thumb_svc->SetDiskCacheJpegQuality(thumbnail_disk_cache_jpeg_quality_);
}

bool    LibraryModule::ThumbnailDiskCacheEnabled() const { return thumbnail_disk_cache_enabled_; }


QString LibraryModule::ThumbnailDiskCacheRoot() const {
  auto thumb_svc = project_->handler().thumbnail_service();
  if (thumb_svc) {
    const auto root = thumb_svc->GetDiskCacheRoot();
    if (!root.empty()) {
      return QString::fromStdWString(root.wstring());
    }
  }
  return thumbnail_disk_cache_root_;
}


int LibraryModule::ThumbnailDiskCacheMaxEntries() const {
  auto thumb_svc = project_->handler().thumbnail_service();
  if (thumb_svc) {
    return static_cast<int>(thumb_svc->GetDiskCacheMaxEntries());
  }
  return thumbnail_disk_cache_max_entries_;
}


int LibraryModule::ThumbnailDiskCacheJpegQuality() const {
  auto thumb_svc = project_->handler().thumbnail_service();
  if (thumb_svc) {
    return thumb_svc->GetDiskCacheJpegQuality();
  }
  return thumbnail_disk_cache_jpeg_quality_;
}


QString LibraryModule::ThumbnailDiskCacheStats() const {
  auto thumb_svc = project_->handler().thumbnail_service();
  if (!thumb_svc) {
    return QStringLiteral("No thumbnail service.");
  }
  const auto stats = thumb_svc->GetDiskCacheStats();
  return QStringLiteral(
             "Enabled: %1\n"
             "Entries: %2\n"
             "Size: %3\n"
             "Max entries: %4\n"
             "Hits: %5 / Misses: %6\n"
             "Root: %7")
      .arg(stats.enabled ? QStringLiteral("Yes") : QStringLiteral("No"))
      .arg(stats.total_entries)
      .arg(FormatCacheSize(stats.total_size_bytes))
      .arg(stats.max_entries)
      .arg(stats.hit_count)
      .arg(stats.miss_count)
      .arg(QString::fromStdString(stats.cache_root_path));
}


void LibraryModule::SetThumbnailDiskCacheEnabled(bool enabled) {
  thumbnail_disk_cache_enabled_ = enabled;
  SaveThumbnailDiskCacheSettings();
  auto thumb_svc = project_->handler().thumbnail_service();
  if (thumb_svc) {
    thumb_svc->SetDiskCacheEnabled(enabled);
  }
  emit ThumbnailDiskCacheStateChanged();
}


void LibraryModule::SetThumbnailDiskCacheRoot(const QString& rootPath) {
  const auto    root_path_opt   = InputToPath(rootPath);
  const QString normalized_root = root_path_opt.has_value()
                                      ? PathToQString(root_path_opt.value().lexically_normal())
                                      : rootPath;
  thumbnail_disk_cache_root_    = normalized_root;
  SaveThumbnailDiskCacheSettings();
  auto thumb_svc = project_->handler().thumbnail_service();
  if (thumb_svc && !thumbnail_disk_cache_root_.isEmpty()) {
    thumb_svc->SetDiskCacheRoot(std::filesystem::path(thumbnail_disk_cache_root_.toStdWString()));
  }
  emit ThumbnailDiskCacheStateChanged();
}


void LibraryModule::SetThumbnailDiskCacheMaxEntries(int maxEntries) {
  thumbnail_disk_cache_max_entries_ = std::max(1, maxEntries);
  SaveThumbnailDiskCacheSettings();
  auto thumb_svc = project_->handler().thumbnail_service();
  if (thumb_svc) {
    thumb_svc->SetDiskCacheMaxEntries(static_cast<size_t>(thumbnail_disk_cache_max_entries_));
  }
  emit ThumbnailDiskCacheStateChanged();
}


void LibraryModule::SetThumbnailDiskCacheJpegQuality(int quality) {
  thumbnail_disk_cache_jpeg_quality_ = std::clamp(quality, 1, 100);
  SaveThumbnailDiskCacheSettings();
  auto thumb_svc = project_->handler().thumbnail_service();
  if (thumb_svc) {
    thumb_svc->SetDiskCacheJpegQuality(thumbnail_disk_cache_jpeg_quality_);
  }
  emit ThumbnailDiskCacheStateChanged();
}


void LibraryModule::ClearAllThumbnailDiskCache() {
  auto thumb_svc = project_->handler().thumbnail_service();
  if (thumb_svc) {
    thumb_svc->ClearAllDiskCache();
  }
  emit ThumbnailDiskCacheStateChanged();
  project_->SetServiceMessageForCurrentProject(PL_TEXT("All thumbnail disk cache cleared."));
}


void LibraryModule::ClearProjectThumbnailDiskCache() {
  auto thumb_svc = project_->handler().thumbnail_service();
  if (thumb_svc) {
    thumb_svc->ClearProjectDiskCache();
  }
  emit ThumbnailDiskCacheStateChanged();
  project_->SetServiceMessageForCurrentProject(PL_TEXT("Current project thumbnail disk cache cleared."));
}


int LibraryModule::PromptForInt(const QString& title, const QString& label, int defaultValue,
                               int minValue, int maxValue) {
  bool accepted = false;
  int  value =
      QInputDialog::getInt(nullptr, title, label, defaultValue, minValue, maxValue, 1, &accepted);
  return accepted ? value : defaultValue;
}

}  // namespace alcedo::ui

#undef PL_TEXT
