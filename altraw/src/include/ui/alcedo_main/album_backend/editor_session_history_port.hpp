//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "app/adjustment_transfer_types.hpp"
#include "app/editor_session_ports.hpp"
#include "app/pipeline_root_state.hpp"
#include "edit/graph/graph_ids.hpp"
#include "edit/history/commit_graph.hpp"
#include "edit/history/pipeline_edit_batch.hpp"
#include "edit/mask/mask_id.hpp"
#include "edit/mask/mask_model.hpp"
#include "json.hpp"
#include "ui/alcedo_main/album_backend/editor_session_pipeline_port.hpp"

namespace altraw::ui {

class EditorHistoryState;
class EditorHistoryProjection;
class EditorHistoryMutation;
class EditorHistoryVersionRefs;
class EditorHistoryTransfer;
class EditorHistoryCheckpoint;
class EditorSessionPipelinePort;

/// Narrow façade implementing IEditorHistoryPort. Delegates all operations to
/// internal responsibility units (state, projection, mutation, version refs,
/// transfer, checkpoint). Does not contain Mini-Git traversal, payload
/// presentation, merge resolution, or checkpoint persistence algorithms.
class EditorSessionHistoryPort final : public altraw::IEditorHistoryPort {
 public:
  struct Services {
    /// Resolve the per-image Mini-Git journal path.
    std::function<std::filesystem::path(sl_element_id_t)> mini_git_journal_path;
  };

  EditorSessionHistoryPort();
  ~EditorSessionHistoryPort() override;

  /// Replace path resolution used by future history acquisitions.
  void SetServices(Services services);
  /// Set the pipeline port that owns the live editor guard.
  void SetPipelinePort(std::shared_ptr<EditorSessionPipelinePort> pipeline_port);

  /// Load or create the working history for one image.
  auto Acquire(sl_element_id_t element_id, std::string* error)
      -> altraw::EditorHistoryGuardHandle override;
  /// Drop the working history state for one image.
  void Release(const altraw::EditorHistoryGuardHandle& guard) override;
  void ReleaseDiscardingUnmaterialized(const altraw::EditorHistoryGuardHandle& guard) override;
  auto CaptureAdjustmentBeforePreview(const altraw::EditorHistoryGuardHandle& guard,
                                      const altraw::EditorAdjustmentPatch& patch,
                                      std::string* error) -> bool override;
  auto RestoreUnsettledPreview(const altraw::EditorHistoryGuardHandle& guard, bool* live_changed,
                               std::string* error) -> bool override;
  auto CommitAdjustment(const altraw::EditorHistoryGuardHandle& guard,
                        const altraw::EditorAdjustmentPatch& patch, std::string* error)
      -> bool override;
  auto CommitPipelineEditBatch(const altraw::EditorHistoryGuardHandle& guard,
                               altraw::PipelineEditBatch batch, std::string* error) -> bool;
  auto EditNodeGraph(const altraw::EditorHistoryGuardHandle& guard,
                     altraw::NodeGraphTopologyChange change, std::string* error) -> bool override;
  auto RenameColorGrade(const altraw::EditorHistoryGuardHandle& guard, const altraw::NodeId& node_id,
                        std::string display_name, std::string* error) -> bool override;
  /// Serialize a deletion-lock edit; equal values do not create a history commit.
  auto SetColorGradeDeletionProtected(const altraw::EditorHistoryGuardHandle& guard,
                                      const altraw::NodeId& node_id, bool deletion_protected,
                                      std::string* error, bool* changed = nullptr) -> bool override;
  auto InsertColorGradeAtTop(const altraw::EditorHistoryGuardHandle& guard,
                             const altraw::NodeId& new_id,
                             const altraw::NodeId& expected_predecessor_id, std::string* error)
      -> bool override;
  auto RemoveColorGradeAndBridge(const altraw::EditorHistoryGuardHandle& guard,
                                 const altraw::NodeId& node_id, std::string* error)
      -> bool override;
  auto SetColorGradeEnabled(const altraw::EditorHistoryGuardHandle& guard, const altraw::NodeId& node_id,
                            bool enabled, std::string* error, bool* changed = nullptr)
      -> bool override;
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
  auto Undo(const altraw::EditorHistoryGuardHandle& guard, std::string* error) -> bool override;
  auto Redo(const altraw::EditorHistoryGuardHandle& guard, std::string* error) -> bool override;
  [[nodiscard]] auto LastPublishedRenderReason() const
      -> std::optional<altraw::EditorRenderReason> override;
  auto MoveHeadToCommit(const altraw::EditorHistoryGuardHandle& guard,
                        const altraw::commit_hash_t& commit_id, std::string* error)
      -> bool override;
  auto MoveHeadToRoot(const altraw::EditorHistoryGuardHandle& guard, std::string* error)
      -> bool override;
  auto CheckoutVersion(const altraw::EditorHistoryGuardHandle& guard,
                       const altraw::Hash128& version_id, std::string* error) -> bool override;
  auto ReadActiveVersionId(const altraw::EditorHistoryGuardHandle& guard,
                           altraw::version_ref_id_t* version_id,
                           std::string* error) -> bool override;
  auto ReadHistorySnapshot(const altraw::EditorHistoryGuardHandle& guard,
                           altraw::EditorHistorySnapshot* snapshot, std::string* error)
      -> bool override;
  auto SnapshotHistorySource(const altraw::EditorHistoryGuardHandle&          guard,
                             std::shared_ptr<const altraw::CommitGraph>*      graph,
                             std::shared_ptr<const altraw::PipelineDocument>* root_document,
                             std::string* error) -> bool override;
  auto BuildComparisonInputs(
      const altraw::EditorHistoryGuardHandle&                     guard,
      const std::shared_ptr<const altraw::PipelineGraphSnapshot>& captured_current,
      const altraw::EditorComparisonSource& a, const altraw::EditorComparisonSource& b,
      altraw::EditorComparisonDevelopSettings develop_settings,
      altraw::EditorComparisonInputPair* pair, std::string* error) -> bool override;
  auto BuildAiMaskAnalysisDocument(
      const altraw::EditorHistoryGuardHandle&                     guard,
      const std::shared_ptr<const altraw::PipelineGraphSnapshot>& captured_current,
      std::shared_ptr<const altraw::PipelineGraphSnapshot>* analysis, std::string* error)
      -> bool override;
  auto BuildLutPreviewDocument(
      const altraw::EditorHistoryGuardHandle&                     guard,
      const std::shared_ptr<const altraw::PipelineGraphSnapshot>& captured_current,
      const altraw::LmtUpdate& write, std::shared_ptr<const altraw::PipelineGraphSnapshot>* preview,
      std::string* error) -> bool override;
  auto BuildPresetPreviewDocument(
      const altraw::EditorHistoryGuardHandle&                     guard,
      const std::shared_ptr<const altraw::PipelineGraphSnapshot>& captured_current,
      const altraw::AdjustmentTransferPackage&                    package,
      std::shared_ptr<const altraw::PipelineGraphSnapshot>* preview, std::string* error)
      -> bool override;
  [[nodiscard]] auto HasUncommittedLiveValues(const altraw::EditorHistoryGuardHandle& guard) const
      -> bool override;
  auto HasUnmaterializedChanges(const altraw::EditorHistoryGuardHandle& guard,
                                std::string* error) -> bool override;
  auto DiscardUnmaterializedChanges(const altraw::EditorHistoryGuardHandle& guard,
                                    std::string* error) -> bool override;
  auto CreateRootVersionAndCheckout(const altraw::EditorHistoryGuardHandle& guard,
                                     std::string display_name,
                                     altraw::version_ref_id_t* version_id,
                                     std::string* error) -> bool override;
  auto BranchFromCommitAndCheckout(const altraw::EditorHistoryGuardHandle& guard,
                                   const altraw::commit_hash_t& commit_id,
                                   std::string display_name,
                                   altraw::version_ref_id_t* version_id,
                                   std::string* error) -> bool override;
  auto RenameVersion(const altraw::EditorHistoryGuardHandle& guard,
                     const altraw::Hash128& version_id, std::string display_name,
                     std::string* error) -> bool override;
  auto RemoveVersion(const altraw::EditorHistoryGuardHandle& guard,
                     const altraw::Hash128& version_id, std::string* error) -> bool override;
  auto PasteLiveRootRelativeVersion(
      const altraw::EditorHistoryGuardHandle&  guard,
      const altraw::AdjustmentTransferPackage& package, std::string version_display_name,
      altraw::AdjustmentPasteResult* result, std::string* error,
      std::optional<altraw::EditCommitAttribution> attribution = std::nullopt) -> bool override;
  auto ReadPanelProjection(const altraw::EditorHistoryGuardHandle& guard,
                           altraw::EditorPanelProjection* projection, std::string* error)
      -> bool override;
  auto SetPanelProjectionNode(const altraw::EditorHistoryGuardHandle& guard,
                              const altraw::NodeId& node_id, std::uint64_t session_generation,
                              std::string* error) -> bool override;
  auto WithWorkingDocument(const altraw::EditorHistoryGuardHandle&           guard,
                           const altraw::IEditorHistoryPort::MaskDocumentOp& op, std::string* error)
      -> bool override;
  auto CaptureSaveCheckpoint(const altraw::EditorHistoryGuardHandle& guard, std::string* error)
      -> std::shared_ptr<const altraw::EditorMiniGitSaveCapture> override;
  auto DiscardMaterializedJournalThrough(const altraw::EditorHistoryGuardHandle& guard,
                                         std::uint64_t last_sequence, std::string* error)
      -> bool override;
  auto SyncMaterializedStateAfterCheckpoint(const altraw::EditorHistoryGuardHandle& guard,
                                            std::string* error) -> bool override;

 private:
  /// Publish the preview and committed snapshots of @p guard's image after an operation that may
  /// write the working document (the operation ran while the argument was evaluated) and return
  /// that operation's @p result.
  auto PublishAfterWrite(const altraw::EditorHistoryGuardHandle& guard, bool result) -> bool;
  /// Builds one browser tile preview document from the graph and the root of the held image.
  using RootPreviewBuilder = std::function<std::shared_ptr<const altraw::PipelineGraphSnapshot>(
      const altraw::CommitGraph& graph, const altraw::LoadedRootState& root)>;
  /**
   * @brief Shared body of BuildLutPreviewDocument and BuildPresetPreviewDocument: check the guard,
   *        the held history, and the lineage of @p captured_current, then run @p build under the
   *        history lock. An exception of @p build is the @p error.
   */
  auto BuildRootPreviewDocument(
      const altraw::EditorHistoryGuardHandle&                     guard,
      const std::shared_ptr<const altraw::PipelineGraphSnapshot>& captured_current,
      const char* noun, const RootPreviewBuilder& build,
      std::shared_ptr<const altraw::PipelineGraphSnapshot>* preview, std::string* error) -> bool;

  std::unique_ptr<EditorHistoryState>        state_;
  std::unique_ptr<EditorHistoryProjection>   projection_;
  std::unique_ptr<EditorHistoryMutation>     mutation_;
  std::unique_ptr<EditorHistoryVersionRefs>  version_refs_;
  std::unique_ptr<EditorHistoryTransfer>     transfer_;
  std::unique_ptr<EditorHistoryCheckpoint>   checkpoint_;
  mutable std::mutex                         mutex_;
};

}  // namespace altraw::ui
