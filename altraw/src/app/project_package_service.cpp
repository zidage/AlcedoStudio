//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/project_package_service.hpp"

#include <map>
#include <utility>

#include <QString>

#include "app/project_package_backend.hpp"

namespace altraw {
namespace {

auto PublicationMutexFor(const std::filesystem::path& path) -> std::shared_ptr<std::mutex> {
  auto key = std::filesystem::weakly_canonical(std::filesystem::absolute(path));
#ifdef _WIN32
  key = QString::fromStdWString(key.native()).toCaseFolded().toStdWString();
#endif

  static std::mutex                                                 registry_mutex;
  static std::map<std::filesystem::path, std::weak_ptr<std::mutex>> registry;
  std::lock_guard                                                   lock(registry_mutex);
  // Keep entries only while a publisher holds or waits for the corresponding lock.
  std::erase_if(registry, [](const auto& entry) { return entry.second.expired(); });
  auto& entry = registry[key];
  auto  mutex = entry.lock();
  if (!mutex) {
    mutex = std::make_shared<std::mutex>();
    entry = mutex;
  }
  return mutex;
}

}  // namespace

ProjectPackageService::Publication::Publication(ProjectPackageService&       service,
                                                const std::filesystem::path& path,
                                                std::shared_ptr<std::mutex>  mutex)
    : service_(service), path_(path), mutex_(std::move(mutex)), lock_(*mutex_) {}

auto ProjectPackageService::BeginPublication(const std::filesystem::path& path) -> Publication {
  return Publication(*this, path, PublicationMutexFor(path));
}

auto ProjectPackageService::Publication::Save(const std::filesystem::path& meta_path,
                                              const std::filesystem::path& db_path,
                                              bool require_current, QString* error_out,
                                              const project_pack::BeforePackageReplace& before_replace) const
    -> bool {
  if (require_current) {
    return project_pack::WritePackedProjectIfCurrent(path_, meta_path, db_path, error_out,
                                                    service_.saved_package_checksum_, before_replace);
  }
  return project_pack::WritePackedProject(path_, meta_path, db_path, error_out,
                                         &service_.saved_package_checksum_, before_replace);
}

auto ProjectPackageService::Publication::LockCurrentPackage(QString* error_out) const
    -> std::unique_ptr<QLockFile> {
  auto lock = project_pack::LockPackedProjectWrite(path_, error_out);
  if (!lock || !project_pack::CheckPackedProjectChecksum(path_, service_.saved_package_checksum_,
                                                         error_out)) {
    return {};
  }
  return lock;
}

auto ProjectPackageService::IsMetadataJsonPath(const std::filesystem::path& path) const -> bool {
  return project_pack::IsMetadataJsonPath(path);
}

auto ProjectPackageService::IsPackedProjectPath(const std::filesystem::path& path) const -> bool {
  return project_pack::IsPackedProjectPath(path);
}

auto ProjectPackageService::IsPackedProjectFile(const std::filesystem::path& path) const -> bool {
  return project_pack::IsPackedProjectFile(path);
}

auto ProjectPackageService::IsSupportedProjectFile(const std::filesystem::path& path) const -> bool {
  return project_pack::IsSupportedProjectFile(path);
}

auto ProjectPackageService::BuildUniquePackedProjectPath(const std::filesystem::path& folder,
                                                         const QString& project_name,
                                                         QString* error_out) const
    -> std::optional<std::filesystem::path> {
  return project_pack::BuildUniquePackedProjectPath(folder, project_name, error_out);
}

auto ProjectPackageService::BuildBundlePathFromMetaPath(const std::filesystem::path& meta_path) const
    -> std::filesystem::path {
  return project_pack::BuildBundlePathFromMetaPath(meta_path);
}

auto ProjectPackageService::CreateProjectWorkspace(const QString&                      project_name,
                                                   std::filesystem::path*              workspace_out,
                                                   project_pack::ProjectWorkspaceLock* lock_out,
                                                   QString* error_out) const -> bool {
  return project_pack::CreateProjectWorkspace(project_name, workspace_out, lock_out, error_out);
}

auto ProjectPackageService::BuildRuntimeProjectPair(const std::filesystem::path& workspace,
                                                    const QString& project_name) const
    -> std::pair<std::filesystem::path, std::filesystem::path> {
  return project_pack::BuildRuntimeProjectPair(workspace, project_name);
}

auto ProjectPackageService::BuildTempDbSnapshotPath(std::filesystem::path* snapshot_path_out,
                                                    QString* error_out) const -> bool {
  return project_pack::BuildTempDbSnapshotPath(snapshot_path_out, error_out);
}

auto ProjectPackageService::CreateLiveDbSnapshot(const std::shared_ptr<ProjectService>& project,
                                                 const std::filesystem::path& snapshot_path,
                                                 QString* error_out) const -> bool {
  return project_pack::CreateLiveDbSnapshot(project, snapshot_path, error_out);
}

auto ProjectPackageService::WritePackedProject(const std::filesystem::path& packed_path,
                                               const std::filesystem::path& meta_path,
                                               const std::filesystem::path& db_path,
                                               QString* error_out) const -> bool {
  const auto      mutex = PublicationMutexFor(packed_path);
  std::lock_guard lock(*mutex);
  return project_pack::WritePackedProject(packed_path, meta_path, db_path, error_out);
}

void ProjectPackageService::SetOpenedPackageChecksum(uint64_t checksum) {
  saved_package_checksum_ = checksum;
}

auto ProjectPackageService::SaveProjectPackage(const std::filesystem::path& packed_path,
                                               const std::filesystem::path& meta_path,
                                               const std::filesystem::path& db_path,
                                               QString*                     error_out) -> bool {
  return BeginPublication(packed_path).Save(meta_path, db_path, false, error_out);
}

auto ProjectPackageService::SaveMaintenanceMarks(const std::filesystem::path& packed_path,
                                                 const std::filesystem::path& meta_path,
                                                 const std::filesystem::path& db_path,
                                                 QString*                     error_out) -> bool {
  return BeginPublication(packed_path).Save(meta_path, db_path, true, error_out);
}

auto ProjectPackageService::UnpackProjectToWorkspace(const std::filesystem::path& packed_path,
                                                     const std::filesystem::path& workspace_dir,
                                                     const QString&               project_name,
                                                     std::filesystem::path*       db_path_out,
                                                     std::filesystem::path*       meta_path_out,
                                                     QString*                     error_out,
                                                     uint64_t* opened_checksum) const -> bool {
  return project_pack::UnpackProjectToWorkspace(packed_path, workspace_dir, project_name,
                                                db_path_out, meta_path_out, error_out,
                                                opened_checksum);
}

}  // namespace altraw
