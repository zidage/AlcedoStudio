//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "edit/graph/pipeline_document.hpp"
#include "edit/history/commit_graph.hpp"
#include "edit/history/edit_commit.hpp"
#include "edit/history/edit_commit_attribution.hpp"
#include "edit/history/version_ref.hpp"
#include "json.hpp"
#include "storage/mapper/duckorm/duckdb_types.hpp"
#include "storage/mapper/sleeve/edit_history/edit_commit_mapper.hpp"
#include "storage/mapper/sleeve/edit_history/image_edit_state_mapper.hpp"
#include "storage/mapper/sleeve/edit_history/version_ref_mapper.hpp"
#include "type/type.hpp"

namespace altraw {

/**
 * @brief History identity of the materialized state of one image, read without its checkpoint.
 *
 * The labels a reader compares to decide whether a document built earlier still equals the
 * stored history state.
 */
struct MaterializedHistoryLabel {
  root_id_t                root_id{};
  version_ref_id_t         active_version_id{};
  head_commit_hash_t       head_commit_hash;
  transaction_chain_hash_t transaction_chain_hash{};
};

/// The stored history of one image read by CommitGraphStore::LoadGraphs.
struct StoredGraphRead {
  sl_element_id_t            element_id = 0;
  /// The validated graph; empty when the image has no edit state or @ref error is set.
  std::optional<CommitGraph> graph;
  /// Why the stored rows of the image do not form a valid graph; empty when they do.
  std::string                error;
};

/// The stored immutable root row of one image (CommitGraphStore::ListRootSerializedPipelineStates).
struct StoredRootPipelineState {
  sl_element_id_t element_id = 0;
  /// Serialized EncodePipelineRootState document, not parsed.
  std::string     serialized_pipeline_state;
};

/// The ImageEditState row of one image with its checkpoint document not parsed
/// (CommitGraphStore::ListImageEditStates).
struct StoredImageEditState {
  /// The row without its checkpoint: `serialized_pipeline_state` is empty.
  ImageEditState state;
  /// The stored checkpoint document; empty when the row has none.
  std::string    serialized_pipeline_state;
};

/**
 * @brief Rows of the immutable history root of one image, encoded without storage access.
 *
 * Produced by CommitGraphStore::EncodeRootPipeline so the CPU work (root id, checkpoint and root
 * state JSON) runs before the database lock. CommitGraphStore::InsertRootPipelines writes it. The
 * value is algorithm output for a root that does not exist yet; nothing else owns this state.
 */
struct EncodedRootPipeline {
  sl_element_id_t            element_id = 0;
  root_id_t                  root_id{};
  /// Serialized EncodePipelineRootState document stored in PipelineRoot.
  std::string                root_state_json;
  /// Default Version and ImageEditState of the new root, validated at encode time.
  CommitGraphMaterialization materialization;
};

/**
 * @brief Persist and reload the mini-Git commit graph for one image.
 *
 * Persistence only accepts a validated CommitGraphMaterialization so Version head, materialized
 * head, chain hash, and serialized pipeline state cannot be written as mutually inconsistent values.
 */
class CommitGraphStore {
 public:
  explicit CommitGraphStore(duckorm::Connection& conn);

  auto GetCommit(const commit_hash_t& commit_hash) -> std::optional<EditCommit>;
  auto CountCommits() -> std::uint64_t;
  auto CountCommitsForRoot(const root_id_t& root_id) -> std::uint64_t;

  auto GetVersionRef(const version_ref_id_t& version_id) -> std::optional<VersionRef>;
  auto ListVersionRefsForElement(sl_element_id_t element_id) -> std::vector<VersionRef>;
  auto GetImageEditState(sl_element_id_t element_id) -> std::optional<ImageEditState>;

  /**
   * @brief @ref GetImageEditState for each of @p element_ids in one query (#1552), with the
   *        checkpoint document as stored text.
   *
   * The caller parses the text after the session ends, so the database lock covers the query
   * only. An image without edit state has no entry.
   */
  auto ListImageEditStates(std::span<const sl_element_id_t> element_ids)
      -> std::unordered_map<sl_element_id_t, StoredImageEditState>;

  /**
   * @brief Read only the root id, materialized head, and chain of @p element_id.
   *
   * Unlike @ref GetImageEditState it does not read or parse the serialized checkpoint document.
   * @return nullopt when the image has no edit state.
   */
  auto GetMaterializedHistoryLabel(sl_element_id_t element_id)
      -> std::optional<MaterializedHistoryLabel>;

  /// @ref GetMaterializedHistoryLabel for each of @p element_ids in one query; an image without
  /// edit state has no entry.
  auto ListMaterializedHistoryLabels(std::span<const sl_element_id_t> element_ids)
      -> std::unordered_map<sl_element_id_t, MaterializedHistoryLabel>;

  /// Read the immutable root state and verify that it belongs to the requested image.
  auto GetRootSerializedPipelineState(sl_element_id_t element_id, const root_id_t& root_id)
      -> std::optional<nlohmann::json>;

  /// The stored root rows of @p root_ids in one query, by root id; a missing root has no entry.
  auto ListRootSerializedPipelineStates(std::span<const root_id_t> root_ids)
      -> std::unordered_map<root_id_t, StoredRootPipelineState>;

  /// Hashes of every stored commit of @p root_ids; reads no payload.
  auto ListCommitHashesForRoots(std::span<const root_id_t> root_ids)
      -> std::unordered_set<commit_hash_t>;

  /// Atomically materialize commits, their attribution, Version refs, and ImageEditState from a
  /// validated capture. Fails before commit when the capture is inconsistent; prior rows remain
  /// unchanged. One capture of @ref MaterializeAll.
  void Materialize(const CommitGraphMaterialization& materialization);

  /**
   * @brief Materialize the captures of several images in one transaction.
   *
   * Writes only what storage does not hold yet: the commits whose hash is not stored (a hash
   * names one immutable content), their attribution, the new or changed Version refs, and the
   * ImageEditState of each image. The statements are shared by all captures, so the cost of a
   * capture that adds one commit and one Version does not grow with the history of its image.
   *
   * @pre Each image appears in at most one capture.
   * @throws std::runtime_error when a capture is inconsistent or a write fails; then no row of
   *         any capture changes.
   */
  void MaterializeAll(std::span<const CommitGraphMaterialization* const> materializations);

  /// Reload a graph and the attribution of its commits with full structural and
  /// materialized-state validation. One image of @ref LoadGraphs.
  /// @throws std::runtime_error when the stored rows do not form a valid graph.
  auto LoadGraph(sl_element_id_t element_id) -> std::optional<CommitGraph>;

  /**
   * @brief Reload the graphs of @p element_ids with the queries shared by all images.
   *
   * Validates each graph like @ref LoadGraph. An image whose rows are invalid gets an error in
   * its entry and does not stop the others. The entries follow the order of @p element_ids.
   * @throws std::runtime_error when a query fails.
   */
  auto LoadGraphs(std::span<const sl_element_id_t> element_ids) -> std::vector<StoredGraphRead>;

  /// List every element_id that has an ImageEditState row.
  auto ListImageElementIds() -> std::vector<sl_element_id_t>;

  /// Mark all Version heads along first-parent reachability, then delete unreachable EditCommit
  /// rows and their EditCommitAttribution rows for one image.
  /// Safe on abnormal restart only when called during a clean project exit after the final save.
  /// @return number of commit rows deleted.
  auto DeleteUnreachableCommits(sl_element_id_t element_id) -> std::size_t;

  /// Run DeleteUnreachableCommits for every image with edit state.
  /// @return total commit rows deleted across the project.
  auto DeleteUnreachableCommitsForProject() -> std::size_t;

  /**
   * @brief Call @p visit with the parsed JSON of each stored history value whose text contains
   *        @p text.
   *
   * The values are every EditCommit payload, every ImageEditState serialized pipeline state, and
   * every PipelineRoot serialized pipeline state of the project. SQL applies the text filter, so
   * rows without @p text are not parsed. Reads only.
   *
   * @throws std::runtime_error when the query fails; nlohmann::json::parse_error for a stored
   *         value that is not JSON.
   */
  void VisitStoredHistoryJsonContaining(std::string_view                                  text,
                                        const std::function<void(const nlohmann::json&)>& visit);

  /// Delete every persisted Mini-Git row owned by one image.
  ///
  /// This is used only after the image itself has been removed from the project. The Version refs,
  /// commit objects and their attribution, image state, and immutable root snapshot are removed
  /// in one transaction.
  void DeleteGraphForElement(sl_element_id_t element_id);

  /// Delete one entry's history inside the caller's transaction and database lock.
  /// Throws on a write failure; the caller must roll back the complete operation.
  void DeleteGraphForElementInTransaction(sl_element_id_t element_id);

  /// Persist an empty image edit state (infrastructure bootstrap helper).
  auto CreateEmptyPersisted(sl_element_id_t element_id,
                            std::string default_display_name = "Default") -> CommitGraph;

  /// Create an empty graph and persist the immutable root document in one DuckDB transaction.
  ///
  /// `root_id` is computed from @p element_id, @p root_document, and @p raw_color_context.
  /// The stored root is never overwritten. A later call for the same image is rejected.
  auto CreateRootPipelinePersisted(sl_element_id_t element_id, const PipelineDocument& root_document,
                                   std::optional<nlohmann::json> raw_color_context = std::nullopt,
                                   std::string default_display_name = "Default") -> CommitGraph;

  /// Encode the root rows of a new image without touching storage (see EncodedRootPipeline).
  static auto EncodeRootPipeline(sl_element_id_t element_id, const PipelineDocument& root_document,
                                 const std::optional<nlohmann::json>& raw_color_context,
                                 std::string default_display_name = "Default")
      -> EncodedRootPipeline;

  /// Write the root state, default Version and ImageEditState of every image in @p roots in
  /// one transaction, then run @p write_rows in the same transaction so rows that must exist
  /// only together with the roots commit with them. Throws, and writes nothing, when any of the
  /// images already has a root or when a write fails.
  void InsertRootPipelines(std::span<const EncodedRootPipeline> roots,
                           const std::function<void()>&         write_rows = {});

 private:
  duckorm::Connection& conn_;
  EditCommitMapper     commit_mapper_;
  VersionRefMapper     version_ref_mapper_;
  ImageEditStateMapper image_edit_state_mapper_;

  /// Insert the attribution of each new commit of @p attributions, in multi-row statements.
  void                 InsertAttributionsIfAbsent(
                      std::span<const std::pair<commit_hash_t, const EditCommitAttribution*>> attributions);
  /// The attribution rows of the commits of @p root_ids, by root id and commit hash.
  auto ListAttributionsForRoots(std::span<const root_id_t> root_ids)
      -> std::unordered_map<root_id_t, std::unordered_map<commit_hash_t, EditCommitAttribution>>;
  void        InsertRootSerializedPipelineStates(std::span<const EncodedRootPipeline> roots);
  static auto EncodeRootPipelineForGraph(const CommitGraph&                   graph,
                                         const PipelineDocument&              root_document,
                                         const std::optional<nlohmann::json>& raw_color_context)
      -> EncodedRootPipeline;

  static auto ToCommitParams(const EditCommit& commit) -> EditCommitMapperParams;
  static auto FromCommitParams(EditCommitMapperParams&& params) -> EditCommit;
  static auto ToVersionRefParams(const VersionRef& ref) -> VersionRefMapperParams;
  static auto FromVersionRefParams(VersionRefMapperParams&& params) -> VersionRef;
  static auto ToImageEditStateParams(const ImageEditState& state) -> ImageEditStateMapperParams;
  static auto FromImageEditStateParams(ImageEditStateMapperParams&& params) -> ImageEditState;
};

}  // namespace altraw
