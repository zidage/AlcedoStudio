//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/editor_photo_list.hpp"

#include <QMetaObject>
#include <algorithm>
#include <exception>
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "sleeve/sleeve_filter/filter_combo.hpp"
#include "ui/alcedo_main/album_backend/library_module.hpp"
#include "utils/diagnostics/app_logging.hpp"

namespace altraw::ui {

namespace {

auto SameQuery(const LibraryQueryInput& left, const LibraryQueryInput& right) -> bool {
  return &left == &right || SamePhotoQuery(left, right);
}

/// Occurrences [@p begin, @p end) of @p input in reads of at most one page each. The counts come
/// from the first read.
auto ReadOccurrences(const LibraryQueryInput& input, std::int64_t begin, std::int64_t end)
    -> LibraryQueryOutput {
  LibraryQueryOutput out;
  const auto         page = std::max<std::int64_t>(
      1, std::min<std::int64_t>(input.page_size_, kMaxAlbumQueryPageRows));
  bool first = true;
  for (auto offset = begin; offset < end; offset += page) {
    auto range  = input;
    range.read_ = AlbumQueryRead{.offset_ = offset,
                                 .limit_  = std::min(page, end - offset),
                                 .mode    = AlbumReadMode::kPhotos};
    auto part   = RunLibraryQuery(range);
    if (!part.error_.isEmpty()) {
      out.error_ = part.error_;
      return out;
    }
    if (first) {
      out.result_.unique_file_count_ = part.result_.unique_file_count_;
      out.result_.occurrence_count_  = part.result_.occurrence_count_;
      out.result_.first_display      = part.result_.first_display;
      first                          = false;
    }
    const auto rows = static_cast<std::int64_t>(part.result_.display_rows.size());
    std::move(part.result_.display_rows.begin(), part.result_.display_rows.end(),
              std::back_inserter(out.result_.display_rows));
    std::move(part.row_display_.begin(), part.row_display_.end(),
              std::back_inserter(out.row_display_));
    if (rows < std::min(page, end - offset) || offset + rows >= part.result_.occurrence_count_) {
      break;
    }
  }
  return out;
}

}  // namespace

EditorPhotoList::EditorPhotoList(LibraryModule& library, QObject* parent)
    : QObject(parent), library_(library) {}

template <typename Change>
void EditorPhotoList::ChangeState(Change&& change) {
  const bool before = Updating();
  std::forward<Change>(change)();
  if (before != Updating()) {
    emit updatingChanged();
  }
}

void EditorPhotoList::SetActive(bool active) {
  if (active_ == active) {
    return;
  }
  ChangeState([&] { active_ = active; });
  if (active_ && stale_ && !read_in_flight_) {
    Refresh();
  }
}

void EditorPhotoList::NoteLibraryResultChanged() {
  // A running read is of the previous result; the caller of a dropped position read asks again.
  auto& worker = library_.query_worker();
  worker.Invalidate(SearchRequestKind::kEditorPhotos);
  worker.Invalidate(SearchRequestKind::kEditorPhotoPage);
  worker.Invalidate(SearchRequestKind::kEditorList);
  ChangeState([&] {
    stale_          = true;
    read_in_flight_ = false;
    page_in_flight_ = false;
  });
  model_.setLoading(false);
  if (active_) {
    Refresh();
  } else {
    FlushPendingPosition();
  }
}

void EditorPhotoList::Clear() {
  library_.query_worker().Invalidate(SearchRequestKind::kEditorList);
  query_.reset();
  occurrence_count_ = loaded_end_ = 0;
  load_through_                   = -1;
  if (model_.count() > 0 || model_.totalCount() > 0 || model_.hasMore()) {
    model_.beginReplace();
    model_.installItems({}, 0, false);
    model_.endReplace();
  }
}

void EditorPhotoList::Refresh() {
  const auto query = library_.accepted_query();
  auto input = query ? library_.PhotoReadInput(*query, AlbumQueryRead{}) : nullptr;
  if (!input) {
    // No result: the Library has no scope, or its read of a new scope runs. The rows of the
    // previous scope go; the next accepted result reads the list again.
    ChangeState([&] { stale_ = false; });
    Clear();
    FlushPendingPosition();
    return;
  }
  const bool same_query = query_ && SameQuery(*query_, *query) && model_.count() > 0;
  // A read of the same query reads again the loaded prefix, so the filmstrip keeps its rows.
  const auto end = same_query ? std::max(query->page_size_, loaded_end_) : query->page_size_;
  ChangeState([&] {
    stale_          = false;
    read_in_flight_ = true;
    page_in_flight_ = false;
  });
  model_.setLoading(true);
  auto& worker = library_.query_worker();
  worker.Invalidate(SearchRequestKind::kEditorPhotoPage);
  worker.Submit(SearchRequestKind::kEditorPhotos,
                [this, query, input, same_query, end](std::uint64_t generation) {
                  auto output = ReadOccurrences(*input, 0, end);
                  QMetaObject::invokeMethod(
                      this,
                      [this, query, same_query, generation, output = std::move(output)]() mutable {
                        if (!library_.query_worker().IsCurrent(SearchRequestKind::kEditorPhotos,
                                                                generation)) {
                          return;
                        }
                        PublishRead(query, same_query, std::move(output));
                      },
                      Qt::QueuedConnection);
                });
}

void EditorPhotoList::PublishRead(std::shared_ptr<const LibraryQueryInput> query, bool same_query,
                                  LibraryQueryOutput output) {
  model_.setLoading(false);
  ++read_count_;
  if (!output.error_.isEmpty()) {
    // The rows of the previous read stay; the next accepted Library result reads again.
    qCWarning(altraw::diag::libraryLog).noquote()
        << "Editor photo list read failed:" << output.error_;
    ChangeState([&] { read_in_flight_ = false; });
    FlushPendingPosition();
    return;
  }
  auto&                               result = output.result_;
  std::vector<AlbumItem>              items;
  std::unordered_set<sl_element_id_t> seen;
  for (size_t i = 0; i < result.display_rows.size(); ++i) {
    const auto& row = result.display_rows[i];
    if (row.file_id != 0 && seen.insert(row.file_id).second) {
      items.push_back(library_.ItemFromRow(row.photo, output.row_display_[i], query->folder_id_));
    }
  }
  library_.CopyShownThumbnailState(items);
  occurrence_count_ = result.occurrence_count_;
  loaded_end_       = result.first_display + static_cast<std::int64_t>(result.display_rows.size());
  const auto total  = static_cast<size_t>(result.unique_file_count_);
  const bool more   = loaded_end_ < occurrence_count_;
  if (same_query && query_ && SameQuery(*query_, *query) && model_.count() > 0) {
    // The rows that stay keep their items and their delegates; only the changes move rows.
    std::vector<sl_element_id_t>                   order;
    std::unordered_map<sl_element_id_t, AlbumItem> new_items;
    order.reserve(items.size());
    for (auto& item : items) {
      order.push_back(item.element_id);
      if (model_.rowByElementId(static_cast<uint>(item.element_id)) < 0) {
        new_items.emplace(item.element_id, std::move(item));
      }
    }
    model_.applyOrder(order, new_items, total, more);
  } else {
    model_.beginReplace();
    model_.installItems(std::move(items), total, more);
    model_.endReplace();
  }
  query_ = std::move(query);
  ChangeState([&] { read_in_flight_ = false; });
  FlushPendingPosition();
  if (load_through_ >= loaded_end_ && more) {
    LoadMoreThumbnails();
  }
}

bool EditorPhotoList::LoadMoreThumbnails() {
  if (read_in_flight_ || page_in_flight_ || !query_ || loaded_end_ >= occurrence_count_) {
    return false;
  }
  SubmitPage(loaded_end_);
  return true;
}

bool EditorPhotoList::LoadThumbnailsThroughIndex(int index) {
  if (index < 0) {
    return false;
  }
  load_through_ = std::max<std::int64_t>(load_through_, index);
  if (loaded_end_ > index) {
    return false;
  }
  return LoadMoreThumbnails();
}

void EditorPhotoList::SubmitPage(std::int64_t offset) {
  auto input = library_.PhotoReadInput(*query_, AlbumQueryRead{});
  if (!input) {
    return;
  }
  const auto end = std::min(occurrence_count_, offset + query_->page_size_);
  page_in_flight_ = true;
  model_.setLoading(true);
  library_.query_worker().Submit(
      SearchRequestKind::kEditorPhotoPage, [this, input, offset, end](std::uint64_t generation) {
        auto output = ReadOccurrences(*input, offset, end);
        QMetaObject::invokeMethod(
            this,
            [this, generation, output = std::move(output)]() mutable {
              if (!library_.query_worker().IsCurrent(SearchRequestKind::kEditorPhotoPage,
                                                      generation)) {
                return;
              }
              PublishPage(std::move(output));
            },
            Qt::QueuedConnection);
      });
}

void EditorPhotoList::PublishPage(LibraryQueryOutput output) {
  page_in_flight_ = false;
  model_.setLoading(false);
  if (!output.error_.isEmpty()) {
    qCWarning(altraw::diag::libraryLog).noquote()
        << "Editor photo list page read failed:" << output.error_;
    return;
  }
  const auto&            rows = output.result_.display_rows;
  std::vector<AlbumItem> items;
  std::unordered_set<sl_element_id_t> seen;
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto id = rows[i].file_id;
    // A photo of several label groups has one row: its first occurrence.
    if (id != 0 && model_.rowByElementId(static_cast<uint>(id)) < 0 && seen.insert(id).second) {
      items.push_back(library_.ItemFromRow(rows[i].photo, output.row_display_[i],
                                           query_->folder_id_));
    }
  }
  library_.CopyShownThumbnailState(items);
  loaded_end_ = output.result_.first_display + static_cast<std::int64_t>(rows.size());
  if (!items.empty()) {
    model_.appendPage(std::move(items));
  }
  model_.setHasMore(loaded_end_ < occurrence_count_);
  if (load_through_ >= loaded_end_ && model_.hasMore()) {
    LoadMoreThumbnails();
  }
}

void EditorPhotoList::SetThumbnailVisible(uint elementId, uint imageId, bool visible,
                                          uint maxEdge) {
  library_.thumbs().SetThumbnailVisible(elementId, imageId, visible, maxEdge,
                                        ThumbnailConsumer::kEditor);
}

auto EditorPhotoList::RequestEditorListPosition(uint fileId, bool loadPage) -> qulonglong {
  if (fileId == 0) {
    return 0;
  }
  pending_position_ = PendingPosition{
      .request_id_ = ++position_request_id_, .file_id_ = fileId, .load_page_ = loadPage};
  const auto request_id = pending_position_->request_id_;
  FlushPendingPosition();
  return request_id;
}

void EditorPhotoList::FlushPendingPosition() {
  // The answer is about the accepted result and the rows read from it: wait for both reads.
  if (!pending_position_ || Updating() || library_.QueryUpdating()) {
    return;
  }
  SubmitPosition(*std::exchange(pending_position_, std::nullopt));
}

void EditorPhotoList::SubmitPosition(PendingPosition request) {
  if (request.request_id_ != position_request_id_) {
    return;
  }
  const auto query = library_.accepted_query();
  auto       input = query ? library_.PhotoReadInput(*query, AlbumQueryRead{}) : nullptr;
  if (!input) {
    // No list: it holds no file. Answer on the next event, like a read.
    QMetaObject::invokeMethod(
        this,
        [this, request]() {
          if (request.request_id_ == position_request_id_) {
            emit editorListPositionReady(request.request_id_, request.file_id_, -1);
          }
        },
        Qt::QueuedConnection);
    return;
  }
  library_.query_worker().Submit(
      SearchRequestKind::kEditorList, [this, input, request](std::uint64_t generation) {
        std::optional<AlbumFilePosition> position;
        QString                          error;
        try {
          position = input->browse_->ReadAlbumFilePosition(
              input->Scope(), MergeFilterNodes(input->stats_filter_, input->search_.filter_),
              input->options_, input->active_model_key_,
              static_cast<sl_element_id_t>(request.file_id_), std::nullopt,
              input->search_.semantic_query_);
        } catch (const std::exception& e) {
          error = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(
            this,
            [this, generation, request, position, error]() {
              if (!library_.query_worker().IsCurrent(SearchRequestKind::kEditorList, generation) ||
                  request.request_id_ != position_request_id_) {
                return;
              }
              if (!error.isEmpty()) {
                qCWarning(altraw::diag::libraryLog).noquote()
                    << "Editor list position read failed:" << error;
                emit editorListPositionReady(request.request_id_, request.file_id_, -2);
                return;
              }
              if (!position.has_value()) {
                emit editorListPositionReady(request.request_id_, request.file_id_, -1);
                return;
              }
              const auto occurrence = position->occurrence_index_;
              if (request.load_page_) {
                LoadThumbnailsThroughIndex(static_cast<int>(occurrence));
              }
              emit editorListPositionReady(request.request_id_, request.file_id_, occurrence);
            },
            Qt::QueuedConnection);
      });
}

}  // namespace altraw::ui
