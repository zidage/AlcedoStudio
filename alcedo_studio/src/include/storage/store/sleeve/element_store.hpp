//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "image/color_label.hpp"
#include "sleeve/album_query.hpp"
#include "sleeve/sleeve_element/sleeve_element.hpp"
#include "sleeve/sleeve_filter/filter_combo.hpp"
#include "storage/mapper/duckorm/duckdb_expr.hpp"
#include "storage/mapper/duckorm/duckdb_types.hpp"
#include "storage/mapper/pipeline/pipeline_mapper.hpp"
#include "storage/mapper/sleeve/element/element_id_mapper.hpp"
#include "storage/mapper/sleeve/element/element_mapper.hpp"
#include "storage/mapper/sleeve/element/file_mapper.hpp"
#include "storage/mapper/sleeve/element/folder_mapper.hpp"
#include "storage/store/database.hpp"
#include "storage/store/semantic/semantic_records.hpp"
#include "type/album_scope.hpp"
#include "type/type.hpp"

namespace alcedo {
struct StorageStatsBucket {
  std::string label_{};
  int         count_ = 0;
};

struct FolderStatsView {
  int                             total_photo_count_ = 0;
  std::vector<StorageStatsBucket> date_stats_{};
  std::vector<StorageStatsBucket> camera_stats_{};
  std::vector<StorageStatsBucket> lens_stats_{};
  std::vector<StorageStatsBucket> label_stats_{};
  std::vector<StorageStatsBucket> rating_stats_{};
  /// Local import-day buckets (`YYYY-MM-DD`; an empty label for no import time). Read only by
  /// ElementStore::ReadAlbumQuery when the options name an import-day time zone.
  std::vector<StorageStatsBucket> import_date_stats_{};
  /// Photos of each color label code (index = ColorLabel), and photos with the Delete mark.
  std::array<int, kColorLabelCount> color_label_counts_{};
  int                               delete_mark_count_ = 0;
};

/**
 * @brief Shared FROM/JOIN/WHERE scope for album file queries.
 *
 * @details @c from_where_ is the SQL text after SELECT columns (starts with FROM).
 * @c binds_ holds prepared-statement values for any `?` placeholders in that text (the
 * relevance select first, then the extra filter predicates; folder scope ids stay embedded as
 * trusted integers).
 */
struct ScopedFileQuery {
  std::string          from_where_;
  duckorm::SqlFragment binds_{};
  /// True when the scope joins a relevance select (alias `rel`, column `rel.relevance`).
  bool                 joins_relevance_ = false;
};

/// Build the shared scope query fragment (FROM ... JOIN ... WHERE) for file-in-folder queries.
/// All folder-scoped file lookups (search, stats, listing, pagination) must use this builder so
/// the scope definition stays consistent across the application. See AlbumScope for the photos
/// of each scope.
///
/// Aliases: `e` Element, `fi` FileImage, `i` Image (with its search columns). Predicates on
/// other tables (AI search text, semantic labels, BM25 documents) are subqueries on `e.id`,
/// so the scope never joins them.
///
/// @param relevance_select When set, a SELECT of `file_id, image_id, relevance` (see
///        BuildSemanticRelevanceSelect) built for the same @p scope. The scope
///        then joins it as `rel` on the file and image ids, so only its files match, and AND-s
///        it with @p extra_filter. Without it the scope joins nothing more.
auto BuildScopedFileQuery(
    const AlbumScope& scope, const std::optional<duckorm::SqlFragment>& extra_filter = std::nullopt,
    const std::optional<duckorm::SqlFragment>& relevance_select = std::nullopt) -> ScopedFileQuery;

struct FileListEntry {
  sl_element_id_t file_id_  = 0;
  image_id_t      image_id_ = 0;
  std::string     file_name_{};
};

/// One search result: the file and image ids plus the typed Image columns that the search
/// dialog shows. Read from the query row, so no caller needs an image pool read.
struct SearchResultRow {
  sl_element_id_t file_id_  = 0;
  image_id_t      image_id_ = 0;
  std::string     file_name_{};     ///< `Image.file_name`.
  std::string     camera_model_{};  ///< Empty when unknown.
  std::string     lens_{};          ///< Empty when unknown.
  std::string     capture_date_{};  ///< `YYYY-MM-DD`; empty when unknown.
  int             rating_ = 0;
  ColorLabelMask  color_labels_ = 0;      ///< `Image.color_labels`.
  bool            delete_mark_  = false;  ///< `Image.delete_mark`.
  /// `Element.added_time` (the file's import time, stored as UTC) as Unix seconds; empty when
  /// the row has no import time.
  std::optional<int64_t> added_time_{};
};

/// One page of search results and the number of rows that match the whole query.
struct SearchResultPage {
  size_t                       total_ = 0;
  std::vector<SearchResultRow> rows_{};
};

/// One page of the files that match a filter and the stats of all matching files, read from
/// one evaluation of the filter.
struct SearchResultPageWithStats {
  SearchResultPage page_{};
  FolderStatsView  stats_{};
};

/// The values of a photo card that the typed Image columns do not hold: the EXIF values of the
/// Image metadata and the semantic label of the active model. Read with the photo rows of a page
/// (album_photo_display::ReadDisplayValues), so a page needs no read for each photo (#1580).
struct AlbumPhotoDisplayValues {
  uint32_t    iso_          = 0;      ///< 0 when unknown.
  float       aperture_     = 0.0F;   ///< 0 when unknown.
  float       focal_length_ = 0.0F;   ///< Millimetres; 0 when unknown.
  /// The dimensions of the oriented image (SetDisplayDimensionsFromLibRaw,
  /// PopulateRasterDimensionsFromHeader); 0 when unknown.
  uint32_t    width_        = 0;
  uint32_t    height_       = 0;
  bool        is_hdr_       = false;
  /// `SemanticImageLabel.label` and `.top_scores` of the active model; empty when the read names
  /// no model or the photo has no label of it.
  std::string label_{};
  std::string label_top_scores_json_{};
};

/// One photo occurrence of an album query: the photo's display columns, its card values, its
/// edit state, and the key of the group that holds this occurrence (std::monostate in the flat
/// mode and for the unknown group).
struct AlbumQueryRow {
  SearchResultRow         photo_{};
  AlbumPhotoDisplayValues display_{};
  AlbumGroupKey           group_key_{};
  /// Creation time (UTC epoch nanoseconds) of the head commit of the active Version, by the
  /// edited rule of album_edit_state_sql; empty when the photo is unedited.
  std::optional<int64_t> edited_at_ns_{};
  /// Display name of the active Version of an edited photo; empty when unedited.
  std::string            edit_version_name_{};
};

/// Minimal display-page values, owned by their result or the GUI display model. Actual File
/// ID and stable identity differ for representatives. No photo metadata or member list is kept.
/// These values are read results, never editable copies of persisted stack organization.
struct AlbumDisplayItem {
  AlbumDisplayIdentity identity;
  sl_element_id_t      file_id                                           = 0;
  sl_element_id_t      saved_cover_file_id                               = 0;
  int64_t              stack_total                                       = 1;
  int64_t              query_match_count                                 = 1;
  int64_t              fragment_match_count                              = 1;
  bool                 temporary_cover                                   = false;
  bool                 expanded                                          = false;
  int64_t fragment_position = 1;  ///< One-based displayed cover first, then saved order.
  auto                 operator==(const AlbumDisplayItem&) const -> bool = default;
};

/// One bounded display result. Move its item into the display owner and its photo values
/// into the thumbnail owner; neither owner retains a second copy of the other's data.
struct AlbumDisplayRow : AlbumDisplayItem {
  AlbumQueryRow photo;
};

/// One group of an album query: its key, its photo count, and the position of its first
/// occurrence in the ordered occurrence stream. It does not hold the photos.
struct AlbumGroupDescriptor {
  AlbumGroupKey key_{};
  int64_t       photo_count_      = 0;
  int64_t       first_occurrence_ = 0;
  int64_t       display_count     = 0;
  int64_t       first_display     = 0;
};

/// Parts of one album query read. A read without groups and statistics is a scroll page.
struct AlbumQueryRead {
  int64_t offset_          = 0;  ///< First occurrence of the page.
  int64_t limit_           = 0;  ///< Occurrences in the page; 0 reads no photo row.
  bool    read_groups_     = false;
  bool    read_statistics_ = false;
  /// Read the file id of every occurrence in occurrence order (AlbumQueryResult::
  /// occurrence_file_ids_), in the same transaction as the counts and the groups.
  bool    read_occurrence_file_ids_ = false;
  /// Read the unique file ids of the result in ascending id order (AlbumQueryResult::
  /// match_file_ids_), in the same transaction as the counts and the groups.
  bool    read_match_file_ids_      = false;
  /// Read the complete minimal display stream for retained-page relocation, without metadata.
  bool                               read_display_items        = false;
  AlbumReadMode mode                      = AlbumReadMode::kPhotos;
  /// Display offsets never use the raw occurrence offset. limit_ bounds either page mode.
  int64_t       display_offset            = 0;
  /// Immutable request values, captured with the query; no member metadata or owner state.
  std::vector<AlbumStackFragmentKey> expanded_fragments;
};

/// Result of ElementStore::ReadAlbumQuery: counts, the requested groups and statistics, and one
/// bounded photo-occurrence or display-item page, selected by the request mode.
struct AlbumQueryResult {
  /// Matching unique files. The occurrence count can be larger in the label group.
  int64_t                           unique_file_count_ = 0;
  int64_t                           occurrence_count_  = 0;
  std::vector<AlbumGroupDescriptor> groups_{};
  int64_t                           first_occurrence_ = 0;
  std::vector<AlbumQueryRow>        rows_{};
  std::optional<FolderStatsView>    statistics_{};
  /// File id of each occurrence in occurrence order (one entry per occurrence, so a file of
  /// several label groups is listed once per group). Empty unless
  /// AlbumQueryRead::read_occurrence_file_ids_.
  std::vector<sl_element_id_t>      occurrence_file_ids_{};
  /// Unique file ids of the result in ascending id order, for a membership test with
  /// std::binary_search. Empty unless AlbumQueryRead::read_match_file_ids_.
  std::vector<sl_element_id_t>      match_file_ids_{};
  int64_t                           display_count = 0;
  int64_t                           first_display = 0;
  std::vector<AlbumDisplayRow>      display_rows;
  /// Empty unless read_display_items; independent algorithm output, never a second GUI cache.
  std::vector<AlbumDisplayItem>     display_items;
};

/// Position of one file's occurrence in the ordered occurrence stream.
struct AlbumFilePosition {
  int64_t       occurrence_index_ = 0;
  AlbumGroupKey group_key_{};
};

/// A display location, distinct from a raw occurrence or a layout's visual row. A matching
/// collapsed member points to its representative; a nonmatching File has no location.
struct AlbumDisplayPosition {
  int64_t              display_index = 0;
  AlbumDisplayIdentity identity;
  bool                 hidden_by_collapse = false;
};

/// Whole-project counts that the welcome surface shows for a loaded project. A query result
/// read by ElementStore::ReadProjectOverview; the scope equals `CountFilesInFolder(0)`.
struct ProjectOverviewCounts {
  uint64_t                   photo_count_        = 0;
  /// Files whose active Version head is a commit (see album_edit_state_sql).
  uint64_t                   edited_photo_count_ = 0;
  /// `YYYY-MM-DD` of the earliest `Image.capture_date`; empty when no file has a capture date.
  std::optional<std::string> earliest_capture_date_{};
  /// `YYYY-MM-DD` of the latest `Image.capture_date`; empty when no file has a capture date.
  std::optional<std::string> latest_capture_date_{};
};

/// Photo count of the whole project, of the library root, and of every album folder, read by
/// ElementStore::ReadFolderImageCounts from one statement. Each folder count has the scope of
/// the subtree of that folder: the distinct photos linked into the folder or into any folder
/// below it (issue #1007). The library view of a folder shows only its own photos, so a folder
/// with subfolders can count more than its view holds.
struct FolderImageCounts {
  /// Photos of the whole project: the All Photos scope (`AlbumScope(0)`), mounted photos
  /// included.
  uint64_t                                      project_photo_count_      = 0;
  /// Photos of the library root row (#1076): the photos that no folder other than the root
  /// holds (AlbumScope::LibraryRoot) and the photos of the ordinary collections. A mounted photo
  /// counts only when an ordinary collection holds it, so the mount trees are left out.
  uint64_t                                      library_root_photo_count_ = 0;
  /// Distinct photos of the subtree of each folder (the root left out) whose subtree holds at
  /// least one. A folder without an entry holds none in its subtree.
  std::unordered_map<sl_element_id_t, uint64_t> folder_photo_counts_{};
};

/// The project file whose active Version head is the newest commit. Read by
/// ElementStore::ReadLastEditedFile.
struct LastEditedFile {
  sl_element_id_t file_id_  = 0;
  image_id_t      image_id_ = 0;
};

/**
 * @brief Element, file binding, folder content, and pipeline rows of one project, and the
 *        scoped library reads over them.
 *
 * @details Every public operation requests its own connection from the Database owner and holds
 * the database lock for the whole operation, so connection lifetime and transaction scope stay
 * inside that operation. Reads are safe to call from any thread.
 */
class ElementStore {
 private:
  Database&   database_;

  // Insert the element row plus its child rows (file binding / folder content) on @p conn.
  // Does not change the sync flag and does not manage a transaction, so it can run
  // either autocommit (AddElement) or inside a shared transaction (AddElements).
  static void InsertElementRows(duckorm::Connection&                  conn,
                                const std::shared_ptr<SleeveElement>& element);
  // The rows of InsertElementRows for each element of @p elements, with multi-row statements.
  // Same transaction-neutrality behavior as InsertElementRows.
  static void InsertElementBatchRows(duckorm::Connection&                            conn,
                                     std::span<const std::shared_ptr<SleeveElement>> elements);
  // Delete the rows of each element of @p elements: for a file its pipeline, source file,
  // image binding, the Image that only it binds, semantic, AI, and FolderContent rows; for a
  // folder its FolderContent rows; then the Element rows. Same transaction-neutrality behavior as
  // InsertElementRows.
  static void RemoveElementBatchRows(duckorm::Connection&                            conn,
                                     std::span<const std::shared_ptr<SleeveElement>> elements);
  static void RemoveElementBatchRows(duckorm::Connection&             conn,
                                     std::span<const sl_element_id_t> file_ids,
                                     std::span<const sl_element_id_t> folder_ids,
                                     std::span<const sl_element_id_t> element_ids);
  // Update the element row plus its child rows. For a folder, only the FolderContent rows of
  // the children added or removed since the last sync are written. Same
  // transaction-neutrality behavior as InsertElementRows; the caller clears the folder's
  // pending content changes after the commit.
  static void UpdateElementRows(duckorm::Connection&                  conn,
                                const std::shared_ptr<SleeveElement>& element);

 public:
  explicit ElementStore(Database& database);

  /// Restore the committed fields and file binding on an existing identity. The caller holds
  /// the FileSystem lock. Returns false if the element has no stored row. Propagates SQL errors.
  auto RestoreElement(SleeveElement& element) -> bool;

  void AddElement(const std::shared_ptr<SleeveElement>& element);
  // Bulk-insert a batch of elements (and their file/folder-content child
  // rows) in a single transaction. Import sync should prefer this over the per-row
  // AddElement loop: one transaction for N elements instead of one autocommit
  // transaction per element.
  void AddElements(std::span<const std::shared_ptr<SleeveElement>> elements);

  void AddFolderContent(sl_element_id_t folder_id, sl_element_id_t content_id);
  void RemoveFolderContent(sl_element_id_t folder_id, sl_element_id_t content_id);
  auto GetFolderContent(const sl_element_id_t folder_id) -> std::vector<sl_element_id_t>;

  /// Removes only the Element row. Full file removal uses the overload below.
  void RemoveElement(const sl_element_id_t id);
  /// Full removal on one transaction, including File bindings, folder links, and stack repair.
  void RemoveElement(const std::shared_ptr<SleeveElement> element);
  /// Full batch removal and stack repair in the same transaction.
  void RemoveElements(std::span<const std::shared_ptr<SleeveElement>> elements);
  /// Remove file elements and their dependent rows in the caller's transaction.
  static void RemoveFilesInTransaction(duckorm::Connection&             conn,
                                       std::span<const sl_element_id_t> file_ids);
  /// Add the duplicate's album memberships to the retained entry and update its ref count.
  /// Both file IDs must be valid. The caller owns the transaction and deletes the duplicate.
  static void MergeFileAlbumMembershipsInTransaction(duckorm::Connection& conn,
                                                     sl_element_id_t      duplicate_id,
                                                     sl_element_id_t      retained_id);
  void UpdateElement(const std::shared_ptr<SleeveElement>& element);
  // Bulk-update a batch of elements in a single transaction.
  void UpdateElements(std::span<const std::shared_ptr<SleeveElement>> elements);
  /**
   * @brief Writes the rows of one sync in the caller's transaction: the inserts of @p inserts,
   *        the updates of @p updates (for a folder, only its pending content changes), and the
   *        deletes of @p deletes, in that order.
   *
   * A deleted file takes the Image rows that only it binds (#1528). Changes no element: the
   * caller marks the elements after the commit (Sleeve Node Cache Plan, P7). A deleted element
   * without a row costs statements that remove nothing. StorageSession::WriteLibrarySync runs it
   * with the Image rows that the files bind.
   * @throws std::runtime_error with the DuckDB message when a statement fails.
   */
  static void WriteSyncInTransaction(duckorm::Connection&                            conn,
                                     std::span<const std::shared_ptr<SleeveElement>> inserts,
                                     std::span<const std::shared_ptr<SleeveElement>> updates,
                                     std::span<const std::shared_ptr<SleeveElement>> deletes);
  /// The element of the row @p id, as FindElementById loads it.
  /// @throws std::runtime_error when no row has the id, and the error of FindElementById.
  auto GetElementById(const sl_element_id_t id) -> std::shared_ptr<SleeveElement>;
  /// The element of the row @p id (SYNCED; a file gets its image binding), or null when no row
  /// has the id.
  /// @throws std::runtime_error from ElementMapper::FromParams when the row does not decode, and
  ///         with the DuckDB message when the statement fails.
  auto        FindElementById(const sl_element_id_t id) -> std::shared_ptr<SleeveElement>;
  // Every element that FolderContent lists under @p folder_id, loaded as GetElementById loads
  // one element (SYNCED, file image binding read), with two queries for the whole folder.
  // Order is unspecified.
  auto GetFolderChildren(const sl_element_id_t folder_id)
      -> std::vector<std::shared_ptr<SleeveElement>>;

  auto GetElementsInFolderByFilter(const std::shared_ptr<FilterCombo> filter,
                                   const sl_element_id_t              folder_id)
      -> std::vector<std::shared_ptr<SleeveElement>>;

  auto GetElementIdsInFolderByFilter(const std::shared_ptr<FilterCombo> filter,
                                     const sl_element_id_t              folder_id)
      -> std::vector<sl_element_id_t>;
  /// Total, date, camera, lens, semantic label (when @p active_semantic_model_key is set), and
  /// rating buckets of the files that match @p extra_filter (and, when set, are kept by the
  /// relevance rule for @p semantic_relevance; see ReadAlbumQuery). The filter is evaluated
  /// once: the matching rows go into a temporary table on this store's connection and every
  /// bucket is read from it. Throws std::runtime_error when a statement fails.
  auto BuildFolderStats(sl_element_id_t                              folder_id,
                        const std::optional<duckorm::SqlFragment>&   extra_filter = std::nullopt,
                        const std::string&                           active_semantic_model_key = {},
                        const std::optional<SemanticQueryEmbedding>& semantic_relevance =
                            std::nullopt) const -> FolderStatsView;
  /// One page of the files that match @p extra_filter (ordered by element id; @p limit 0
  /// returns every row), the total, and the BuildFolderStats buckets, from one evaluation of
  /// the filter. Throws std::runtime_error when a statement fails.
  auto ListSearchResultPageWithStats(sl_element_id_t folder_id, size_t offset, size_t limit,
                                     const std::optional<duckorm::SqlFragment>& extra_filter,
                                     const std::string& active_semantic_model_key) const
      -> SearchResultPageWithStats;

  /// Return lightweight file metadata for every live File in a folder, queried directly from DB
  /// without materializing full SleeveElement objects.
  auto ListFilesInFolder(sl_element_id_t folder_id) const -> std::vector<FileListEntry>;
  auto ListFilesInFolderPage(sl_element_id_t folder_id, size_t offset, size_t limit,
                             const std::optional<duckorm::SqlFragment>& extra_filter =
                                 std::nullopt) const -> std::vector<FileListEntry>;
  auto CountFilesInFolder(
      sl_element_id_t                            folder_id,
      const std::optional<duckorm::SqlFragment>& extra_filter = std::nullopt) const -> size_t;

  /// Photo count, edited photo count, and capture date range of every file in the project,
  /// from one statement on the `BuildScopedFileQuery(0)` scope. Reads only; takes the
  /// connection lock and is safe to call from any thread. Throws std::runtime_error with the
  /// DuckDB message when the statement fails.
  auto ReadProjectOverview() const -> ProjectOverviewCounts;

  /// Photo count of the whole project and of the subtree of every folder (FolderImageCounts),
  /// from one recursive statement over the folder tree. Reads only; takes the connection lock and is safe to call
  /// from any thread. Throws std::runtime_error with the DuckDB message when the statement
  /// fails.
  auto ReadFolderImageCounts() const -> FolderImageCounts;

  /// The file of the whole project whose active Version head commit is the newest, by the same
  /// edited rule as the library edit groups. Empty when no file is edited. Reads only; takes
  /// the connection lock. Throws std::runtime_error with the DuckDB message on failure.
  auto ReadLastEditedFile() const -> std::optional<LastEditedFile>;

  /// Return one page of files that match @p extra_filter, ordered by element id, with the
  /// display columns and the total match count from one statement (`COUNT(*) OVER ()`).
  /// @p limit 0 returns every row. When the page is empty and @p offset is past the first row,
  /// the window value is not available and a `COUNT(*)` statement supplies the total.
  /// Takes the connection lock; safe to call from any thread.
  auto ListSearchResultPage(sl_element_id_t folder_id, size_t offset, size_t limit,
                            const std::optional<duckorm::SqlFragment>& extra_filter =
                                std::nullopt) const -> SearchResultPage;
  /// Return the display rows of @p file_ids in the order given. Ids without a live file
  /// row are skipped. Takes the connection lock; safe to call from any thread.
  auto ListSearchResultRows(std::span<const sl_element_id_t> file_ids) const
      -> std::vector<SearchResultRow>;

  /// Return element IDs for files in a folder matching an extra SqlFragment predicate.
  /// Uses the same BuildScopedFileQuery infrastructure for consistency with stats queries.
  auto ListFilteredFileIds(sl_element_id_t                            folder_id,
                           const std::optional<duckorm::SqlFragment>& extra_filter =
                               std::nullopt) const -> std::vector<sl_element_id_t>;

  /**
   * @brief Read the matching files of a scope with the presentation @p options: counts, the
   *        groups and the Inspector statistics when @p read asks for them, and one bounded
   *        page of photo occurrences or stack display items, selected by read.mode.
   *
   * @details The filter is evaluated once into a temporary match set inside one read
   * transaction; every count, group, statistic, and row of the call comes from that set. The
   * set is dropped before the connection is released. The label group and the label sort use
   * the canonical labels of @p active_semantic_model_key only.
   *
   * With @p semantic_relevance (the embeddings of a natural-language search), the match set
   * holds only the files of @p scope that the relevance rule of SemanticVectorSearch keeps
   * (BuildSemanticRelevanceSelect, joined by BuildScopedFileQuery), with their relevance, and
   * the relevance select runs once for the call. Without a selected photo sort the photos then
   * order by relevance descending, then file id (see AlbumQueryOptions).
   *
   * @throws std::invalid_argument for invalid options or page bounds (a limit above
   *         kMaxAlbumQueryPageRows or a negative offset).
   * @throws std::runtime_error with the DuckDB message when a statement fails, and when
   *         @p semantic_relevance names a model that is not registered or has vectors that do
   *         not fit the model.
   */
  auto ReadAlbumQuery(
      const AlbumScope& scope, const std::optional<duckorm::SqlFragment>& extra_filter,
      const AlbumQueryOptions& options, const std::string& active_semantic_model_key,
      const AlbumQueryRead&                        read,
      const std::optional<SemanticQueryEmbedding>& semantic_relevance = std::nullopt) const
      -> AlbumQueryResult;

  /**
   * @brief Position of @p file_id in the ordered occurrence stream of the same query.
   *
   * @param preferred_group In the label group a file can occur more than once; the occurrence
   *        in this group is returned when it exists, else the first occurrence.
   * @return std::nullopt when the file does not match.
   * @throws Same as ReadAlbumQuery.
   */
  auto ReadAlbumFilePosition(
      const AlbumScope& scope, const std::optional<duckorm::SqlFragment>& extra_filter,
      const AlbumQueryOptions& options, const std::string& active_semantic_model_key,
      sl_element_id_t file_id, const std::optional<AlbumGroupKey>& preferred_group,
      const std::optional<SemanticQueryEmbedding>& semantic_relevance = std::nullopt) const
      -> std::optional<AlbumFilePosition>;

  /**
   * @brief Unique file ids of the occurrences in [@p occurrence_begin, @p occurrence_end), in
   *        the order of each file's first occurrence in that range. Reads no photo metadata.
   * @throws Same as ReadAlbumQuery; std::invalid_argument for an invalid range.
   */
  auto ReadAlbumFileIds(
      const AlbumScope& scope, const std::optional<duckorm::SqlFragment>& extra_filter,
      const AlbumQueryOptions& options, const std::string& active_semantic_model_key,
      int64_t occurrence_begin, int64_t occurrence_end,
      const std::optional<SemanticQueryEmbedding>& semantic_relevance = std::nullopt) const
      -> std::vector<sl_element_id_t>;

  /// Display position in the same stream as a display page. A preferred typed group wins
  /// when present, otherwise use the first occurrence. A collapsed matching member returns
  /// its representative with hidden_by_collapse; a nonmatching File returns nullopt.
  /// Worker-safe, read-only, and throws like ReadAlbumQuery, including invalid fragment keys.
  auto ReadAlbumDisplayPosition(
      const AlbumScope& scope, const std::optional<duckorm::SqlFragment>& extra_filter,
      const AlbumQueryOptions& options, const std::string& active_semantic_model_key,
      std::span<const AlbumStackFragmentKey> expanded_fragments, sl_element_id_t file_id,
      const std::optional<AlbumGroupKey>&          preferred_group,
      const std::optional<SemanticQueryEmbedding>& semantic_relevance = std::nullopt) const
      -> std::optional<AlbumDisplayPosition>;
  /// Unique represented Files in [display_begin, display_end), in first-use order. Hidden
  /// members are excluded; the raw ID API still selects all matches. Reads no metadata.
  /// Worker-safe; throws like ReadAlbumQuery and rejects negative or reversed bounds.
  auto ReadAlbumDisplayFileIds(
      const AlbumScope& scope, const std::optional<duckorm::SqlFragment>& extra_filter,
      const AlbumQueryOptions& options, const std::string& active_semantic_model_key,
      std::span<const AlbumStackFragmentKey> expanded_fragments, int64_t display_begin,
      int64_t                                      display_end,
      const std::optional<SemanticQueryEmbedding>& semantic_relevance = std::nullopt) const
      -> std::vector<sl_element_id_t>;
  /// Read typed keys of every matching stack fragment, without photo metadata. Worker-safe.
  auto ReadAlbumStackFragmentKeys(
      const AlbumScope& scope, const std::optional<duckorm::SqlFragment>& filter,
      const AlbumQueryOptions& options, const std::string& model,
      const std::optional<SemanticQueryEmbedding>& relevance = std::nullopt) const
      -> std::vector<AlbumStackFragmentKey>;
  /// Every matching File in the exact scoped fragment, including unloaded members. Cover
  /// first, then saved order. An absent valid key returns empty. Reads no metadata or writes.
  /// Worker-safe; invalid scope/group/type throws invalid_argument; SQL failure throws.
  auto ReadAlbumMatchingFragmentIds(
      const AlbumScope& scope, const std::optional<duckorm::SqlFragment>& extra_filter,
      const AlbumQueryOptions& options, const std::string& active_semantic_model_key,
      const AlbumStackFragmentKey&                 fragment,
      const std::optional<SemanticQueryEmbedding>& semantic_relevance = std::nullopt) const
      -> std::vector<sl_element_id_t>;

  [[nodiscard]] auto GetPipelineJsonByElementId(sl_element_id_t element_id)
      -> std::optional<nlohmann::json>;
  void UpdatePipelineJsonByElementId(sl_element_id_t element_id, const nlohmann::json& document);
  auto RemovePipelineByElementId(const sl_element_id_t element_id) -> void;
  auto RemovePipelinesByElementIds(std::span<const sl_element_id_t> element_ids) -> void;
};
};  // namespace alcedo
