//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/project_recovery_open.hpp"

#include <algorithm>
#include <charconv>
#include <stdexcept>
#include <string_view>

#include "app/editor_mini_git_materializer.hpp"
#include "app/editor_save_checkpoint_coordinator.hpp"
#include "app/project_package_service.hpp"
#include "app/project_package_writer.hpp"

namespace altraw {
namespace {

auto Unpack(const std::filesystem::path& package, const std::filesystem::path& workspace,
            const QString& name, std::optional<uint64_t> expected = std::nullopt)
    -> ProjectRecoveryOpenResult {
  QString               error;
  std::filesystem::path db, meta;
  uint64_t              checksum = 0;
  if (!project_pack::UnpackProjectToWorkspace(package, workspace, name, &db, &meta, &error,
                                              &checksum)) {
    throw std::runtime_error(error.toStdString());
  }
  if (expected && checksum != expected) {
    throw std::runtime_error("The recovery copy changed before it could open");
  }
  auto project = std::make_shared<ProjectService>(db, meta, ProjectOpenMode::kLoadExisting);
  project->GetProjectPackageService()->SetOpenedPackageChecksum(checksum);
  ProjectRecoveryOpenResult result;
  result.project = std::move(project);
  result.package = package;
  return result;
}

auto OpenWorkingProject(const ProjectRecoveryEntry& entry) -> std::shared_ptr<ProjectService> {
  auto project = std::make_shared<ProjectService>(entry.db_path, entry.meta_path,
                                                  ProjectOpenMode::kRecoverExisting);
  project->UseRecoveryIdentity(entry.project_uuid);
  const auto journals = entry.directory / "editor-journal";
  if (!std::filesystem::exists(journals)) return project;

  EditorMiniGitMaterializer editor(project->GetStorage(),
                                   std::make_shared<EditorSaveCheckpointCoordinator>());
  for (const auto& file : std::filesystem::directory_iterator(journals)) {
    const auto name = file.path().filename().string();
    if (name.find(".mini-git.wal.isolated.") != std::string::npos) {
      throw std::runtime_error("An editor Mini-Git journal in this workspace is damaged");
    }
    std::string_view id_text(name);
    if (!id_text.starts_with("image-") || !id_text.ends_with(".mini-git.wal")) continue;
    id_text.remove_prefix(std::string_view("image-").size());
    id_text.remove_suffix(std::string_view(".mini-git.wal").size());
    sl_element_id_t id       = 0;
    const auto [end, status] = std::from_chars(id_text.data(), id_text.data() + id_text.size(), id);
    if (status != std::errc{} || end != id_text.data() + id_text.size() || id == 0) {
      throw std::runtime_error("An editor Mini-Git journal has an invalid image ID");
    }
    editor.RestoreJournal(id, file.path());
  }
  return project;
}

}  // namespace

void RegisterProjectRecovery(ProjectService& project, const std::filesystem::path& package) {
  if (package.empty()) return;
  const auto publication = project.GetProjectPackageService()->BeginPublication(package);
  if (!project.GetRecoveryStore()) {
    project.SetRecoveryStore(
        ProjectRecoveryStore::Register(package, project.GetDBPath(), project.GetMetaPath(),
                                       project.GetProjectUUID(), publication.SavedChecksum()));
  }
}

auto OpenProjectWithRecovery(const std::filesystem::path& root,
                             const std::filesystem::path& package,
                             const std::filesystem::path& workspace, const QString& name,
                             const ProjectRecoveryOpenRequest& request)
    -> ProjectRecoveryOpenResult {
  if (request.mode == ProjectRecoveryOpenMode::kOpenSaved) return Unpack(package, workspace, name);
  auto entries = ProjectRecoveryStore::Discover(root, package);
  if (request.mode == ProjectRecoveryOpenMode::kRecoverAsCopy) {
    const auto selected =
        std::ranges::find(entries, request.entry, &ProjectRecoveryEntry::directory);
    if (selected == entries.end() || !project_pack::IsPackedProjectPath(request.copy_path)) {
      throw std::runtime_error("The local recovery entry or copy destination is unavailable");
    }
    const auto source      = ProjectRecoveryStore::Open(*selected);
    const auto original    = std::filesystem::weakly_canonical(source->entry().package_path);
    const auto destination = std::filesystem::weakly_canonical(request.copy_path);
#ifdef _WIN32
    if (QString::fromStdWString(original.native())
            .compare(QString::fromStdWString(destination.native()), Qt::CaseInsensitive) == 0) {
#else
    if (original == destination) {
#endif
      throw std::runtime_error("Choose a different filename for the recovery copy");
    }
    auto                 project = OpenWorkingProject(source->entry());
    // No opened checksum is set on the source project. kRequireCurrent therefore accepts only
    // an unused destination under the publication lock, even if it appeared after the dialog.
    ProjectPackageWriter writer(project, project->GetMetaPath(), request.copy_path);
    const auto saved = writer.SaveAndWait(ProjectPackageWriter::Publication::kRequireCurrent);
    if (saved.package_conflict) std::rethrow_exception(saved.package_conflict);
    if (!saved.succeeded()) throw std::runtime_error(saved.error.toStdString());
    auto result        = Unpack(request.copy_path, workspace, name, saved.published_checksum);
    result.copied_from = source;
    return result;
  }

  if (entries.empty()) return Unpack(package, workspace, name);
  ProjectRecoveryOpenResult result;
  result.package = package;
  if (entries.size() == 1) {
    try {
      auto                    recovery = ProjectRecoveryStore::Open(entries.front());
      std::optional<uint64_t> checksum;
      if (std::filesystem::exists(package)) {
        uint64_t current = 0;
        QString  error;
        if (!project_pack::VerifyPackedProject(package, &current, &error)) {
          throw std::runtime_error(error.toStdString());
        }
        checksum = current;
      }
      if (recovery->MatchesPackage(checksum)) {
        auto project = OpenWorkingProject(recovery->entry());
        if (checksum) project->GetProjectPackageService()->SetOpenedPackageChecksum(*checksum);
        recovery->RecordPublished(checksum);
        result.recovered_owner = recovery->TakeOwner();
        project->SetRecoveryStore(std::move(recovery));
        result.project = std::move(project);
        return result;
      }
    } catch (const std::exception& failure) {
      result.recovery_error = QString::fromUtf8(failure.what());
    }
  }
  result.choices = std::move(entries);
  return result;
}

}  // namespace altraw
