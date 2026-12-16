// Copyright 2026 Alcedo Studio contributors
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <QAbstractListModel>
#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

#include "storage/store/sleeve/element_store.hpp"
#include "type/album_scope.hpp"
#include "ui/alcedo_main/album_backend/album_thumbnail_model.hpp"

namespace alcedo::ui {

/// Sole GUI-thread owner of ordered display pages and session fragment expansion. Photo
/// values stay in AlbumThumbnailModel, which must outlive this model when supplied. Pages
/// retain only IDs and stack scalars. No operation here performs SQL or changes saved stacks.
class LibraryDisplayModel final : public QAbstractListModel {
  Q_OBJECT
  Q_PROPERTY(qint64 displayCount READ DisplayCount NOTIFY PagesChanged)
  Q_PROPERTY(qint64 count READ LoadedEnd NOTIFY PagesChanged)
  Q_PROPERTY(qint64 totalCount READ DisplayCount NOTIFY PagesChanged)
  /// Advances with each PagesChanged. The stack roles live in the pages, so a binding that reads
  /// getStackAt reads this value too: it runs again when the pages change, and not when a photo
  /// role of a row (its thumbnail, for example) changes (#1554).
  Q_PROPERTY(qint64 pageRevision READ PageRevision NOTIFY PagesChanged)
 public:
  using PageMap      = std::map<int64_t, std::vector<AlbumDisplayItem>>;
  using PhotoPageMap = std::map<int64_t, std::vector<sl_element_id_t>>;
  enum Roles {
    StackId = Qt::UserRole + 100,
    SavedCoverId,
    StackTotal,
    QueryMatchCount,
    FragmentMatchCount,
    TemporaryCover,
    StackExpanded,
    DisplayKind,
    FragmentPosition,
    OccurrenceKey
  };
  explicit LibraryDisplayModel(const AlbumThumbnailModel* photos = nullptr,
                               QObject*                   parent = nullptr);
  int                    rowCount(const QModelIndex& parent = {}) const override;
  QVariant               data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  QHash<int, QByteArray> roleNames() const override;
  /// Read one loaded occurrence's scalar roles. Empty for an unloaded position; no SQL.
  Q_INVOKABLE QVariantMap  getItemAt(int position) const;
  /// Only occurrence identity, stack counts, and displayed File ID for disclosure/menu bindings.
  Q_INVOKABLE QVariantMap  getStackAt(int position) const;
  /// Read loaded occurrence roles in an inclusive range; no member lists are constructed.
  Q_INVOKABLE QVariantList getItemsInRange(int first, int last) const;
  /// First loaded occurrence of a File, or -1. Prefer rowByKey for scroll anchors.
  Q_INVOKABLE int          rowByElementId(uint file) const;
  /// Resolve the opaque, typed occurrence identity within accepted loaded pages.
  Q_INVOKABLE int          rowByKey(const QString& key) const;
  /// Serialize only an occurrence identity; the displayed cover is deliberately excluded.
  static QString           Key(const AlbumDisplayIdentity& identity);
  /// Begin while all accepted owners still expose the previous result.
  void                   BeginReplace();
  /// Move one validated result into the owner without notification. Page ranges must be
  /// nonnegative, disjoint, and within total. Joined retained ranges can exceed a query page.
  /// Throws before mutation on invalid input. The caller completes the other owners before
  /// EndReplace.
  void                   Install(int64_t total, PageMap pages);
  /// Publish only after all owners have installed the accepted result.
  void                   EndReplace();
  /// Update the accepted result without resetting its views. For a contiguous insertion or
  /// removal, first_row identifies the first affected row. Other changes update rows in place
  /// and insert or remove at the end to adjust the count.
  void                   BeginPageUpdate(int64_t total, int64_t first_row = -1);
  /// Publish the structural change and invalidate loaded roles after all owners are ready.
  void                   EndPageUpdate();
  /// Join overlapping pages and retain the nearest max_pages. Existing entries move into
  /// algorithm output; no page copy is retained. notify=false supports complete publication.
  void StorePage(int64_t first, std::vector<AlbumDisplayItem> items, size_t max_pages,
                 bool notify = true);
  /// Existing photo-mode operation inputs; convert scalar IDs into ordinary display items.
  void StorePhotoPage(int64_t first, const std::vector<sl_element_id_t>& ids, size_t max_pages);
  void InstallPhotoPages(int64_t total, PhotoPageMap pages, bool notify = true);
  /// Relocate loaded ranges by stable identity, consuming only the selected new result items.
  /// The input is independent SQL algorithm output, not a live owner copy. Unselected entries
  /// are released with the result. The accepted pages remain unchanged until Install.
  /// Keep at most max_pages bounded windows nearest the old viewport's anchor_position;
  /// creating or dissolving a stack can change occurrence identity while retaining its File.
  [[nodiscard]] auto RetainedPages(std::vector<AlbumDisplayItem>& result,
                                   int64_t                        anchor_position = 0,
                                   int64_t page_size = kMaxAlbumQueryPageRows,
                                   size_t  max_pages = 3) const -> PageMap;
  /// Release accepted pages and expansion choices when the project session ends.
  void               ResetSession(bool notify = true);
  /// Change only a session choice. Absent keys stay recorded across filters. Returns whether
  /// it changed; emits ExpansionChanged without changing accepted pages or their query input.
  auto SetStackExpanded(const AlbumStackFragmentKey& key, bool expanded) -> bool;
  [[nodiscard]] auto IsStackExpanded(const AlbumStackFragmentKey& key) const -> bool;
  /// Minimal request values for this exact scope/group, including currently absent fragments.
  [[nodiscard]] auto ExpandedFragments(const AlbumScope& scope, AlbumGroupField group) const
      -> std::vector<AlbumStackFragmentKey>;
  /// Scoped const reads, valid until the next GUI-thread mutation. Do not retain references.
  [[nodiscard]] auto pages() const -> const PageMap& { return pages_; }
  [[nodiscard]] auto ItemAt(int64_t position) const -> const AlbumDisplayItem*;
  /// The same scoped read for a pending page-relocation algorithm output.
  [[nodiscard]] static auto ItemAt(const PageMap& pages, int64_t position)
      -> const AlbumDisplayItem*;
  [[nodiscard]] auto FileIdAt(int64_t position) const -> sl_element_id_t;
  [[nodiscard]] auto DisplayCount() const -> int64_t { return total_; }
  [[nodiscard]] auto LoadedPageCount() const -> size_t { return pages_.size(); }
  [[nodiscard]] auto LoadedOccurrenceCount() const -> size_t;
  [[nodiscard]] auto LoadedPageStarts() const -> std::vector<int64_t>;
  [[nodiscard]] auto LoadedUniqueFileIds() const -> std::vector<sl_element_id_t>;
  [[nodiscard]] auto FirstUnloadedOccurrence(int64_t begin, int64_t end) const -> int64_t;
  [[nodiscard]] auto NextLoadedPageStart(int64_t position) const -> int64_t;
  [[nodiscard]] auto LoadedEnd() const -> int64_t;
  [[nodiscard]] auto PageRevision() const -> qint64 { return page_revision_; }
  /// getStackAt calls since construction. A test reads it before and after an update; the
  /// difference is the number of stack reads of the bindings that the update ran (#1554).
  [[nodiscard]] auto StackReadCount() const -> uint64_t { return stack_reads_; }
 signals:
  void PagesChanged();
  void ExpansionChanged();

 private:
  void                               PublishPages();
  qint64                             page_revision_ = 0;
  mutable uint64_t                   stack_reads_   = 0;
  const AlbumThumbnailModel*         photos_ = nullptr;
  PageMap                            pages_;
  std::vector<AlbumStackFragmentKey> expanded_;
  int64_t                            total_     = 0;
  bool                               replacing_ = false;
  int                                page_update_delta_ = 0;
  int                                previous_loaded_end_ = 0;
};
}  // namespace alcedo::ui
