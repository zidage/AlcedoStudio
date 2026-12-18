//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/project_package_backend.hpp"

namespace altraw {

struct ProjectRecoveryEntry {
  std::filesystem::path   directory;
  std::filesystem::path   package_path;
  std::filesystem::path   db_path;
  std::filesystem::path   meta_path;
  std::string             project_uuid;
  std::optional<uint64_t> published;
  std::optional<uint64_t> prepared;
};

/// Tracks the identity of the live workspace and the two possible package checksums across
/// replacement. DuckDB and Mini-Git own the durable edits stored in this workspace.
class ProjectRecoveryStore {
 public:
  [[nodiscard]] static auto DefaultRoot() -> std::filesystem::path;
  [[nodiscard]] static auto CreateWorkspace(const std::filesystem::path& root,
                                            const std::filesystem::path& package,
                                            const QString& name, std::filesystem::path* directory,
                                            project_pack::ProjectWorkspaceLock* owner,
                                            QString*                            error) -> bool;
  /// Register an entered project. The caller already owns the workspace lock.
  [[nodiscard]] static auto Register(const std::filesystem::path& package,
                                     const std::filesystem::path& db,
                                     const std::filesystem::path& meta, const std::string& uuid,
                                     std::optional<uint64_t> published)
      -> std::shared_ptr<ProjectRecoveryStore>;
  [[nodiscard]] static auto Discover(const std::filesystem::path& root,
                                     const std::filesystem::path& package)
      -> std::vector<ProjectRecoveryEntry>;
  [[nodiscard]] static auto Open(const ProjectRecoveryEntry& candidate)
      -> std::shared_ptr<ProjectRecoveryStore>;

  [[nodiscard]] auto entry() const -> const ProjectRecoveryEntry& { return entry_; }
  [[nodiscard]] auto MatchesPackage(std::optional<uint64_t> checksum) const -> bool;
  [[nodiscard]] auto TakeOwner() -> project_pack::ProjectWorkspaceLock;

  // The package writer calls these in order around replacement under publication exclusion.
  void               RecordPrepared(uint64_t checksum);
  void               RecordPublished(std::optional<uint64_t> checksum);

  /// Retire only after the working DuckDB and editor have closed. Keep the owner through the
  /// manifest removal so a concurrent opener cannot claim a workspace about to be removed.
  static void        RetireWorkspace(const std::filesystem::path&       directory,
                                     project_pack::ProjectWorkspaceLock owner);
  void               Retire();

 private:
  explicit ProjectRecoveryStore(ProjectRecoveryEntry entry);
  void                               WriteManifest() const;

  ProjectRecoveryEntry               entry_;
  project_pack::ProjectWorkspaceLock owner_;
};

}  // namespace altraw
