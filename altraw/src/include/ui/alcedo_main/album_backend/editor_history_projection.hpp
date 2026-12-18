//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <memory>
#include <string>

#include "app/editor_session_ports.hpp"
#include "app/editor_session_types.hpp"

namespace altraw::ui {

struct HistoryWorkingState;
class EditorHistoryState;

/// Extracted projection unit. Reads the history projection and the panel
/// projection for QML models. Copies mutable graph values under the short WorkingState lock,
/// then parses, sorts, and formats outside that lock.
class EditorHistoryProjection {
 public:
  explicit EditorHistoryProjection(EditorHistoryState& state);

  /// Read the active Version identity without walking refs or commits.
  auto ReadActiveVersionId(const altraw::EditorHistoryGuardHandle& guard,
                           altraw::version_ref_id_t* version_id, std::string* error) -> bool;

  /// Project the named refs and active first-parent path for the QML model.
  auto ReadHistorySnapshot(const altraw::EditorHistoryGuardHandle& guard,
                           altraw::EditorHistorySnapshot* snapshot, std::string* error) -> bool;

  auto ReadPanelProjection(const altraw::EditorHistoryGuardHandle& guard,
                           altraw::EditorPanelProjection* projection, std::string* error) -> bool;

 private:
  EditorHistoryState& state_;
};

}  // namespace altraw::ui
