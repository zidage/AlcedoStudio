//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "app/project_package_backend.hpp"

class QString;

namespace alcedo {
class ProjectService;

class ProjectPackageService {
 public:
  [[nodiscard]] auto IsMetadataJsonPath(const std::filesystem::path& path) const -> bool;
  [[nodiscard]] auto IsPackedProjectPath(const std::filesystem::path& path) const -> bool;
  [[nodiscard]] auto IsPackedProjectFile(const std::filesystem::path& path) const -> bool;
  [[nodiscard]] auto IsSupportedProjectFile(const std::filesystem::path& path) const -> bool;

  [[nodiscard]] auto BuildUniquePackedProjectPath(const std::filesystem::path& folder,
                                                  const QString& project_name,
                                                  QString* error_out) const
      -> std::optional<std::filesystem::path>;
  [[nodiscard]] auto BuildBundlePathFromMetaPath(const std::filesystem::path& meta_path) const
      -> std::filesystem::path;

  [[nodiscard]] auto CreateProjectWorkspace(const QString&                      project_name,
                                            std::filesystem::path*              workspace_out,
                                            project_pack::ProjectWorkspaceLock* lock_out,
                                            QString* error_out) const -> bool;
  [[nodiscard]] auto BuildRuntimeProjectPair(const std::filesystem::path& workspace,
                                             const QString& project_name) const
      -> std::pair<std::filesystem::path, std::filesystem::path>;

  [[nodiscard]] auto BuildTempDbSnapshotPath(std::filesystem::path* snapshot_path_out,
                                             QString* error_out) const -> bool;
  [[nodiscard]] auto CreateLiveDbSnapshot(const std::shared_ptr<ProjectService>& project,
                                          const std::filesystem::path& snapshot_path,
                                          QString* error_out) const -> bool;

  [[nodiscard]] auto WritePackedProject(const std::filesystem::path& packed_path,
                                        const std::filesystem::path& meta_path,
                                        const std::filesystem::path& db_path,
                                        QString* error_out) const -> bool;
  /// Record the checksum returned by the verified unpack before publishing the live project.
  void               SetOpenedPackageChecksum(uint64_t checksum);
  /// Save the live project and record the checksum for a subsequent Maintenance operation.
  [[nodiscard]] auto SaveProjectPackage(const std::filesystem::path& packed_path,
                                        const std::filesystem::path& meta_path,
                                        const std::filesystem::path& db_path, QString* error_out)
      -> bool;
  /// Save packages changed by Maintenance scans only if they are still based on the disk version.
  /// Throws project_pack::PackedProjectChanged on conflict.
  [[nodiscard]] auto SaveMaintenanceMarks(const std::filesystem::path& packed_path,
                                          const std::filesystem::path& meta_path,
                                          const std::filesystem::path& db_path, QString* error_out)
      -> bool;
  /// Hold package write exclusion and verify that the live project is based on the disk package.
  [[nodiscard]] auto LockCurrentProjectPackage(const std::filesystem::path& packed_path,
                                               QString*                     error_out) const
      -> std::unique_ptr<QLockFile>;
  [[nodiscard]] auto UnpackProjectToWorkspace(const std::filesystem::path& packed_path,
                                              const std::filesystem::path& workspace_dir,
                                              const QString&               project_name,
                                              std::filesystem::path*       db_path_out,
                                              std::filesystem::path*       meta_path_out,
                                              QString*                     error_out,
                                              uint64_t* opened_checksum = nullptr) const -> bool;

 private:
  // One service belongs to one live project. Access after load is under its package write lock.
  std::optional<uint64_t> saved_package_checksum_;
};

}  // namespace alcedo
