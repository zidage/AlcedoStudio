//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QObject>
#include <cstdint>
#include <memory>
#include <optional>

#include "ui/alcedo_main/album_backend/album_thumbnail_model.hpp"

namespace alcedo::ui {

class LibraryModule;
struct LibraryQueryInput;
struct LibraryQueryOutput;

/**
 * @brief The photo list of the Editor: the rows of the filmstrip and of the previous/next
 *        navigation (#1546).
 *
 * @details The list holds the photos of the accepted Library query in AlbumReadMode::kPhotos:
 * every matching photo, also the members of a collapsed stack, which the Library grid shows as
 * the stack cover only. It has its own AlbumThumbnailModel, so a switch between the Library and
 * the Editor changes neither the Library result nor this list.
 *
 * The list reads on the query worker of LibraryModule:
 * - when the Editor opens (SetActive(true)) and the Library accepted a result after the last read;
 * - while the Editor shows, after each result that the Library accepts.
 *
 * A read of the same query keeps the rows that stay (AlbumThumbnailModel::applyOrder), so the
 * filmstrip keeps its delegates and its position. A read of another query (a scope, filter,
 * search, or presentation change) replaces the rows. The list loads in pages from the first
 * occurrence: a later page follows a filmstrip scroll or LoadThumbnailsThroughIndex.
 *
 * Thread use: GUI thread only. The reads run on the query worker of LibraryModule and post their
 * results to this object.
 */
class EditorPhotoList final : public QObject {
  Q_OBJECT
  Q_PROPERTY(QObject* thumbnailModel READ ThumbnailModel CONSTANT)
  /// A read of the list is due or runs: the rows are not yet those of the accepted Library
  /// result.
  Q_PROPERTY(bool updating READ Updating NOTIFY updatingChanged)

 public:
  explicit EditorPhotoList(LibraryModule& library, QObject* parent = nullptr);

  [[nodiscard]] auto model() -> AlbumThumbnailModel& { return model_; }
  [[nodiscard]] auto model() const -> const AlbumThumbnailModel& { return model_; }
  [[nodiscard]] auto ThumbnailModel() -> QObject* { return &model_; }
  [[nodiscard]] auto Updating() const -> bool { return read_in_flight_ || (active_ && stale_); }
  /// Number of completed list reads (first pages); later pages do not count.
  [[nodiscard]] auto read_count() const -> std::uint64_t { return read_count_; }

  /**
   * @brief The Editor shows (true) or hides (false). Showing it reads the list when the Library
   *        accepted a result after the last read; otherwise nothing reads.
   */
  void               SetActive(bool active);
  /**
   * @brief The Library installed a new result, or it has none (a project close, a scope change
   *        whose read runs). A running read of the list is dropped. While the Editor shows, the
   *        list reads now; otherwise it reads when the Editor opens.
   */
  void               NoteLibraryResultChanged();

  /// Read the next page of the list, if any. Returns false when no page is read.
  Q_INVOKABLE bool   LoadMoreThumbnails();
  /// Load the pages through the occurrence @p index (a filmstrip range selection, a position).
  Q_INVOKABLE bool   LoadThumbnailsThroughIndex(int index);
  /**
   * @brief Pin of a filmstrip tile, held for the Editor (ThumbnailConsumer::kEditor): a result
   *        replacement of the Library does not release it.
   */
  Q_INVOKABLE void   SetThumbnailVisible(uint elementId, uint imageId, bool visible,
                                         uint maxEdge = 1024);
  /**
   * @brief Editor list check: find @p fileId in the accepted Library query, in the photo order
   *        of this list, on the query worker.
   *
   * @details The answer arrives with editorListPositionReady(requestId, fileId, occurrence): the
   * occurrence index of the file, -1 when the list does not hold it, or -2 when the read failed.
   * With @p loadPage the pages through the file load when it is found. A newer request replaces
   * an older one, and a new Library result drops a running request, so a caller sends a new
   * request after each result. While the Library or the list reads, the request waits for that
   * read. Returns the request id (> 0), or 0 for @p fileId 0.
   */
  Q_INVOKABLE qulonglong RequestEditorListPosition(uint fileId, bool loadPage = false);

 signals:
  void updatingChanged();
  /// Answer of RequestEditorListPosition.
  void editorListPositionReady(qulonglong requestId, uint fileId, qint64 occurrence);

 private:
  struct PendingPosition {
    qulonglong request_id_ = 0;
    uint       file_id_    = 0;
    bool       load_page_  = false;
  };

  /// Read the first pages of the accepted Library query, or empty the list without one.
  void Refresh();
  /// Empty the rows and forget the query of the list.
  void Clear();
  void PublishRead(std::shared_ptr<const LibraryQueryInput> query, bool same_query,
                   LibraryQueryOutput output);
  void SubmitPage(std::int64_t offset);
  void PublishPage(LibraryQueryOutput output);
  /// Submit the pending position request when neither the Library nor the list reads.
  void FlushPendingPosition();
  void SubmitPosition(PendingPosition request);
  /// Run @p change and emit updatingChanged when it changed Updating().
  template <typename Change>
  void ChangeState(Change&& change);

  LibraryModule&                           library_;
  AlbumThumbnailModel                      model_{};
  /// Query of the shown rows (the accepted Library input, without services).
  std::shared_ptr<const LibraryQueryInput> query_{};
  std::int64_t                             occurrence_count_ = 0;
  /// End of the loaded occurrence prefix.
  std::int64_t                             loaded_end_       = 0;
  std::int64_t                             load_through_     = -1;
  bool                                     active_           = false;
  /// The Library accepted a result that the list did not read yet.
  bool                                     stale_            = true;
  bool                                     read_in_flight_   = false;
  bool                                     page_in_flight_   = false;
  std::uint64_t                            read_count_       = 0;
  qulonglong                               position_request_id_ = 0;
  std::optional<PendingPosition>           pending_position_{};
};

}  // namespace alcedo::ui
