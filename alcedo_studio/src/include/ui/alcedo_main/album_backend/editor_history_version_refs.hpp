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

/// Extracted Version reference unit. Handles root Version creation,
/// selected-commit branching, rename, and removal.
class EditorHistoryVersionRefs {
 public:
  explicit EditorHistoryVersionRefs(EditorHistoryState& state);

  /// Create a named ref at the image root, set it active, rebuild the pipeline.
  auto CreateRootVersionAndCheckout(const altraw::EditorHistoryGuardHandle& guard,
                                    std::string display_name,
                                    altraw::version_ref_id_t* version_id, std::string* error)
      -> bool;

  /// Create a named ref at an explicit commit, set it active, rebuild the pipeline.
  auto BranchFromCommitAndCheckout(const altraw::EditorHistoryGuardHandle& guard,
                                   const altraw::commit_hash_t& commit_id,
                                   std::string display_name,
                                   altraw::version_ref_id_t* version_id, std::string* error)
      -> bool;

  /// Rename a Version in the live graph.
  auto RenameVersion(const altraw::EditorHistoryGuardHandle& guard,
                     const altraw::Hash128& version_id, std::string display_name,
                     std::string* error) -> bool;

  /// Remove a Version from the live graph.
  auto RemoveVersion(const altraw::EditorHistoryGuardHandle& guard,
                     const altraw::Hash128& version_id, std::string* error) -> bool;

 private:
  EditorHistoryState& state_;
};

}  // namespace altraw::ui
