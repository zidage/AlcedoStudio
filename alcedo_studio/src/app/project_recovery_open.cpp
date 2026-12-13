//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/project_recovery_open.hpp"

#include <QFile>
#include <QScopeGuard>
#include <algorithm>
#include <optional>
#include <stdexcept>

#include "app/project_package_service.hpp"
#include "app/project_package_writer.hpp"
#include "ui/alcedo_main/album_backend/path_utils.hpp"

namespace alcedo {
namespace {

/// Take a private copy through one file open. Package writers publish by replacement. The
/// caller verifies and unpacks these same bytes before retaining this copy as a base.
void CopyPackage(const std::filesystem::path& package, const std::filesystem::path& copy) {
  QFile input(ui::album_util::PathToQString(package));
  if (!input.copy(ui::album_util::PathToQString(copy))) {
    throw std::runtime_error(input.errorString().toStdString());
  }
}

auto Unpack(const std::filesystem::path& package, const std::filesystem::path& workspace,
            const QString& name, uint64_t& checksum) -> std::shared_ptr<ProjectService> {
  QString               error;
  std::filesystem::path db, meta;
  if (!project_pack::UnpackProjectToWorkspace(package, workspace, name, &db, &meta, &error,
                                              &checksum)) {
    throw std::runtime_error(error.toStdString());
  }
  return std::make_shared<ProjectService>(db, meta, ProjectOpenMode::kLoadExisting);
}

auto EmptyProject(const std::filesystem::path& workspace, const QString& name)
    -> std::shared_ptr<ProjectService> {
  const auto [db, meta] = project_pack::BuildRuntimeProjectPair(workspace, name);
  return std::make_shared<ProjectService>(db, meta, ProjectOpenMode::kCreateNew);
}

void ApplyJournal(ProjectService& project, const ProjectRecoveryStore& store, uint64_t offset) {
  project.UseRecoveryIdentity(store.project_uuid());
  store.Replay(offset, [&project](ProjectRatingRecoveryRecord record) {
    project.ReplayRecoveryRating(record);
  });
}

}  // namespace

auto OpenProjectWithRecovery(const std::filesystem::path& root,
                             const std::filesystem::path& package,
                             const std::filesystem::path& workspace, const QString& name,
                             const ProjectRecoveryOpenRequest& request)
    -> ProjectRecoveryOpenResult {
  auto entries = request.mode == ProjectRecoveryOpenMode::kOpenSaved
                     ? std::vector<ProjectRecoveryEntry>{}
                     : ProjectRecoveryStore::Discover(root, package);
  if (request.mode == ProjectRecoveryOpenMode::kDetect && entries.size() > 1) {
    return {nullptr, package, std::move(entries), {}};
  }
  std::filesystem::path              staging;
  project_pack::ProjectWorkspaceLock owner;
  QString                            staging_error;
  if (!project_pack::CreateProjectWorkspaceIn(root / "staging", QStringLiteral("base"), &staging,
                                              &owner, &staging_error)) {
    throw std::runtime_error(staging_error.toStdString());
  }
  const auto cleanup = qScopeGuard([&] {
    owner.Release();
    (void)ui::album_util::CleanupWorkspaceDirectory(staging);
  });
  const auto stage   = staging / "base.alcd";
  if (request.mode == ProjectRecoveryOpenMode::kRecoverAsCopy) {
    const auto selected =
        std::ranges::find(entries, request.entry, &ProjectRecoveryEntry::directory);
    if (selected == entries.end() || !project_pack::IsPackedProjectPath(request.copy_path)) {
      throw std::runtime_error("The local recovery entry or copy destination is unavailable");
    }
    auto       source   = ProjectRecoveryStore::Open(root, *selected);
    const auto input    = source->SelectInput(std::nullopt);
    uint64_t   checksum = 0;
    auto       project  = input.package.empty() ? EmptyProject(workspace, name)
                                                : Unpack(input.package, workspace, name, checksum);
    if (selected->base_checksum && checksum != *selected->base_checksum) {
      throw std::runtime_error("The pinned recovery base failed its checksum check");
    }
    ApplyJournal(*project, *source, 0);
    ProjectPackageWriter writer(project, project->GetMetaPath(), request.copy_path,
                                std::make_shared<std::mutex>());
    const auto published = writer.SaveAndWait(ProjectPackageWriter::Publication::kRequireCurrent);
    if (!published.succeeded()) {
      if (published.package_conflict) {
        std::rethrow_exception(published.package_conflict);
      }
      throw std::runtime_error(published.error.toStdString());
    }
    CopyPackage(request.copy_path, stage);
    QString error;
    if (!project_pack::VerifyPackedProject(stage, &checksum, &error)) {
      throw std::runtime_error(error.toStdString());
    }
    if (published.published_checksum != checksum) {
      throw std::runtime_error("The recovery copy changed before it could open");
    }
    project->GetProjectPackageService()->SetOpenedPackageChecksum(checksum);
    project->SetRecoveryStore(ProjectRecoveryStore::Create(
        root, request.copy_path, project->GetProjectUUID(), stage, checksum));
    return {std::move(project), request.copy_path, {}, std::move(source)};
  }

  std::shared_ptr<ProjectService> project;
  std::optional<uint64_t>         disk_checksum;
  if (std::filesystem::exists(package)) {
    uint64_t checksum = 0;
    try {
      CopyPackage(package, stage);
      project = Unpack(stage, workspace, name, checksum);
    } catch (const std::exception& failure) {
      if (!entries.empty()) {
        return {nullptr, package, std::move(entries), {}, QString::fromUtf8(failure.what())};
      }
      throw;
    }
    project->GetProjectPackageService()->SetOpenedPackageChecksum(checksum);
    disk_checksum = checksum;
  }
  if (!entries.empty()) {
    try {
      auto       recovery = ProjectRecoveryStore::Open(root, entries.front());
      const auto input    = recovery->SelectInput(disk_checksum);
      if (input.conflicts) {
        return {nullptr, package, std::move(entries), {}};
      }
      if (!project) {
        project = EmptyProject(workspace, name);
      }
      ApplyJournal(*project, *recovery, input.offset);
      recovery->AdoptVerifiedPublication(disk_checksum);
      project->SetRecoveryStore(std::move(recovery));
    } catch (const std::exception& failure) {
      // Retain the damaged journal and require a choice before opening the saved package.
      return {nullptr, package, std::move(entries), {}, QString::fromUtf8(failure.what())};
    }
  } else {
    if (!project) {
      throw std::runtime_error("Project package was not found");
    }
    project->SetRecoveryStore(ProjectRecoveryStore::Create(root, package, project->GetProjectUUID(),
                                                           stage, disk_checksum));
  }
  return {std::move(project), package, {}, {}};
}

}  // namespace alcedo
