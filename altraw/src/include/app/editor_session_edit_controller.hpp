//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "app/editor_adjustment_types.hpp"
#include "app/editor_pending_input.hpp"
#include "app/editor_render_intent.hpp"
#include "app/editor_session_ports.hpp"
#include "app/editor_session_types.hpp"
#include "type/type.hpp"

namespace altraw {

/// Outcome of an edit operation. The facade maps this to an EditorSessionResult
/// and passes the render command to the render controller.
struct EditorEditOutcome {
  enum class Kind : std::uint8_t {
    Accepted,
    RenderRouted,
    Failed,
    Rejected,
  };
  Kind                    kind            = Kind::Accepted;
  EditorSessionIdentity   identity{};
  EditorRenderReason      reason          = EditorRenderReason::InteractiveAdjustment;
  bool                    schedule_render = true;
  EditorRenderCommand     render_command;
  std::string             message;
};

/// Owns provisional/settled edit routing. All methods run during queue
/// reduction; the type deliberately has no mutation mutex and never calls a live
/// pipeline executor. Committed adjustment state lives in history and the live
/// document — not in this controller.
class EditorSessionEditController final {
 public:
  struct Dependencies {
    std::shared_ptr<IEditorHistoryPort> history;
  };

  explicit EditorSessionEditController(Dependencies dependencies);

  /// Apply an interactive (settled=false) or settled (settled=true) adjustment
  /// patch. Unspecified current-panel targets are completed from the live
  /// document in history. Explicit incomplete targets are rejected. Captures the
  /// before-preview state, commits settled patches to history, and returns a
  /// render command. The render reads the bound document; the command carries no
  /// parameter values.
  auto HandlePatch(EditorAdjustmentPatch patch, bool settled,
                   const EditorHistoryGuardHandle& guard,
                   const EditorSessionIdentity& identity) -> EditorEditOutcome;

  /**
   * @brief Apply one pending-input sequence under the history owner.
   *
   * Captures first-before values, applies every field once, commits Release and
   * NodeSwitch sequences, restores Cancel without committing, and returns a
   * single render command. History capture writes the live document; the render
   * reads that document and the command carries no parameter values.
   */
  auto HandlePendingSequence(const EditorPendingSequence& sequence,
                             const EditorHistoryGuardHandle& guard,
                             const EditorSessionIdentity& identity) -> EditorEditOutcome;

  /// Undo or redo the last history operation. History rebuilds the live pipeline;
  /// the render command carries no adjustment replay.
  auto HandleUndoRedo(bool undo, const EditorHistoryGuardHandle& guard,
                      const EditorSessionIdentity& identity) -> EditorEditOutcome;

  /// Move the working head to an explicit commit in one operation (Phase 7A
  /// P1). The history port applies the traversed before/after deltas; the render
  /// command carries no adjustment replay.
  auto HandleMoveHeadToCommit(const commit_hash_t& target, const EditorHistoryGuardHandle& guard,
                              const EditorSessionIdentity& identity) -> EditorEditOutcome;
  /// Move the working head to the root (no commit). Same outcome shape as
  /// HandleMoveHeadToCommit.
  auto HandleMoveHeadToRoot(const EditorHistoryGuardHandle& guard,
                            const EditorSessionIdentity& identity) -> EditorEditOutcome;

  /// Discard unflushed edits. Returns a render command with Retry (from Failed)
  /// or SettledAdjustment (from Interactive); adjustment replay is empty.
  auto HandleDiscard(const EditorHistoryGuardHandle& guard,
                     const EditorSessionIdentity& identity,
                     EditorSessionState current_state) -> EditorEditOutcome;

 private:
  struct Dependencies deps_;
};

}  // namespace altraw
