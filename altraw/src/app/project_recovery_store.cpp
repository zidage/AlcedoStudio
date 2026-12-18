//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/project_recovery_store.hpp"

#include <xxhash.h>

#include <QFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <stdexcept>
#include <utility>

#include "json.hpp"
#include "ui/alcedo_main/album_backend/path_utils.hpp"
#include "utils/diagnostics/app_logging.hpp"

namespace altraw {
namespace {

using json = nlohmann::json;
using ui::album_util::PathToQString;
using ui::album_util::QStringToFsPath;

constexpr auto kManifest = "session.recovery";

auto CanonicalPath(const std::filesystem::path& path) -> std::filesystem::path {
  return std::filesystem::weakly_canonical(std::filesystem::absolute(path));
}

auto PathKey(const std::filesystem::path& path) -> QString {
  auto key = PathToQString(path);
#ifdef _WIN32
  key = key.toCaseFolded();
#endif
  return key;
}

auto WorkspaceRoot(const std::filesystem::path& root, const std::filesystem::path& package)
    -> std::filesystem::path {
  const auto key = PathKey(package).toUtf8();
  return root / "native" / project_pack::FormatChecksum(XXH3_64bits(key.constData(), key.size()));
}

auto ReadChecksum(const json& value) -> std::optional<uint64_t> {
  return value.is_null() ? std::nullopt : std::optional{value.get<uint64_t>()};
}

auto ReadPath(const json& value) -> std::filesystem::path {
  return QStringToFsPath(QString::fromStdString(value.get<std::string>()));
}

auto ReadEntry(const std::filesystem::path& directory) -> ProjectRecoveryEntry {
  QFile file(PathToQString(directory / kManifest));
  if (!file.open(QIODevice::ReadOnly) || file.size() > 65536) {
    throw std::runtime_error("Cannot read the local project recovery manifest");
  }
  const auto bytes = file.readAll();
  const auto value = json::parse(bytes.begin(), bytes.end());
  if (value.at("version").get<int>() != 2) {
    throw std::runtime_error("Unsupported local project recovery manifest version");
  }
  const auto db   = ReadPath(value.at("db"));
  const auto meta = ReadPath(value.at("meta"));
  if (db != db.filename() || db.extension() != ".db" || meta != meta.filename() ||
      meta.extension() != ".json" || meta == kManifest) {
    throw std::runtime_error("Invalid filenames in the local project recovery manifest");
  }
  return {directory,
          ReadPath(value.at("path")),
          directory / db,
          directory / meta,
          value.at("uuid").get<std::string>(),
          ReadChecksum(value.at("published")),
          ReadChecksum(value.at("prepared"))};
}

}  // namespace

ProjectRecoveryStore::ProjectRecoveryStore(ProjectRecoveryEntry entry) : entry_(std::move(entry)) {}

auto ProjectRecoveryStore::DefaultRoot() -> std::filesystem::path {
  return QStringToFsPath(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)) /
         "project-recovery";
}

auto ProjectRecoveryStore::CreateWorkspace(const std::filesystem::path& root,
                                           const std::filesystem::path& package,
                                           const QString& name, std::filesystem::path* directory,
                                           project_pack::ProjectWorkspaceLock* owner,
                                           QString*                            error) -> bool {
  try {
    return project_pack::CreateProjectWorkspaceIn(WorkspaceRoot(root, CanonicalPath(package)), name,
                                                  directory, owner, error);
  } catch (const std::exception& failure) {
    if (error) *error = QString::fromUtf8(failure.what());
    return false;
  }
}

auto ProjectRecoveryStore::Register(const std::filesystem::path& package,
                                    const std::filesystem::path& db,
                                    const std::filesystem::path& meta, const std::string& uuid,
                                    std::optional<uint64_t> published)
    -> std::shared_ptr<ProjectRecoveryStore> {
  if (db.parent_path() != meta.parent_path() || meta.filename() == kManifest ||
      std::filesystem::exists(db.parent_path() / kManifest)) {
    throw std::runtime_error("Cannot register the local project recovery workspace");
  }
  auto store = std::shared_ptr<ProjectRecoveryStore>(new ProjectRecoveryStore(
      {db.parent_path(), CanonicalPath(package), db, meta, uuid, published, std::nullopt}));
  store->WriteManifest();
  return store;
}

auto ProjectRecoveryStore::Discover(const std::filesystem::path& root,
                                    const std::filesystem::path& package)
    -> std::vector<ProjectRecoveryEntry> {
  const auto                        wanted     = CanonicalPath(package);
  const auto                        workspaces = WorkspaceRoot(root, wanted);
  std::vector<ProjectRecoveryEntry> entries;
  if (!std::filesystem::exists(workspaces)) return entries;
  for (const auto& dir : std::filesystem::directory_iterator(workspaces)) {
    if (!dir.is_directory() || !std::filesystem::exists(dir.path() / kManifest)) continue;
    project_pack::ProjectWorkspaceLock owner;
    if (!owner.Acquire(dir.path(), nullptr) || !std::filesystem::exists(dir.path() / kManifest)) {
      continue;
    }
    try {
      auto entry = ReadEntry(dir.path());
      if (PathKey(entry.package_path) == PathKey(wanted)) entries.push_back(std::move(entry));
    } catch (const std::exception& failure) {
      qCWarning(diag::projectLog) << PathToQString(dir.path()) << failure.what();
      // Offer the saved project without allowing an unverified workspace to be published.
      entries.push_back({dir.path(), wanted});
    }
  }
  return entries;
}

auto ProjectRecoveryStore::Open(const ProjectRecoveryEntry& candidate)
    -> std::shared_ptr<ProjectRecoveryStore> {
  project_pack::ProjectWorkspaceLock owner;
  QString                            error;
  if (!owner.Acquire(candidate.directory, &error)) throw std::runtime_error(error.toStdString());
  auto entry = ReadEntry(candidate.directory);
  if (entry.project_uuid != candidate.project_uuid ||
      PathKey(entry.package_path) != PathKey(candidate.package_path)) {
    throw std::runtime_error("The selected project recovery workspace changed");
  }
  auto store    = std::shared_ptr<ProjectRecoveryStore>(new ProjectRecoveryStore(std::move(entry)));
  store->owner_ = std::move(owner);
  return store;
}

auto ProjectRecoveryStore::MatchesPackage(std::optional<uint64_t> checksum) const -> bool {
  return checksum == entry_.published || (checksum && checksum == entry_.prepared);
}

auto ProjectRecoveryStore::TakeOwner() -> project_pack::ProjectWorkspaceLock {
  return std::move(owner_);
}

void ProjectRecoveryStore::RecordPrepared(uint64_t checksum) {
  entry_.prepared = checksum;
  WriteManifest();
}

void ProjectRecoveryStore::RecordPublished(std::optional<uint64_t> checksum) {
  // Even if the manifest write fails, the current process knows replacement succeeded.
  entry_.published = checksum;
  entry_.prepared.reset();
  WriteManifest();
}

void ProjectRecoveryStore::WriteManifest() const {
  const json manifest = {{"version", 2},
                         {"path", PathToQString(entry_.package_path).toStdString()},
                         {"uuid", entry_.project_uuid},
                         {"db", PathToQString(entry_.db_path.filename()).toStdString()},
                         {"meta", PathToQString(entry_.meta_path.filename()).toStdString()},
                         {"published", entry_.published ? json(*entry_.published) : json(nullptr)},
                         {"prepared", entry_.prepared ? json(*entry_.prepared) : json(nullptr)}};
  const auto bytes    = QByteArray::fromStdString(manifest.dump());
  QSaveFile  file(PathToQString(entry_.directory / kManifest));
  if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
    throw std::runtime_error("Cannot save the local project recovery manifest: " +
                             file.errorString().toStdString());
  }
}

void ProjectRecoveryStore::RetireWorkspace(const std::filesystem::path&       directory,
                                           project_pack::ProjectWorkspaceLock owner) {
  if (directory.empty() || !owner.held()) return;
  std::error_code error;
  std::filesystem::remove(directory / kManifest, error);
  if (error) {
    qCWarning(diag::projectLog) << PathToQString(directory)
                                << QString::fromStdString(error.message());
    return;
  }
  owner.Release();
  (void)ui::album_util::CleanupWorkspaceDirectory(directory);
}

void ProjectRecoveryStore::Retire() { RetireWorkspace(entry_.directory, TakeOwner()); }

}  // namespace altraw
