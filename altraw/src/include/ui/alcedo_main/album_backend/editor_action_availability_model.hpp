//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QObject>
#include <QString>

#include "app/editor_action_policy.hpp"

namespace altraw::ui {

/// QML projection of EditorActionPolicy decisions. Bind only these properties
/// for editor enablement; do not combine with history-model or package flags.
class EditorActionAvailabilityModel final : public QObject {
  Q_OBJECT
  Q_PROPERTY(bool canSelectImage READ can_select_image NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canEdit READ can_edit NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canUndo READ can_undo NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canRedo READ can_redo NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canMoveHead READ can_move_head NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canDiscardChanges READ can_discard_changes NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canCheckoutVersion READ can_checkout_version NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canCreateRootVersion READ can_create_root_version NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canBranchVersion READ can_branch_version NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canRenameVersion READ can_rename_version NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canRemoveVersion READ can_remove_version NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canPaste READ can_paste NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canRetrySave READ can_retry_save NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canDiscardAndContinue READ can_discard_and_continue NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canCancelPendingNavigation READ can_cancel_pending_navigation NOTIFY
                 AvailabilityChanged)
  Q_PROPERTY(bool canCloseEditor READ can_close_editor NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canSwitchWorkspace READ can_switch_workspace NOTIFY AvailabilityChanged)
  Q_PROPERTY(bool canOpenComparison READ can_open_comparison NOTIFY AvailabilityChanged)
  /// Why the comparison cannot open (for example HDR output); empty when it can.
  Q_PROPERTY(QString openComparisonReason READ open_comparison_reason NOTIFY AvailabilityChanged)

 public:
  explicit EditorActionAvailabilityModel(QObject* parent = nullptr) : QObject(parent) {}

  void Apply(const altraw::EditorActionAvailability& availability) {
    if (availability_ == availability) {
      return;
    }
    availability_ = availability;
    emit AvailabilityChanged();
  }

  [[nodiscard]] auto availability() const -> const altraw::EditorActionAvailability& {
    return availability_;
  }

  [[nodiscard]] bool can_select_image() const {
    return Allowed(altraw::EditorAction::SelectImage);
  }
  [[nodiscard]] bool can_edit() const {
    return Allowed(altraw::EditorAction::PreviewAdjustment) &&
           Allowed(altraw::EditorAction::CommitAdjustment);
  }
  [[nodiscard]] bool can_undo() const { return Allowed(altraw::EditorAction::Undo); }
  [[nodiscard]] bool can_redo() const { return Allowed(altraw::EditorAction::Redo); }
  [[nodiscard]] bool can_move_head() const { return Allowed(altraw::EditorAction::MoveHead); }
  [[nodiscard]] bool can_discard_changes() const {
    return Allowed(altraw::EditorAction::DiscardChanges);
  }
  [[nodiscard]] bool can_checkout_version() const {
    return Allowed(altraw::EditorAction::CheckoutVersion);
  }
  [[nodiscard]] bool can_create_root_version() const {
    return Allowed(altraw::EditorAction::CreateRootVersion);
  }
  [[nodiscard]] bool can_branch_version() const {
    return Allowed(altraw::EditorAction::BranchVersion);
  }
  [[nodiscard]] bool can_rename_version() const {
    return Allowed(altraw::EditorAction::RenameVersion);
  }
  [[nodiscard]] bool can_remove_version() const {
    return Allowed(altraw::EditorAction::RemoveVersion);
  }
  [[nodiscard]] bool can_paste() const { return Allowed(altraw::EditorAction::ApplyPaste); }
  [[nodiscard]] bool can_retry_save() const { return Allowed(altraw::EditorAction::RetrySave); }
  [[nodiscard]] bool can_discard_and_continue() const {
    return Allowed(altraw::EditorAction::DiscardAndContinue);
  }
  [[nodiscard]] bool can_cancel_pending_navigation() const {
    return Allowed(altraw::EditorAction::CancelPendingNavigation);
  }
  [[nodiscard]] bool can_close_editor() const {
    return Allowed(altraw::EditorAction::CloseEditor);
  }
  /// Workspace leave uses CloseEditor admission (same decision as closing).
  [[nodiscard]] bool can_switch_workspace() const { return can_close_editor(); }
  [[nodiscard]] bool can_open_comparison() const {
    return Allowed(altraw::EditorAction::OpenComparison);
  }
  [[nodiscard]] QString open_comparison_reason() const {
    return QString::fromStdString(availability_.For(altraw::EditorAction::OpenComparison).reason);
  }

 signals:
  void AvailabilityChanged();

 private:
  [[nodiscard]] bool Allowed(altraw::EditorAction action) const {
    return availability_.For(action).allowed;
  }

  altraw::EditorActionAvailability availability_{};
};

}  // namespace altraw::ui
