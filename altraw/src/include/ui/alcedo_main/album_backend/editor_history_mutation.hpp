//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "app/editor_session_ports.hpp"
#include "app/editor_session_types.hpp"
#include "edit/graph/graph_ids.hpp"
#include "edit/history/pipeline_edit_batch.hpp"
#include "edit/mask/mask_id.hpp"
#include "edit/mask/mask_model.hpp"
#include "json.hpp"

namespace altraw::ui {

struct HistoryWorkingState;
class EditorHistoryState;

/// Extracted mutation/navigation unit. Handles adjustment capture, settled
/// commit, graph and Mask commands, Undo, Redo, explicit head movement, and
/// Version checkout. Every operation runs on the session owner thread, the only
/// writer of the working document, and takes no lock; renders read the preview
/// snapshot the history publishes afterward. The working document is the only
/// parameter store; no path writes a CPU stage operator.
class EditorHistoryMutation {
 public:
  explicit EditorHistoryMutation(EditorHistoryState& state);

  /// Capture the target Model value once and apply the preview to the working document.
  /// Unspecified current-panel targets are completed from the live document.
  /// Explicit incomplete targets are rejected. The matching CPU operator is
  /// updated in the same lock so configure does not apply the patch again.
  auto CaptureAdjustmentBeforePreview(const altraw::EditorHistoryGuardHandle& guard,
                                      const altraw::EditorAdjustmentPatch& patch,
                                      std::string* error) -> bool;

  /// Restore applied provisional fields without committing. Used by Cancel.
  auto RestoreUnsettledPreview(const altraw::EditorHistoryGuardHandle& guard, bool* live_changed,
                               std::string* error) -> bool;

  /// Append one settled typed-batch adjustment and advance the live working head.
  /// The live document already holds after values from preview. WAL failure restores
  /// the locked target. Unchanged normalized values produce neither a commit nor a
  /// WAL record.
  auto CommitAdjustment(const altraw::EditorHistoryGuardHandle& guard,
                        const altraw::EditorAdjustmentPatch& patch, std::string* error) -> bool;

  /// Apply @p batch to the live document, then append one typed commit.
  /// WAL failure inverse-applies the batch. Used by graph/Mask commands and tests.
  auto CommitPipelineEditBatch(const altraw::EditorHistoryGuardHandle& guard,
                               altraw::PipelineEditBatch batch, std::string* error) -> bool;

  auto EditNodeGraph(const altraw::EditorHistoryGuardHandle& guard,
                     altraw::NodeGraphTopologyChange change, std::string* error) -> bool;
  auto RenameColorGrade(const altraw::EditorHistoryGuardHandle& guard, const altraw::NodeId& node_id,
                        std::string display_name, std::string* error) -> bool;
  /// Commit deletion-only metadata; @p changed is false for equal values or failure.
  auto SetColorGradeDeletionProtected(const altraw::EditorHistoryGuardHandle& guard,
                                      const altraw::NodeId& node_id, bool deletion_protected,
                                      std::string* error, bool* changed = nullptr) -> bool;
  /// Mask Groups: capture and commit one clean Color Grade inserted at the top
  /// of the Mask Groups stack (the node before DRT/Post must equal
  /// @p expected_predecessor_id).
  auto InsertColorGradeAtTop(const altraw::EditorHistoryGuardHandle& guard,
                             const altraw::NodeId& new_id,
                             const altraw::NodeId& expected_predecessor_id, std::string* error)
      -> bool;
  /// Mask Groups: capture and commit one bridge-removal of a backbone Color
  /// Grade.
  auto RemoveColorGradeAndBridge(const altraw::EditorHistoryGuardHandle& guard,
                                 const altraw::NodeId& node_id, std::string* error) -> bool;
  auto SetColorGradeEnabled(const altraw::EditorHistoryGuardHandle& guard, const altraw::NodeId& node_id,
                            bool enabled, std::string* error, bool* changed = nullptr) -> bool;
  auto SetColorGradeMix(const altraw::EditorHistoryGuardHandle& guard, const altraw::NodeId& node_id,
                        float mix, std::string* error) -> bool;
  auto AddMask(const altraw::EditorHistoryGuardHandle& guard, const altraw::NodeId& node_id,
               altraw::MaskModel mask, std::uint32_t display_index, std::string* error) -> bool;
  auto RemoveMask(const altraw::EditorHistoryGuardHandle& guard, const altraw::NodeId& node_id,
                  const altraw::MaskId& mask_id, std::string* error) -> bool;
  auto ReplaceMaskSource(const altraw::EditorHistoryGuardHandle& guard, const altraw::NodeId& node_id,
                         const altraw::MaskId& mask_id, nlohmann::json after_source,
                         std::string* error) -> bool;
  auto SetMaskField(const altraw::EditorHistoryGuardHandle& guard, const altraw::NodeId& node_id,
                    const altraw::MaskId& mask_id, std::string field_key, nlohmann::json after_value,
                    std::string* error) -> bool;

  /// Move the working head to its first parent and inverse-apply stored batches.
  auto Undo(const altraw::EditorHistoryGuardHandle& guard, std::string* error) -> bool;

  /// Move the working head to the redo child and forward-apply stored batches.
  auto Redo(const altraw::EditorHistoryGuardHandle& guard, std::string* error) -> bool;

  /// Move the working head to an explicit commit in one operation.
  /// Typed batches apply from their stored payload. Ordinary commits still require
  /// a same-session document target.
  auto MoveHeadToCommit(const altraw::EditorHistoryGuardHandle& guard,
                        const altraw::commit_hash_t& commit_id, std::string* error) -> bool;

  /// Move the working head to the root (no commit) in one operation. Every
  /// commit of the active Version goes to the redo suffix; no commit is written.
  auto MoveHeadToRoot(const altraw::EditorHistoryGuardHandle& guard, std::string* error) -> bool;

  /// Restore the active working state to the last materialized head and remove
  /// its Mini-Git journal records.
  auto DiscardUnmaterializedChanges(const altraw::EditorHistoryGuardHandle& guard,
                                    std::string* error) -> bool;

  /// Switch the checked-out Version, rebuild the live pipeline, refresh the snapshot.
  auto CheckoutVersion(const altraw::EditorHistoryGuardHandle& guard,
                       const altraw::Hash128& version_id, std::string* error) -> bool;

  /// Replace panel_projection from @p node_id without mutating parameters,
  /// or creating history state.
  auto SetPanelProjectionNode(const altraw::EditorHistoryGuardHandle& guard,
                              const altraw::NodeId& node_id, std::uint64_t session_generation,
                              std::string* error) -> bool;

  /**
   * @brief Run @p op on the working document.
   *
   * @p settle publishes typed batches whose live document already holds after values.
   */
  auto WithWorkingDocument(const altraw::EditorHistoryGuardHandle&           guard,
                           const altraw::IEditorHistoryPort::MaskDocumentOp& op, std::string* error)
      -> bool;

 private:
  EditorHistoryState& state_;
};

}  // namespace altraw::ui
