//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QString>
#include <filesystem>
#include <memory>
#include <vector>

#include "app/project_recovery_store.hpp"
#include "app/project_service.hpp"

namespace altraw {

enum class ProjectRecoveryOpenMode { kDetect, kOpenSaved, kRecoverAsCopy };

struct ProjectRecoveryOpenRequest {
  ProjectRecoveryOpenMode mode = ProjectRecoveryOpenMode::kDetect;
  std::filesystem::path   entry;
  std::filesystem::path   copy_path;
};

struct ProjectRecoveryOpenResult {
  project_pack::ProjectWorkspaceLock    recovered_owner;
  std::shared_ptr<ProjectService>       project;
  std::filesystem::path                 package;
  std::vector<ProjectRecoveryEntry>     choices;
  /// Retire this abandoned entry only after the recovered copy has opened successfully.
  std::shared_ptr<ProjectRecoveryStore> copied_from;
  QString                               recovery_error;
};

/// Arm recovery before the packed project accepts changes. Previews are provisional.
void RegisterProjectRecovery(ProjectService& project, const std::filesystem::path& package);

/// Open the saved package or the locked working database and its native journals.
/// A conflict returns choices before any package replacement. A recovery copy requires a new
/// destination under the ordinary package lock.
[[nodiscard]] auto OpenProjectWithRecovery(const std::filesystem::path&      root,
                                           const std::filesystem::path&      package,
                                           const std::filesystem::path&      workspace,
                                           const QString&                    name,
                                           const ProjectRecoveryOpenRequest& request = {})
    -> ProjectRecoveryOpenResult;

}  // namespace altraw
