//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <string>

#include "app/editor_history_types.hpp"
#include "edit/history/commit_graph.hpp"
#include "edit/history/commit_types.hpp"
#include "edit/history/edit_commit.hpp"

namespace altraw::ui {

/// Extract the resolved field key from an edit commit.
auto CommitFieldKey(const altraw::EditCommit& commit) -> std::string;

/// Build a history presentation row from an edit commit.
auto CommitRowFromEdit(const altraw::EditCommit& commit,
                       altraw::EditorHistoryTimelinePosition position)
    -> altraw::EditorHistoryCommit;

/// Check whether a Version display name already exists in the graph.
auto VersionNameExists(const altraw::CommitGraph& graph, const std::string& name,
                       const altraw::version_ref_id_t* ignored = nullptr) -> bool;

/// Return a unique Version display name based on a requested name.
auto UniqueVersionName(const altraw::CommitGraph& graph, std::string requested,
                       const altraw::version_ref_id_t* ignored = nullptr) -> std::string;

}  // namespace altraw::ui
