//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QLockFile>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "app/project_package_backend.hpp"

class QString;

namespace altraw {
class ProjectService;

class ProjectPackageService {
 public:
  /// Hold in-process publication exclusion until the save, apply, or restore finishes.
  class Publication {
   public:
    Publication(Publication&&) = default;

    /// Publish the staged files while this operation holds exclusion.
    [[nodiscard]] auto Save(const std::filesystem::path& meta_path,
                            const std::filesystem::path& db_path, bool require_current,
                            QString* error_out,
                            const project_pack::BeforePackageReplace& before_replace = {}) const
        -> bool;
    /// The last verified or published package checksum of this live project.
    [[nodiscard]] auto SavedChecksum() const -> std::optional<uint64_t> {
      return service_.saved_package_checksum_;
    }
    /// Lock the file against other processes and verify the live project's saved checksum.
    [[nodiscard]] auto LockCurrentPackage(QString* error_out) const -> std::unique_ptr<QLockFile>;

   private:
    friend class ProjectPackageService;
    Publication(ProjectPackageService& service, const std::filesystem::path& path,
                std::shared_ptr<std::mutex> mutex);

    ProjectPackageService&       service_;
    std::filesystem::path        path_;
    std::shared_ptr<std::mutex>  mutex_;
    std::unique_lock<std::mutex> lock_;
  };

  /// Serialize by canonical package path across project service instances.
  /// The service must outlive the returned publication.
  [[nodiscard]] auto BeginPublication(const std::filesystem::path& path) -> Publication;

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
  [[nodiscard]] auto UnpackProjectToWorkspace(const std::filesystem::path& packed_path,
                                              const std::filesystem::path& workspace_dir,
                                              const QString&               project_name,
                                              std::filesystem::path*       db_path_out,
                                              std::filesystem::path*       meta_path_out,
                                              QString*                     error_out,
                                              uint64_t* opened_checksum = nullptr) const -> bool;

 private:
  // One service belongs to one live project. Set before sharing the project, then access
  // under publication exclusion for that project's package.
  std::optional<uint64_t> saved_package_checksum_;
};

}  // namespace altraw
