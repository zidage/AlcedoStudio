//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/editor_mini_git_commit_writer.hpp"
#include "app/editor_mini_git_journal_recovery.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/history/commit_graph.hpp"
#include "edit/history/mini_git_working_history.hpp"
#include "json.hpp"
#include "sleeve/storage.hpp"
#include "type/type.hpp"

namespace altraw {

class EditorSaveCheckpointCoordinator;

/// Immutable capture taken at save-checkpoint start from the unique live history
/// and pipeline. Normal materialization never folds WAL records into DuckDB; it
/// persists the already-built materialization, verifies HEAD agreement, then
/// clears the entire WAL.
///
/// Identity model (single source): `materialization` is built once from the live
/// CommitGraph active Version (logical head). `working_head`,
/// `transaction_chain_hash`, `version_id`, `root_id`, and `element_id` are
/// projections of that materialization — not independent second reads. This
/// matches the single-live-pipeline simplification: one logical head, no dual
/// head bookkeeping that can disagree at validation time.
///
/// Owner/lifetime: built by the save path on the caller/GUI thread while the
/// project-owned SaveCheckpointLock is held and the journal mutex is held for
/// the Snapshot() copy, then moved into the worker request. journal_records is
/// diagnostic/sequence metadata only for normal save — it is not a second
/// history source. On any failure the WAL remains on disk for recovery.
struct EditorMiniGitSaveCapture {
  sl_element_id_t                   element_id         = 0;
  std::uint64_t                     session_generation = 0;
  version_ref_id_t                  version_id{};
  root_id_t                         root_id{};
  /// Logical head — must equal materialization.image_state.materialized_head_commit_hash.
  head_commit_hash_t                working_head = std::nullopt;
  transaction_chain_hash_t          transaction_chain_hash{};
  /// Full capture of commits + Version refs + ImageEditState with serialized
  /// pipeline state. Built from the unique live CommitGraph; authority for head.
  CommitGraphMaterialization        materialization{};
  std::vector<MiniGitJournalRecord> journal_records;
  std::filesystem::path             journal_path;
  /// Inclusive journal sequence range covered by journal_records. Both nullopt
  /// when journal_records is empty; both set when non-empty. Records are strictly
  /// increasing inside the range; gaps from revoked records are allowed.
  std::optional<std::uint64_t>      first_journal_sequence;
  std::optional<std::uint64_t>      last_journal_sequence;

  /// @return true when first/last form a non-empty inclusive sequence range.
  [[nodiscard]] auto has_journal_range() const -> bool {
    return first_journal_sequence.has_value() && last_journal_sequence.has_value() &&
           !journal_records.empty();
  }
};

/// Outcome of one Materialize / RecoverAndMaterialize call.
///
/// - accepted: the capture was structurally valid and reached the DuckDB write
///   step. False means validation rejected before any durable write.
/// - database_committed: the DuckDB transaction committed successfully. True
///   does not guarantee the journal was cleared; check materialized for that.
/// - materialized: full checkpoint completed — database committed AND WAL
///   cleared. False after DuckDB success means recovery is needed.
/// - head_moved: the checked-out Version head advanced relative to the prior
///   durable head (false for an empty journal or a no-op recovery that only
///   cleared leftover bytes).
/// - error: human-readable failure detail when accepted/database_committed is false.
struct EditorMiniGitMaterializeResult {
  bool        accepted            = false;
  bool        database_committed  = false;
  bool        materialized        = false;
  /// False when the Version head was not rewritten relative to the prior DB head.
  bool        head_moved          = false;
  std::string error;
};

/// Failure-injection hook for journal truncation durability tests. Production
/// uses the no-op default; tests subclass to simulate truncation failures after
/// a successful DuckDB commit.
class IJournalTruncationHook {
 public:
  virtual ~IJournalTruncationHook() = default;

  /// Called just before the journal file is opened for truncation. Return false
  /// to simulate a failure to open the journal after DuckDB commit.
  virtual auto OnBeforeTruncate(const std::filesystem::path& /*journal_path*/,
                                std::string* /*error*/) -> bool {
    return true;
  }

  /// Called just after truncation completes. Return false to simulate a flush
  /// or post-truncation failure (DuckDB already committed, recovery needed).
  virtual auto OnAfterTruncate(const std::filesystem::path& /*journal_path*/,
                               std::string* /*error*/) -> bool {
    return true;
  }
};

/// Thin facade for mini-Git normal save and crash-window recovery.
/// Normal Materialize writes capture.materialization (history + pipeline
/// checkpoint), verifies HEAD, then clears the entire WAL. It never folds WAL
/// records into DuckDB. RecoverAndMaterialize validates non-empty WAL against
/// DB HEAD; fully-covered WAL is cleared; contiguous missing suffixes are left
/// for EnsureWorkingState to apply on the unique history + live pipeline.
///
/// Thread context: call Materialize from the save worker while the
/// project-owned SaveCheckpointLock is already held by
/// EditorSaveCheckpointService (Materialize does not re-acquire). Call
/// RecoverAndMaterialize from the recovery path; it acquires the project-owned
/// lock with AcquireBlocking and releases it before returning.
class EditorMiniGitMaterializer final {
 public:
  /// @param storage      Non-null Storage used by the composed types.
  /// @param coordinator  Project-owned save lock. Required; materialization and
  ///                     recovery share one coordinator per open project.
  EditorMiniGitMaterializer(std::shared_ptr<Storage>                  storage,
                            std::shared_ptr<EditorSaveCheckpointCoordinator> coordinator);

  /// Persist history commits/Version/HEAD and the pipeline JSON checkpoint from
  /// the capture, verify DB HEAD == checkpoint HEAD == memory logical HEAD, then
  /// clear the entire WAL. Does not decode or fold WAL records into DuckDB.
  ///
  /// Caller thread: the save worker. Precondition: the project-owned
  /// SaveCheckpointLock for capture.element_id is already held. On return the
  /// journal file is cleared iff materialized is true; on any failure the
  /// journal is left untouched.
  auto Materialize(const EditorMiniGitSaveCapture& capture, std::string* error = nullptr)
      -> EditorMiniGitMaterializeResult;

  /// Crash-window recovery against DB HEAD for a non-empty WAL: fully covered
  /// logs are cleared; contiguous missing suffixes are accepted for later
  /// application on the unique history + live pipeline; broken logs are
  /// isolated and rejected.
  ///
  /// Caller thread: editor open / recovery path. Acquires the project-owned
  /// save lock with AcquireBlocking and holds it until return.
  auto RecoverAndMaterialize(sl_element_id_t element_id, const std::filesystem::path& journal_path,
                             std::string* error = nullptr) -> EditorMiniGitMaterializeResult;

  /// Apply a pending journal to an exclusively owned recovery workspace before packaging it.
  /// Reuses the editor's alignment, replay, and checkpoint writers. Throws on recovery failure.
  void RestoreJournal(sl_element_id_t element_id, const std::filesystem::path& journal_path);

  /// Install a failure-injection hook on the internal CommitWriter. Ownership
  /// stays with the caller; pass nullptr to restore the production default.
  /// The hook pointer must outlive this materializer.
  void SetWriteHook(ICommitWriterWriteHook* hook) { writer_->SetWriteHook(hook); }

  /// Install a failure-injection hook for journal truncation. Ownership stays
  /// with the caller; pass nullptr to restore the production default.
  void SetTruncationHook(IJournalTruncationHook* hook) { truncation_hook_ = hook; }

 private:
  std::shared_ptr<Storage>                  storage_;
  std::shared_ptr<EditorSaveCheckpointCoordinator> coordinator_;
  std::unique_ptr<EditorMiniGitCommitWriter>       writer_;
  std::unique_ptr<EditorMiniGitJournalRecovery>    recovery_;
  IJournalTruncationHook*                          truncation_hook_ = nullptr;
};

/// Build a labeled document checkpoint from one materialization and the live DAG.
auto MakeEditorSerializedPipelineState(const root_id_t& root_id, head_commit_hash_t head,
                                       const transaction_chain_hash_t& chain,
                                       const PipelineDocument& document) -> nlohmann::json;

}  // namespace altraw
