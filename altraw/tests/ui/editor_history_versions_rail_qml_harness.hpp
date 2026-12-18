//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

/// @file editor_history_versions_rail_qml_harness.hpp
/// @brief Shared fakes and helpers for History / Versions panel QML tests.

#pragma once

#include <gtest/gtest.h>

#include <QColor>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QEventLoop>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QuickQanava>
#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/editor_render_intent.hpp"
#include "app/editor_session_service.hpp"
#include "app/pipeline_document_history.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_commands.hpp"
#include "type/hash_type.hpp"
#include "ui/alcedo_main/album_backend/editor_history_models.hpp"
#include "ui/alcedo_main/album_backend/editor_inspect_cards_model.hpp"
#include "ui/alcedo_main/album_backend/editor_navigator_item.hpp"
#include "ui/alcedo_main/album_backend/editor_node_controller.hpp"
#include "ui/alcedo_main/album_backend/editor_scope_item.hpp"
#include "ui/alcedo_main/album_backend/editor_session_controller.hpp"
#include "ui/alcedo_main/app_theme.hpp"

namespace altraw::ui::test {
namespace rail_harness {

inline auto StableId(std::uint64_t value) -> Hash128 { return Hash128(value, 0); }

inline auto MakeVersion(const Hash128& id, std::string name, const head_commit_hash_t& head,
                        bool active) -> EditorHistoryVersion {
  EditorHistoryVersion version;
  version.version_id       = id;
  version.display_name     = std::move(name);
  version.head_commit_hash = head;
  version.created_at       = static_cast<std::time_t>(id.low64());
  version.updated_at       = version.created_at;
  version.active           = active;
  return version;
}

inline auto MakeCommit(
    const Hash128& id, std::string field_key, std::string before_value_json,
    std::string after_value_json, const head_commit_hash_t& first_parent = std::nullopt,
    EditorHistoryTimelinePosition position = EditorHistoryTimelinePosition::Applied)
    -> EditorHistoryCommit {
  EditorHistoryCommit commit;
  commit.commit_hash       = id;
  commit.first_parent_hash = first_parent;
  commit.created_at_ns     = id.low64();
  commit.field_key         = std::move(field_key);
  commit.before_value_json = std::move(before_value_json);
  commit.after_value_json  = std::move(after_value_json);
  commit.before_enabled    = true;
  commit.after_enabled     = true;
  commit.position          = position;
  return commit;
}

/// One OpenAiMaskEdit call that the fake backend received.
struct AiMaskEditOpenRequest {
  NodeId                grade_id;
  std::optional<MaskId> mask_id;
};

class RecordingEditorSessionBackend final : public IEditorSessionBackend {
 public:
  RecordingEditorSessionBackend() {
    const auto first_version    = StableId(1);
    const auto second_version   = StableId(2);
    const auto first_commit     = StableId(11);
    const auto second_commit    = StableId(12);

    snapshot_.active_version_id = first_version;
    snapshot_.active_head       = second_commit;
    snapshot_.versions          = {
        MakeVersion(first_version, "Base Look", second_commit, true),
        MakeVersion(second_version, "Alternate Look", first_commit, false),
    };
    snapshot_.commits = {
        MakeCommit(second_commit, "contrast", R"({"contrast":0.0})", R"({"contrast":12.0})",
                   first_commit, EditorHistoryTimelinePosition::Current),
        MakeCommit(first_commit, "exposure", R"({"exposure":0.0})", R"({"exposure":0.35})"),
    };
    snapshot_.recovered_head = true;
    snapshot_.can_undo       = true;
  }

  [[nodiscard]] auto state() const -> EditorSessionState override { return state_; }
  [[nodiscard]] auto identity() const -> EditorSessionIdentity override { return identity_; }
  [[nodiscard]] auto active() const -> bool override {
    return state_ != EditorSessionState::NoImage;
  }
  [[nodiscard]] auto has_image() const -> bool override { return has_image_; }
  [[nodiscard]] auto has_pending_recovery() const -> bool override { return recovery_pending_; }
  [[nodiscard]] auto last_error() const -> std::string override { return last_error_; }
  [[nodiscard]] auto action_availability() const -> altraw::EditorActionAvailability override {
    altraw::EditorActionAvailability availability;
    auto                             allow = [&](altraw::EditorAction action, bool enabled) {
      availability.decisions[static_cast<std::size_t>(action)].allowed = enabled;
    };
    allow(altraw::EditorAction::Undo, snapshot_.can_undo);
    allow(altraw::EditorAction::Redo, snapshot_.can_redo);
    allow(altraw::EditorAction::PreviewAdjustment,
          state_ == EditorSessionState::Interactive && has_image_);
    allow(altraw::EditorAction::CommitAdjustment,
          state_ == EditorSessionState::Interactive && has_image_);
    allow(altraw::EditorAction::MoveHead, true);
    allow(altraw::EditorAction::ApplyPaste, true);
    // Version actions need an interactive image, as in EditorActionPolicy (issue #1125).
    for (const auto action :
         {altraw::EditorAction::CheckoutVersion, altraw::EditorAction::CreateRootVersion,
          altraw::EditorAction::BranchVersion, altraw::EditorAction::RenameVersion,
          altraw::EditorAction::RemoveVersion}) {
      allow(action, state_ == EditorSessionState::Interactive && has_image_);
    }
    allow(altraw::EditorAction::RetrySave, recovery_pending_);
    allow(altraw::EditorAction::DiscardAndContinue, recovery_pending_);
    allow(altraw::EditorAction::CancelPendingNavigation, recovery_pending_);
    return availability;
  }

  void SetPresentationSinkId(PresentationSinkId) override {}
  void SetPresentationSize(int, int) override {}

  auto Open(sl_element_id_t element_id, image_id_t image_id) -> EditorSessionResult override {
    identity_.element_id = element_id;
    identity_.image_id   = image_id;
    has_image_           = true;
    state_               = EditorSessionState::Interactive;
    NotifyHistoryChange();
    return Accepted("Opened");
  }

  auto Switch(sl_element_id_t element_id, image_id_t image_id) -> EditorSessionResult override {
    return Open(element_id, image_id);
  }

  auto CheckoutVersion(const version_ref_id_t& version_id) -> EditorSessionResult override {
    const auto it =
        std::find_if(snapshot_.versions.begin(), snapshot_.versions.end(),
                     [&](const auto& version) { return version.version_id == version_id; });
    if (it == snapshot_.versions.end()) return Rejected("Unknown Version");

    for (auto& version : snapshot_.versions) version.active = version.version_id == version_id;
    snapshot_.active_version_id = version_id;
    snapshot_.active_head       = it->head_commit_hash;
    last_checkout_id_           = version_id;
    ++checkout_count_;
    NotifyHistoryChange();
    return Accepted("Checked out");
  }

  auto CreateRootVersion(std::string display_name) -> EditorSessionResult override {
    if (block_version_ops_) {
      ++blocked_create_count_;
      return Rejected("Version create blocked");
    }
    if (async_version_ops_) {
      // EditorSessionService answers with SaveStarted and publishes the terminal result
      // through the result observer when the save checkpoint ends.
      pending_create_name_ = std::move(display_name);
      pending_task_id_     = ++next_task_id_;
      auto result          = Accepted("Save started");
      result.kind          = EditorSessionResultKind::SaveStarted;
      result.task_id       = pending_task_id_;
      return result;
    }
    ApplyCreateRootVersion(std::move(display_name));
    return Accepted("Root Version created");
  }

  /// Ends the pending async CreateRootVersion: publishes the terminal result through the result
  /// observer, as EditorSessionService does. A success then creates the Version and changes the
  /// history; a failure changes nothing.
  void CompletePendingCreateRootVersion(bool success, const char* message) {
    auto result = Accepted(message);
    result.kind = success ? EditorSessionResultKind::SaveFinished : EditorSessionResultKind::Failed;
    result.task_id = pending_task_id_;
    NotifyResult(result);
    if (success) {
      ApplyCreateRootVersion(std::move(pending_create_name_));
    }
    pending_create_name_.clear();
  }

  void SetAsyncVersionOps(bool async) { async_version_ops_ = async; }

  void ApplyCreateRootVersion(std::string display_name) {
    const auto id = StableId(next_version_id_++);
    for (auto& version : snapshot_.versions) version.active = false;
    snapshot_.versions.push_back(MakeVersion(id, std::move(display_name), std::nullopt, true));
    snapshot_.active_version_id = id;
    snapshot_.active_head       = std::nullopt;
    snapshot_.can_undo          = false;
    snapshot_.can_redo          = false;
    snapshot_.recovered_head    = false;
    last_created_id_            = id;
    ++create_count_;
    NotifyHistoryChange();
  }

  auto BranchFromCommit(const commit_hash_t& commit_id, std::string display_name)
      -> EditorSessionResult override {
    last_branch_name_ = display_name;
    const auto id     = StableId(next_version_id_++);
    for (auto& version : snapshot_.versions) version.active = false;
    snapshot_.versions.push_back(MakeVersion(id, std::move(display_name), commit_id, true));
    snapshot_.active_version_id = id;
    snapshot_.active_head       = commit_id;
    last_branch_commit_         = commit_id;
    last_created_id_            = id;
    ++branch_count_;
    ++create_count_;
    NotifyHistoryChange();
    return Accepted("Branch created");
  }

  auto RenameVersion(const version_ref_id_t& version_id, std::string display_name)
      -> EditorSessionResult override {
    if (block_version_ops_) {
      ++blocked_rename_count_;
      return Rejected("Version rename blocked");
    }
    const auto it =
        std::find_if(snapshot_.versions.begin(), snapshot_.versions.end(),
                     [&](const auto& version) { return version.version_id == version_id; });
    if (it == snapshot_.versions.end()) return Rejected("Unknown Version");
    it->display_name = std::move(display_name);
    last_rename_id_  = version_id;
    ++rename_count_;
    NotifyHistoryChange();
    return Accepted("Version renamed");
  }

  auto RemoveVersion(const version_ref_id_t& version_id) -> EditorSessionResult override {
    const auto it =
        std::find_if(snapshot_.versions.begin(), snapshot_.versions.end(),
                     [&](const auto& version) { return version.version_id == version_id; });
    if (it == snapshot_.versions.end() || it->active) return Rejected("Version cannot be removed");
    snapshot_.versions.erase(it);
    last_removed_id_ = version_id;
    ++remove_count_;
    NotifyHistoryChange();
    return Accepted("Version removed");
  }

  auto PasteAdjustments(const AdjustmentTransferPackage&, std::string,
                        std::optional<EditCommitAttribution>) -> EditorSessionResult override {
    ++paste_count_;
    NotifyHistoryChange();
    return Accepted("Adjustments pasted");
  }

  auto RetrySave() -> EditorSessionResult override {
    ++retry_save_count_;
    recovery_pending_ = false;
    last_error_.clear();
    NotifyHistoryChange();
    return Accepted("Save retried");
  }

  auto DiscardAndContinue() -> EditorSessionResult override {
    ++discard_count_;
    recovery_pending_ = false;
    last_error_.clear();
    NotifyHistoryChange();
    return Accepted("Discarded and continued");
  }

  auto CancelPendingNavigation() -> EditorSessionResult override {
    ++cancel_recovery_count_;
    recovery_pending_ = false;
    last_error_.clear();
    NotifyHistoryChange();
    return Accepted("Pending navigation cancelled");
  }

  auto Patch(EditorAdjustmentPatch) -> EditorSessionResult override {
    ++patch_count_;
    return Accepted("Patched");
  }

  auto RequestViewChange(EditorRenderReason, std::optional<ViewportRenderRegion>)
      -> EditorSessionResult override {
    ++view_change_count_;
    return Accepted("View changed");
  }

  auto EnqueueMaskCreation(EditorMaskCreationCommand command) -> EditorSessionResult override {
    mask_commands_pending_ = true;
    mask_commands_.push_back(std::move(command));
    return Accepted("Mask command queued");
  }

  [[nodiscard]] auto mask_creation_commands_pending() const -> bool override {
    return mask_commands_pending_;
  }

  [[nodiscard]] auto mask_creation_node_id() const -> NodeId override {
    return selected_mask_node_id_;
  }

  [[nodiscard]] auto mask_creation_mask_id() const -> MaskId override { return selected_mask_id_; }

  [[nodiscard]] auto mask_creation_state() const -> EditorMaskCreationState override {
    return selected_mask_id_.Empty() ? EditorMaskCreationState::Inactive
                                    : EditorMaskCreationState::Editing;
  }

  [[nodiscard]] auto mask_creation_source() const -> std::optional<MaskSource> override {
    if (selected_mask_node_id_.Empty() || selected_mask_id_.Empty()) {
      return std::nullopt;
    }
    const auto* node  = document_->Graph().FindNode(selected_mask_node_id_);
    const auto* grade = dynamic_cast<const ColorGradeNodeModel*>(node);
    const auto* mask  = grade == nullptr ? nullptr : grade->FindMask(selected_mask_id_);
    return mask == nullptr ? std::nullopt : std::optional<MaskSource>{mask->source};
  }

  /// Records the request and refuses it, so the AI Mask tool starts no sidecar.
  auto OpenAiMaskEdit(const NodeId& grade_id, std::optional<MaskId> mask_id,
                      EditorAiMaskEditOpenCompletion on_complete) -> EditorSessionResult override {
    ai_mask_edit_open_requests_.push_back({grade_id, std::move(mask_id)});
    EditorAiMaskEditOpenResult refused;
    refused.result = Rejected("The fake backend does not open AI Mask edits");
    const auto returned = refused.result;
    on_complete(std::move(refused));
    return returned;
  }

  auto RenameColorGrade(const NodeId& node_id, std::string display_name)
      -> EditorSessionResult override {
    if (fail_node_commands_) return Rejected("mini-Git journal append failed");
    const auto errors = altraw::RenameColorGrade(*document_, node_id, std::move(display_name));
    if (!errors.empty()) return Rejected(errors.front().message.c_str());
    last_renamed_node_id_ = node_id;
    ++rename_grade_count_;
    NotifyHistoryChange();
    return Accepted("Color Grade renamed");
  }

  auto EditNodeGraph(NodeGraphTopologyChange change) -> EditorSessionResult override {
    if (fail_node_commands_) return Rejected("mini-Git journal append failed");
    const auto errors =
        ApplyNodeGraphTopologyChange(*document_, change, PipelineEditApplyDirection::Forward);
    if (!errors.empty()) return Rejected(errors.front().message.c_str());
    last_topology_change_ = std::move(change);
    ++edit_node_graph_count_;
    NotifyHistoryChange();
    EditorSessionResult result = Accepted("Node graph topology updated");
    result.kind                = EditorSessionResultKind::RenderRouted;
    return result;
  }

  auto InsertColorGradeAtTop(const NodeId& new_id, const NodeId& expected_predecessor_id)
      -> EditorSessionResult override {
    if (fail_node_commands_) return Rejected("mini-Git journal append failed");
    const auto backbone = document_->Graph().ImageBackboneNodeIds();
    if (backbone.size() < 2 || backbone[backbone.size() - 2] != expected_predecessor_id) {
      return Rejected("Mask Group anchor no longer matches the backbone");
    }
    const auto errors = altraw::AddCleanColorGrade(*document_, backbone.back(), new_id);
    if (!errors.empty()) return Rejected(errors.front().message.c_str());
    last_inserted_node_id_ = new_id;
    ++insert_grade_count_;
    NotifyHistoryChange();
    EditorSessionResult result = Accepted("Mask Group inserted");
    result.kind                = EditorSessionResultKind::RenderRouted;
    return result;
  }

  auto RemoveColorGradeAndBridge(const NodeId& node_id) -> EditorSessionResult override {
    if (fail_node_commands_) return Rejected("mini-Git journal append failed");
    const auto errors = document_->ValidateUserDeletion(node_id);
    if (!errors.empty()) return Rejected(errors.front().message.c_str());
    const auto remove_errors = altraw::RemoveColorGradeAndBridge(*document_, node_id);
    if (!remove_errors.empty()) return Rejected(remove_errors.front().message.c_str());
    last_removed_group_node_id_ = node_id;
    ++remove_grade_count_;
    NotifyHistoryChange();
    EditorSessionResult result = Accepted("Mask Group removed");
    result.kind                = EditorSessionResultKind::RenderRouted;
    return result;
  }

  auto SetColorGradeDeletionProtected(const NodeId& node_id, bool deletion_protected)
      -> EditorSessionResult override {
    if (fail_node_commands_) return Rejected("mini-Git journal append failed");
    auto* node  = document_->Graph().FindNode(node_id);
    auto* grade = dynamic_cast<ColorGradeNodeModel*>(node);
    if (grade == nullptr) return Rejected("Only a Color Grade has editable deletion protection");
    grade->SetDeletionProtected(deletion_protected);
    last_locked_node_id_ = node_id;
    last_lock_value_     = deletion_protected;
    ++lock_grade_count_;
    NotifyHistoryChange();
    return Accepted("Color Grade deletion protection updated");
  }

  auto SetColorGradeEnabled(const NodeId& node_id, bool enabled) -> EditorSessionResult override {
    if (fail_node_commands_) return Rejected("mini-Git journal append failed");
    const auto errors = altraw::SetColorGradeEnabled(*document_, node_id, enabled);
    if (!errors.empty()) return Rejected(errors.front().message.c_str());
    last_visibility_node_id_ = node_id;
    last_visibility_value_   = enabled;
    ++visibility_grade_count_;
    NotifyHistoryChange();
    EditorSessionResult result = Accepted(enabled ? "Color Grade shown" : "Color Grade hidden");
    result.kind                = EditorSessionResultKind::RenderRouted;
    return result;
  }

  auto Close(bool) -> EditorSessionResult override {
    state_     = EditorSessionState::NoImage;
    has_image_ = false;
    NotifyHistoryChange();
    return Accepted("Closed");
  }

  auto Shutdown() -> EditorSessionResult override { return Close(true); }
  auto Discard() -> EditorSessionResult override { return Accepted("Discarded"); }

  auto Undo() -> EditorSessionResult override {
    ++undo_count_;
    snapshot_.can_undo = false;
    snapshot_.can_redo = true;
    NotifyHistoryChange();
    return Accepted("Undone");
  }

  auto Redo() -> EditorSessionResult override {
    ++redo_count_;
    snapshot_.can_undo = true;
    snapshot_.can_redo = false;
    NotifyHistoryChange();
    return Accepted("Redone");
  }

  /// Undo back to the image root: the active Version has no working head, and every commit is
  /// in the redo suffix.
  void UndoToImageRoot() {
    snapshot_.active_head = std::nullopt;
    for (auto& commit : snapshot_.commits) {
      commit.position = EditorHistoryTimelinePosition::Future;
    }
    snapshot_.can_undo = false;
    snapshot_.can_redo = true;
    NotifyHistoryChange();
  }

  auto MoveHeadToRoot() -> EditorSessionResult override {
    ++move_head_to_root_count_;
    UndoToImageRoot();
    return Accepted("Head moved");
  }

  auto MoveHeadToCommit(const commit_hash_t& commit_id) -> EditorSessionResult override {
    ++move_head_count_;
    last_move_head_commit_ = commit_id;
    snapshot_.active_head  = commit_id;
    for (auto& commit : snapshot_.commits) {
      commit.position = (commit.commit_hash == commit_id) ? EditorHistoryTimelinePosition::Current
                                                          : EditorHistoryTimelinePosition::Applied;
    }
    NotifyHistoryChange();
    return Accepted("Head moved");
  }

  [[nodiscard]] auto history_snapshot() -> EditorHistorySnapshot override { return snapshot_; }
  [[nodiscard]] auto history_revision() const -> std::uint64_t override {
    return history_revision_;
  }
  [[nodiscard]] auto active_version_id() const -> version_ref_id_t override {
    return snapshot_.active_version_id;
  }
  [[nodiscard]] auto pipeline_document() const
      -> std::shared_ptr<const PipelineDocument> override {
    return document_;
  }

  [[nodiscard]] auto last_checkout_id() const -> Hash128 { return last_checkout_id_; }
  [[nodiscard]] auto last_created_id() const -> Hash128 { return last_created_id_; }
  [[nodiscard]] auto last_rename_id() const -> Hash128 { return last_rename_id_; }
  [[nodiscard]] auto last_removed_id() const -> Hash128 { return last_removed_id_; }
  [[nodiscard]] auto checkout_count() const -> int { return checkout_count_; }
  [[nodiscard]] auto create_count() const -> int { return create_count_; }
  [[nodiscard]] auto rename_count() const -> int { return rename_count_; }
  [[nodiscard]] auto remove_count() const -> int { return remove_count_; }
  [[nodiscard]] auto undo_count() const -> int { return undo_count_; }
  [[nodiscard]] auto redo_count() const -> int { return redo_count_; }
  [[nodiscard]] auto paste_count() const -> int { return paste_count_; }
  [[nodiscard]] auto retry_save_count() const -> int { return retry_save_count_; }
  [[nodiscard]] auto discard_count() const -> int { return discard_count_; }
  [[nodiscard]] auto cancel_recovery_count() const -> int { return cancel_recovery_count_; }
  [[nodiscard]] auto move_head_count() const -> int { return move_head_count_; }
  [[nodiscard]] auto move_head_to_root_count() const -> int { return move_head_to_root_count_; }
  [[nodiscard]] auto branch_count() const -> int { return branch_count_; }
  [[nodiscard]] auto last_move_head_commit() const -> Hash128 { return last_move_head_commit_; }
  [[nodiscard]] auto last_branch_commit() const -> Hash128 { return last_branch_commit_; }
  [[nodiscard]] auto last_branch_name() const -> const std::string& { return last_branch_name_; }
  [[nodiscard]] auto blocked_create_count() const -> int { return blocked_create_count_; }
  [[nodiscard]] auto blocked_rename_count() const -> int { return blocked_rename_count_; }
  [[nodiscard]] auto patch_count() const -> int { return patch_count_; }
  [[nodiscard]] auto view_change_count() const -> int { return view_change_count_; }
  [[nodiscard]] auto rename_grade_count() const -> int { return rename_grade_count_; }
  [[nodiscard]] auto edit_node_graph_count() const -> int { return edit_node_graph_count_; }
  [[nodiscard]] auto insert_grade_count() const -> int { return insert_grade_count_; }
  [[nodiscard]] auto remove_grade_count() const -> int { return remove_grade_count_; }
  [[nodiscard]] auto lock_grade_count() const -> int { return lock_grade_count_; }
  [[nodiscard]] auto visibility_grade_count() const -> int { return visibility_grade_count_; }
  [[nodiscard]] auto last_visibility_node_id() const -> NodeId { return last_visibility_node_id_; }
  [[nodiscard]] auto last_visibility_value() const -> bool { return last_visibility_value_; }
  [[nodiscard]] auto last_inserted_node_id() const -> NodeId { return last_inserted_node_id_; }
  [[nodiscard]] auto last_removed_group_node_id() const -> NodeId {
    return last_removed_group_node_id_;
  }
  [[nodiscard]] auto last_locked_node_id() const -> NodeId { return last_locked_node_id_; }
  [[nodiscard]] auto last_lock_value() const -> bool { return last_lock_value_; }
  [[nodiscard]] auto last_topology_change() const -> const NodeGraphTopologyChange& {
    return last_topology_change_;
  }
  [[nodiscard]] auto last_renamed_node_id() const -> NodeId { return last_renamed_node_id_; }
  [[nodiscard]] auto mask_commands() const -> const std::vector<EditorMaskCreationCommand>& {
    return mask_commands_;
  }
  [[nodiscard]] auto ai_mask_edit_open_requests() const
      -> const std::vector<AiMaskEditOpenRequest>& {
    return ai_mask_edit_open_requests_;
  }
  [[nodiscard]] auto document() const -> const std::shared_ptr<PipelineDocument>& {
    return document_;
  }

  void SetRecovery(bool pending, std::string error = {}) {
    recovery_pending_ = pending;
    last_error_       = std::move(error);
    NotifyHistoryChange();
  }

  void SetSessionState(EditorSessionState state, bool has_image) {
    state_     = state;
    has_image_ = has_image;
    NotifyChange();
  }

  void SetCommitAttribution(std::size_t index, std::string author, std::string note) {
    snapshot_.commits.at(index).author = std::move(author);
    snapshot_.commits.at(index).note   = std::move(note);
    NotifyHistoryChange();
  }
  void SetBlockVersionOps(bool block) { block_version_ops_ = block; }
  void SetFailNodeCommands(bool fail) { fail_node_commands_ = fail; }
  void AddMaskToPrimaryGrade(MaskModel mask) {
    auto* grade = document_->PrimaryGrade();
    if (grade == nullptr) {
      return;
    }
    grade->AddMask(std::move(mask), grade->Masks().size());
    NotifyHistoryChange();
  }

  /// Write `invert` the way a history Undo/Redo lands: document change, then one notification.
  void SetStoredMaskInvert(const NodeId& node_id, const MaskId& mask_id, bool invert) {
    auto* grade = dynamic_cast<ColorGradeNodeModel*>(document_->Graph().FindNode(node_id));
    if (grade == nullptr || grade->FindMask(mask_id) == nullptr) {
      return;
    }
    grade->SetMaskInvert(mask_id, invert);
    NotifyHistoryChange();
  }

  void AddMaskToGrade(const NodeId& node_id, MaskModel mask) {
    auto* node  = document_->Graph().FindNode(node_id);
    auto* grade = dynamic_cast<ColorGradeNodeModel*>(node);
    if (grade == nullptr) {
      return;
    }
    grade->AddMask(std::move(mask), grade->Masks().size());
    NotifyHistoryChange();
  }

  /// Insert one clean Color Grade immediately before @p before_node_id on the
  /// backbone; mirrors the committed InsertColorGradeAtTop history effect.
  void AddColorGradeBefore(const NodeId& before_node_id, const NodeId& new_id) {
    const auto errors = altraw::AddCleanColorGrade(*document_, before_node_id, new_id);
    if (!errors.empty()) {
      return;
    }
    NotifyHistoryChange();
  }

  void CompleteMaskCommands() {
    for (const auto& command : mask_commands_) {
      if (command.kind == EditorMaskCreationCommandKind::SelectMask) {
        selected_mask_node_id_ = command.node_id;
        selected_mask_id_      = command.mask_id;
      } else if (command.kind == EditorMaskCreationCommandKind::RemoveMask) {
        // Mirror the owner: ValidateUserDeletion runs before any mutation so a
        // locked Mask keeps the document and selection unchanged.
        const auto errors =
            document_->ValidateUserDeletion(command.node_id, command.mask_id);
        if (!errors.empty()) {
          continue;
        }
        auto* node  = document_->Graph().FindNode(command.node_id);
        auto* grade = dynamic_cast<ColorGradeNodeModel*>(node);
        if (grade != nullptr && grade->FindMask(command.mask_id) != nullptr) {
          grade->RemoveMask(command.mask_id);
        }
        if (selected_mask_id_ == command.mask_id) {
          selected_mask_node_id_ = {};
          selected_mask_id_      = {};
        }
      } else if (command.kind == EditorMaskCreationCommandKind::SetMaskField) {
        auto* node  = document_->Graph().FindNode(command.node_id);
        auto* grade = dynamic_cast<ColorGradeNodeModel*>(node);
        if (grade == nullptr || grade->FindMask(command.mask_id) == nullptr) {
          continue;
        }
        try {
          if (command.field_key == "enabled") {
            grade->SetMaskEnabled(command.mask_id, command.field_value.get<bool>());
          } else if (command.field_key == "invert") {
            grade->SetMaskInvert(command.mask_id, command.field_value.get<bool>());
          } else if (command.field_key == "opacity") {
            grade->SetMaskOpacity(command.mask_id, command.field_value.get<float>());
          } else if (command.field_key == "display_name") {
            grade->SetMaskDisplayName(command.mask_id, command.field_value.get<std::string>());
          }
        } catch (const std::exception&) {
        }
      } else if (command.kind == EditorMaskCreationCommandKind::ToggleMaskInvert) {
        auto*       node  = document_->Graph().FindNode(command.node_id);
        auto*       grade = dynamic_cast<ColorGradeNodeModel*>(node);
        const auto* mask  = grade == nullptr ? nullptr : grade->FindMask(command.mask_id);
        if (mask != nullptr) {
          grade->SetMaskInvert(command.mask_id, !mask->invert);
        }
      } else if (command.kind == EditorMaskCreationCommandKind::FinishMode ||
                 command.kind == EditorMaskCreationCommandKind::CancelMode) {
        selected_mask_node_id_ = {};
        selected_mask_id_      = {};
      }
    }
    mask_commands_.clear();
    mask_commands_pending_ = false;
    NotifyHistoryChange();
  }

 private:
  auto Accepted(const char* message) const -> EditorSessionResult {
    EditorSessionResult result;
    result.kind     = EditorSessionResultKind::Accepted;
    result.state    = state_;
    result.identity = identity_;
    result.message  = message;
    return result;
  }

  auto Rejected(const char* message) const -> EditorSessionResult {
    auto result = Accepted(message);
    result.kind = EditorSessionResultKind::Rejected;
    return result;
  }

  /// Bump the history revision then notify, mirroring EditorSessionService's
  /// BumpHistoryRevision + NotifyChange on history-display-affecting changes.
  /// Every NotifyChange in this fake follows a real mutation, so the
  /// controller emits exactly one HistoryChanged per mutation.
  void NotifyHistoryChange() {
    ++history_revision_;
    NotifyChange();
  }

  std::uint64_t                     history_revision_ = 0;

  EditorSessionState                state_            = EditorSessionState::Interactive;
  bool                              has_image_        = true;
  EditorSessionIdentity             identity_{1, 2};
  EditorHistorySnapshot             snapshot_;
  std::shared_ptr<PipelineDocument> document_ =
      std::make_shared<PipelineDocument>(CreateDefaultPipelineDocument());
  std::uint64_t                          next_version_id_ = 20;
  Hash128                                last_checkout_id_;
  Hash128                                last_created_id_;
  Hash128                                last_rename_id_;
  Hash128                                last_removed_id_;
  Hash128                                last_move_head_commit_;
  std::vector<EditorMaskCreationCommand> mask_commands_;
  std::vector<AiMaskEditOpenRequest>     ai_mask_edit_open_requests_;
  NodeId                                 selected_mask_node_id_;
  MaskId                                 selected_mask_id_;
  bool                                   mask_commands_pending_ = false;
  Hash128                                last_branch_commit_;
  std::string                            last_branch_name_;
  int                                    checkout_count_   = 0;
  int                                    create_count_     = 0;
  int                                    rename_count_     = 0;
  int                                    remove_count_     = 0;
  int                                    move_head_count_  = 0;
  int                                    move_head_to_root_count_ = 0;
  int                                    branch_count_     = 0;
  int                                    undo_count_       = 0;
  int                                    redo_count_       = 0;
  int                                    paste_count_      = 0;
  bool                                   recovery_pending_ = false;
  std::string                            last_error_;
  int                                    retry_save_count_      = 0;
  int                                    discard_count_         = 0;
  int                                    cancel_recovery_count_ = 0;
  bool                                   block_version_ops_     = false;
  bool                                   async_version_ops_     = false;
  std::string                            pending_create_name_;
  std::uint64_t                          next_task_id_          = 500;
  std::uint64_t                          pending_task_id_       = 0;
  bool                                   fail_node_commands_    = false;
  int                                    blocked_create_count_  = 0;
  int                                    blocked_rename_count_  = 0;
  int                                    patch_count_           = 0;
  int                                    view_change_count_     = 0;
  int                                    rename_grade_count_    = 0;
  int                                    edit_node_graph_count_ = 0;
  int                                    insert_grade_count_    = 0;
  int                                    remove_grade_count_    = 0;
  int                                    lock_grade_count_      = 0;
  int                                    visibility_grade_count_ = 0;
  bool                                   last_visibility_value_  = true;
  NodeId                                 last_visibility_node_id_;
  NodeGraphTopologyChange                last_topology_change_{};
  NodeId                                 last_renamed_node_id_;
  NodeId                                 last_inserted_node_id_;
  NodeId                                 last_removed_group_node_id_;
  NodeId                                 last_locked_node_id_;
  bool                                   last_lock_value_ = false;
};

class RecordingInteractionPolicy final : public QObject {
  Q_OBJECT
  Q_PROPERTY(bool canCheckoutVersion READ canCheckoutVersion CONSTANT)
  Q_PROPERTY(QString checkoutVersionReason READ checkoutVersionReason CONSTANT)

 public:
  [[nodiscard]] auto canCheckoutVersion() const -> bool { return true; }
  [[nodiscard]] auto checkoutVersionReason() const -> QString { return {}; }
};

class RecordingAdjustmentTransfer final : public QObject {
  Q_OBJECT
  Q_PROPERTY(bool packageAvailable READ packageAvailable CONSTANT)

 public:
  [[nodiscard]] auto      packageAvailable() const -> bool { return true; }

  Q_INVOKABLE QVariantMap PasteIntoEditor(QObject*) {
    ++paste_count_;
    return {{QStringLiteral("success"), true},
            {QStringLiteral("message"), QStringLiteral("Adjustments pasted")}};
  }

  [[nodiscard]] auto paste_count() const -> int { return paste_count_; }

 private:
  int paste_count_ = 0;
};

inline constexpr char kHarnessQml[]         = R"(
import QtQuick
import QtQuick.Controls

ApplicationWindow {
    id: root
    objectName: "editorHistoryVersionsRailHarness"
    width: 900
    height: 680
    visible: true

    property alias rail: railLoader.item

    Loader {
        id: railLoader
        anchors.fill: parent
        asynchronous: false
        source: railSourceUrl

        onLoaded: {
            if (!item) {
                return
            }
            item.editorSession = editorSessionFake
            item.interactionPolicy = interactionPolicyFake
            item.adjustmentTransfer = adjustmentTransferFake
        }
    }
}
)";

inline constexpr char kRecoveryHarnessQml[] = R"(
import QtQuick
import QtQuick.Controls

ApplicationWindow {
    id: root
    objectName: "editorSaveRecoveryHarness"
    width: 1200
    height: 120
    visible: true

    Loader {
        id: recoveryLoader
        anchors.fill: parent
        asynchronous: false
        source: recoverySourceUrl

        onLoaded: {
            if (item) item.editorSession = editorSessionFake
        }
    }
}
)";

inline auto           QmlDirectory() -> QString {
  return QString::fromStdString(
      (std::filesystem::path(ALCEDO_TEST_SRC_DIR) / "ui" / "alcedo_main" / "qml").string());
}

inline auto RailUrl() -> QUrl {
  return QUrl::fromLocalFile(QmlDirectory() + "/EditorWorkspaceRail.qml");
}

inline auto RecoveryBarUrl() -> QUrl {
  return QUrl::fromLocalFile(QmlDirectory() + "/EditorSaveRecoveryBar.qml");
}

inline void ProcessEvents() { QCoreApplication::processEvents(QEventLoop::AllEvents); }

inline void Click(QQuickWindow* window, QQuickItem* item, QPointF local = QPointF(-1.0, -1.0)) {
  ASSERT_NE(window, nullptr);
  ASSERT_NE(item, nullptr);
  if (local.x() < 0.0) local = QPointF(item->width() / 2.0, item->height() / 2.0);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, item->mapToScene(local).toPoint());
  ProcessEvents();
}

inline void TypeText(QQuickWindow* window, const QString& text) {
  for (const QChar character : text) {
    if (character >= QLatin1Char('a') && character <= QLatin1Char('z')) {
      const auto key =
          static_cast<Qt::Key>(Qt::Key_A + character.unicode() - QLatin1Char('a').unicode());
      QTest::keyClick(window, key);
    } else if (character >= QLatin1Char('A') && character <= QLatin1Char('Z')) {
      const auto key =
          static_cast<Qt::Key>(Qt::Key_A + character.unicode() - QLatin1Char('A').unicode());
      QTest::keyClick(window, key, Qt::ShiftModifier);
    } else if (character == QLatin1Char(' ')) {
      QTest::keyClick(window, Qt::Key_Space);
    } else if (character >= QLatin1Char('0') && character <= QLatin1Char('9')) {
      const auto key =
          static_cast<Qt::Key>(Qt::Key_0 + character.unicode() - QLatin1Char('0').unicode());
      QTest::keyClick(window, key);
    }
  }
  ProcessEvents();
}

inline auto FindVisualItem(QQuickItem* parent, const QString& object_name) -> QQuickItem* {
  if (parent == nullptr) return nullptr;
  for (auto* child : parent->childItems()) {
    if (child->objectName() == object_name) return child;
    if (auto* nested = FindVisualItem(child, object_name)) return nested;
  }
  return nullptr;
}

/// Fixture that loads the production history/versions rail with recording fakes.
class RailQmlFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    AppTheme::RegisterFonts();
    AppTheme::Instance().setReduceMotion(true);
    RegisterEditorHistoryQmlTypes();
    RegisterEditorNodeQmlTypes();
    // The Inspect cards of the rail plot scopes (#1379).
    EditorScopeItem::RegisterQmlType();
    EditorNavigatorItem::RegisterQmlType();

    engine_.addImportPath(QStringLiteral("qrc:/"));
    engine_.addImportPath(QmlDirectory());
    QuickQanava::initialize(&engine_);
    engine_.rootContext()->setContextProperty(QStringLiteral("appTheme"), &AppTheme::Instance());
    engine_.rootContext()->setContextProperty(QStringLiteral("editorSessionFake"), &controller_);
    engine_.rootContext()->setContextProperty(QStringLiteral("interactionPolicyFake"), &policy_);
    engine_.rootContext()->setContextProperty(QStringLiteral("adjustmentTransferFake"), &transfer_);
    engine_.rootContext()->setContextProperty(QStringLiteral("railSourceUrl"), RailUrl());
    engine_.rootContext()->setContextProperty(QStringLiteral("recoverySourceUrl"),
                                              RecoveryBarUrl());
    QObject::connect(&engine_, &QQmlEngine::warnings, [this](const QList<QQmlError>& warnings) {
      for (const auto& warning : warnings) warnings_.push_back(warning.toString());
    });

    engine_.loadData(QByteArray{kHarnessQml},
                     QUrl(QStringLiteral("file:///EditorHistoryVersionsRailHarness.qml")));
    if (!engine_.rootObjects().empty()) {
      window_ = qobject_cast<QQuickWindow*>(engine_.rootObjects().front());
      if (window_ != nullptr) {
        window_->show();
        window_->requestActivate();
      }
    }
    ProcessEvents();
    if (window_ != nullptr) {
      QDeadlineTimer deadline{5000};
      while (Find(QStringLiteral("editorWorkspaceRail")) == nullptr && !deadline.hasExpired()) {
        ProcessEvents();
      }
    }
    if (window_ != nullptr && Find(QStringLiteral("editorWorkspaceRail")) == nullptr &&
        !warnings_.isEmpty()) {
      ADD_FAILURE() << warnings_.join('\n').toStdString();
    }
    // The fake reports an open Interactive session; route it through Open so
    // the controller's active_ flag matches and has_image() is true. Without
    // this, every backend notification takes the OnImageClosed path and resets
    // Mask edit state that the real session keeps while the editor is open.
    controller_.Open(1, 2);
    ProcessEvents();
  }

  auto Find(const QString& object_name) -> QQuickItem* {
    if (window_ == nullptr) return nullptr;
    if (auto* direct = window_->findChild<QQuickItem*>(object_name)) return direct;
    return FindVisualItem(window_->contentItem(), object_name);
  }

  auto Cards() -> QList<QQuickItem*> {
    QList<QQuickItem*>               cards;
    std::function<void(QQuickItem*)> visit = [&](QQuickItem* parent) {
      if (parent == nullptr) return;
      for (auto* child : parent->childItems()) {
        if (child->objectName() == QStringLiteral("editorVersionCard")) cards.push_back(child);
        visit(child);
      }
    };
    if (window_ != nullptr) visit(window_->contentItem());
    return cards;
  }

  auto HistoryCards() -> QList<QQuickItem*> {
    QList<QQuickItem*>               delegates;
    std::function<void(QQuickItem*)> visit = [&](QQuickItem* parent) {
      if (parent == nullptr) return;
      for (auto* child : parent->childItems()) {
        if (child->objectName() == QStringLiteral("editorHistoryTransactionDelegate")) {
          delegates.push_back(child);
        }
        visit(child);
      }
    };
    if (window_ != nullptr) visit(window_->contentItem());
    return delegates;
  }

  /// Processes events until @p condition holds. Returns the last result, so a gtest assertion
  /// reports a timeout (QTRY_* returns from the test without a gtest failure).
  template <class Condition>
  auto WaitFor(Condition&& condition, int timeout_ms = 2000) -> bool {
    QDeadlineTimer deadline{timeout_ms};
    while (!condition() && !deadline.hasExpired()) {
      ProcessEvents();
    }
    return condition();
  }

  void WaitForName(const QString& object_name, int timeout_ms = 8000) {
    QDeadlineTimer deadline{timeout_ms};
    while (Find(object_name) == nullptr && !deadline.hasExpired()) {
      ProcessEvents();
    }
  }

  void OpenVersionsPage() {
    controller_.set_editor_tool_panel_page(QStringLiteral("versions"));
    ProcessEvents();
    WaitForName(QStringLiteral("editorVersionsPageBody"));
    WaitForName(QStringLiteral("editorVersionsList"));
    QDeadlineTimer deadline{2000};
    while (Cards().isEmpty() && !deadline.hasExpired()) {
      ProcessEvents();
    }
  }

  void OpenHistoryPage() {
    controller_.set_editor_tool_panel_page(QStringLiteral("history"));
    ProcessEvents();
    WaitForName(QStringLiteral("editorHistoryPageBody"));
  }

  void OpenNodesPage() {
    controller_.set_editor_tool_panel_page(QStringLiteral("nodes"));
    ProcessEvents();
    WaitForName(QStringLiteral("editorNodesPageBody"));
  }

  void OpenMaskGroupsPage() {
    controller_.set_editor_tool_panel_page(QStringLiteral("maskgroups"));
    ProcessEvents();
    WaitForName(QStringLiteral("editorMaskGroupsPageBody"));
    WaitForName(QStringLiteral("editorMaskGroupsList"));
  }

  /// Settings of the fixture in a temporary folder, with the Inspect card area off (#1379), so
  /// the rail opens its panel only for a selected page as the page tests expect. Declared before
  /// controller_, whose Inspect cards model reads the layout when it is constructed.
  struct IsolatedRailSettings {
    IsolatedRailSettings() {
      QSettings::setDefaultFormat(QSettings::IniFormat);
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
      QSettings{}.setValue(QLatin1String(EditorInspectCardsModel::kSettingKey),
                           EditorInspectCardsModel::LayoutJson(
                               EditorInspectCardsModel::DefaultCards(), false));
    }
    QTemporaryDir dir;
  };

  IsolatedRailSettings          settings_;
  RecordingEditorSessionBackend backend_;
  EditorSessionController       controller_{&backend_};
  RecordingInteractionPolicy    policy_;
  RecordingAdjustmentTransfer   transfer_;
  QQmlApplicationEngine         engine_;
  QQuickWindow*                 window_ = nullptr;
  QStringList                   warnings_;
};

}  // namespace rail_harness
}  // namespace altraw::ui::test
