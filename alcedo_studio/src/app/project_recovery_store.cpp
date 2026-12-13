//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/project_recovery_store.hpp"

#include <xxhash.h>

#include <QFile>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>
#include <QtEndian>
#include <algorithm>
#include <cerrno>
#include <iterator>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "json.hpp"
#include "ui/alcedo_main/album_backend/path_utils.hpp"

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace alcedo {
namespace {

constexpr qint64  kHeaderBytes    = 16;
constexpr qint64  kRatingBytes    = 10;
constexpr char    kJournalMagic[] = {'A', 'R', 'J', '1'};
constexpr uint8_t kRatingRecord   = 1;
using json                        = nlohmann::json;

using ui::album_util::PathToQString;

auto PathFromText(const std::string& text) -> std::filesystem::path {
  return ui::album_util::QStringToFsPath(
      QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())));
}

auto CanonicalPath(const std::filesystem::path& path) -> std::filesystem::path {
  return std::filesystem::weakly_canonical(std::filesystem::absolute(path));
}

auto SamePath(const std::filesystem::path& left, const std::filesystem::path& right) -> bool {
#ifdef _WIN32
  return PathToQString(left).compare(PathToQString(right), Qt::CaseInsensitive) == 0;
#else
  return left == right;
#endif
}

[[noreturn]] void FileError(const char* operation, const QFileDevice& file) {
  throw std::runtime_error(std::string(operation) + ": " + file.errorString().toStdString());
}

void FlushRecoveryFile(QFileDevice& file) {
  if (!file.flush()) {
    FileError("Cannot flush the local project recovery file", file);
  }
#ifdef _WIN32
  const auto synced = _commit(file.handle());
#else
  const auto synced = fsync(file.handle());
#endif
  if (synced != 0) {
    throw std::system_error(errno, std::generic_category(),
                            "Cannot durably flush the local project recovery file");
  }
}

auto SessionPrefix(const std::filesystem::path& path) -> std::string {
  auto key = PathToQString(path);
#ifdef _WIN32
  key = key.toCaseFolded();
#endif
  const auto bytes = key.toUtf8();
  return project_pack::FormatChecksum(XXH3_64bits(bytes.constData(), bytes.size())) + "-";
}

auto BasePath(const std::filesystem::path& root, uint64_t checksum) -> std::filesystem::path {
  return root / "bases" / (project_pack::FormatChecksum(checksum) + ".alcd");
}

auto LockRegistry(const std::filesystem::path& root) -> std::unique_ptr<QLockFile> {
  auto lock = std::make_unique<QLockFile>(PathToQString(root / "registry.lock"));
  lock->setStaleLockTime(0);
  if (!lock->tryLock(10000)) {
    throw std::runtime_error("Cannot lock the local project recovery directory");
  }
  return lock;
}

auto PublicationJson(const std::optional<ProjectRecoveryPublication>& value) -> json {
  if (!value) {
    return nullptr;
  }
  return {{"checksum", value->checksum}, {"offset", value->offset}};
}

auto ReadPublication(const json& data) -> std::optional<ProjectRecoveryPublication> {
  if (data.is_null()) {
    return std::nullopt;
  }
  return ProjectRecoveryPublication{data.at("checksum").get<uint64_t>(),
                                    data.at("offset").get<uint64_t>()};
}

auto ReadEntry(const std::filesystem::path& directory) -> ProjectRecoveryEntry {
  QFile file(PathToQString(directory / "session.json"));
  if (!file.open(QIODevice::ReadOnly) || file.size() > 65536) {
    FileError("Cannot read the local project recovery record", file);
  }
  const auto bytes = file.readAll();
  const auto value = json::parse(bytes.begin(), bytes.end());
  if (value.at("version").get<int>() != 1) {
    throw std::runtime_error("Unsupported local project recovery record version");
  }
  ProjectRecoveryEntry entry{directory, PathFromText(value.at("path").get<std::string>()),
                             value.at("uuid").get<std::string>()};
  if (!value.at("base").is_null()) {
    entry.base_checksum = value.at("base").get<uint64_t>();
  }
  entry.published = ReadPublication(value.at("published"));
  entry.prepared  = ReadPublication(value.at("prepared"));
  return entry;
}

/// Registry lock is held. Only the abandoned or retiring owner can remove its entry.
void RemoveEntry(const std::filesystem::path& root, const ProjectRecoveryEntry& entry) {
  std::filesystem::remove_all(entry.directory);
  if (!entry.base_checksum) {
    return;
  }
  for (const auto& dir : std::filesystem::directory_iterator(root / "sessions")) {
    if (dir.is_directory() && std::filesystem::exists(dir.path() / "session.json") &&
        ReadEntry(dir.path()).base_checksum == entry.base_checksum) {
      return;
    }
  }
  std::filesystem::remove(BasePath(root, *entry.base_checksum));
}

auto EncodeRating(ProjectRatingRecoveryRecord record) -> QByteArray {
  if (record.image_id == 0 || record.rating > 5) {
    throw std::invalid_argument("Invalid rating recovery record");
  }
  QByteArray frame(kHeaderBytes + kRatingBytes, Qt::Uninitialized);
  std::copy_n(kJournalMagic, sizeof(kJournalMagic), frame.data());
  qToLittleEndian<quint32>(kRatingBytes, frame.data() + 4);
  char* payload = frame.data() + kHeaderBytes;
  payload[0]    = kRatingRecord;
  qToLittleEndian<quint64>(record.image_id, payload + 1);
  payload[9] = static_cast<char>(record.rating);
  qToLittleEndian<quint64>(XXH3_64bits(payload, kRatingBytes), frame.data() + 8);
  return frame;
}

/// Walk complete frames, including any prefix already represented in a package. A short final
/// frame cannot represent an acknowledged edit. A complete invalid frame is an error.
auto ReadJournal(const std::filesystem::path& path, uint64_t offset,
                 const ProjectRecoveryStore::ReplayRating& apply) -> uint64_t {
  QFile file(PathToQString(path));
  if (!file.open(QIODevice::ReadOnly)) {
    FileError("Cannot open the project recovery journal", file);
  }
  uint64_t boundary = 0;
  while (!file.atEnd()) {
    const auto header = file.read(kHeaderBytes);
    if (header.size() < kHeaderBytes) {
      break;
    }
    if (!std::equal(std::begin(kJournalMagic), std::end(kJournalMagic), header.constData()) ||
        qFromLittleEndian<quint32>(header.constData() + 4) != kRatingBytes) {
      throw std::runtime_error("Invalid project recovery journal header");
    }
    const auto payload = file.read(kRatingBytes);
    if (payload.size() < kRatingBytes) {
      break;
    }
    const auto checksum = qFromLittleEndian<quint64>(header.constData() + 8);
    const auto image    = qFromLittleEndian<quint64>(payload.constData() + 1);
    const auto rating   = static_cast<uint8_t>(payload[9]);
    if (XXH3_64bits(payload.constData(), kRatingBytes) != checksum ||
        static_cast<uint8_t>(payload[0]) != kRatingRecord || image == 0 || rating > 5) {
      throw std::runtime_error("Invalid or corrupt project recovery journal record");
    }
    const auto next = static_cast<uint64_t>(file.pos());
    if (boundary < offset && offset < next) {
      throw std::runtime_error("Project recovery offset falls inside a journal record");
    }
    if (boundary >= offset && apply) {
      apply({image, rating});
    }
    boundary = next;
  }
  if (file.error() != QFileDevice::NoError) {
    FileError("Cannot read the project recovery journal", file);
  }
  if (offset > boundary) {
    throw std::runtime_error("Project recovery offset is past the durable journal");
  }
  return boundary;
}

}  // namespace

auto ProjectRecoveryStore::DefaultRoot() -> std::filesystem::path {
  const auto local = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
  if (local.isEmpty()) {
    throw std::runtime_error("No local application data directory for project recovery");
  }
  return std::filesystem::path(local.toStdWString()) / "project-recovery";
}

ProjectRecoveryStore::ProjectRecoveryStore(std::filesystem::path root, ProjectRecoveryEntry entry,
                                           project_pack::ProjectWorkspaceLock lock)
    : root_(std::move(root)), entry_(std::move(entry)), owner_(std::move(lock)) {}

auto ProjectRecoveryStore::Create(const std::filesystem::path& root,
                                  const std::filesystem::path& package, std::string uuid,
                                  std::filesystem::path   staged_base,
                                  std::optional<uint64_t> base_checksum)
    -> std::shared_ptr<ProjectRecoveryStore> {
  if (base_checksum.has_value() != !staged_base.empty() || uuid.empty()) {
    throw std::invalid_argument("Invalid project recovery base");
  }
  std::filesystem::create_directories(root / "bases");
  const auto registry  = LockRegistry(root);
  const auto canonical = CanonicalPath(package);
  const auto id        = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
  const auto dir       = root / "sessions" / (SessionPrefix(canonical) + id);
  std::filesystem::create_directories(dir);
  project_pack::ProjectWorkspaceLock owner;
  QString                            error;
  if (!owner.Acquire(dir, &error)) {
    throw std::runtime_error(error.toStdString());
  }
  ProjectRecoveryEntry entry{dir, canonical, std::move(uuid), base_checksum};
  if (base_checksum) {
    entry.published = ProjectRecoveryPublication{*base_checksum, 0};
    const auto base = BasePath(root, *base_checksum);
    if (!std::filesystem::exists(base)) {
      std::filesystem::rename(staged_base, base);
    }
  }
  auto store = std::shared_ptr<ProjectRecoveryStore>(
      new ProjectRecoveryStore(root, std::move(entry), std::move(owner)));
  QFile journal(PathToQString(store->journal_path()));
  if (!journal.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
    FileError("Cannot create the local project recovery journal", journal);
  }
  FlushRecoveryFile(journal);
  store->WriteEntry(store->entry_);
  return store;
}

auto ProjectRecoveryStore::Discover(const std::filesystem::path& root,
                                    const std::filesystem::path& package)
    -> std::vector<ProjectRecoveryEntry> {
  if (!std::filesystem::exists(root / "sessions")) {
    return {};
  }
  const auto                        registry = LockRegistry(root);
  const auto                        wanted   = CanonicalPath(package);
  std::vector<ProjectRecoveryEntry> entries;
  const auto                        prefix = SessionPrefix(wanted);
  for (const auto& dir : std::filesystem::directory_iterator(root / "sessions")) {
    if (!dir.is_directory() || !dir.path().filename().string().starts_with(prefix) ||
        !std::filesystem::exists(dir.path() / "session.json")) {
      continue;
    }
    project_pack::ProjectWorkspaceLock owner;
    if (!owner.Acquire(dir.path(), nullptr)) {
      continue;
    }
    auto entry = ReadEntry(dir.path());
    if (!SamePath(entry.package_path, wanted)) {
      continue;
    }
    if (std::filesystem::file_size(entry.directory / "edits.journal") > 0) {
      entries.push_back(std::move(entry));
    } else {
      owner.Release();
      RemoveEntry(root, entry);
    }
  }
  return entries;
}

auto ProjectRecoveryStore::Open(const std::filesystem::path& root,
                                const ProjectRecoveryEntry&  candidate)
    -> std::shared_ptr<ProjectRecoveryStore> {
  auto registry = LockRegistry(root);
  auto entry    = ReadEntry(candidate.directory);
  if (!SamePath(candidate.package_path, entry.package_path) ||
      candidate.project_uuid != entry.project_uuid) {
    throw std::runtime_error("The selected project recovery entry changed");
  }
  project_pack::ProjectWorkspaceLock owner;
  QString                            error;
  if (!owner.Acquire(entry.directory, &error)) {
    throw std::runtime_error(error.toStdString());
  }
  auto store = std::shared_ptr<ProjectRecoveryStore>(
      new ProjectRecoveryStore(root, std::move(entry), std::move(owner)));
  registry.reset();
  store->durable_offset_ = ReadJournal(store->journal_path(), 0, {});
  for (const auto& publication : {store->entry_.published, store->entry_.prepared}) {
    if (publication && (publication->offset > store->durable_offset_ ||
                        publication->offset % (kHeaderBytes + kRatingBytes) != 0)) {
      throw std::runtime_error("A project package offset is outside the durable journal records");
    }
  }
  QFile journal(PathToQString(store->journal_path()));
  if (!journal.open(QIODevice::ReadWrite | QIODevice::ExistingOnly)) {
    FileError("Cannot open the project recovery journal", journal);
  }
  if (journal.size() == static_cast<qint64>(store->durable_offset_)) {
    return store;
  }
  if (!journal.resize(static_cast<qint64>(store->durable_offset_))) {
    FileError("Cannot discard an interrupted final journal frame", journal);
  }
  FlushRecoveryFile(journal);
  return store;
}

auto ProjectRecoveryStore::SelectInput(std::optional<uint64_t> disk_checksum) const
    -> ProjectRecoveryInput {
  std::lock_guard lock(mutex_);
  if (disk_checksum && entry_.prepared && entry_.prepared->checksum == *disk_checksum) {
    return {entry_.package_path, entry_.prepared->offset, false};
  }
  if (disk_checksum && entry_.published && entry_.published->checksum == *disk_checksum) {
    return {entry_.package_path, entry_.published->offset, false};
  }
  if (disk_checksum && entry_.base_checksum == disk_checksum) {
    return {entry_.package_path, 0, false};
  }
  const bool conflict =
      disk_checksum.has_value() || entry_.base_checksum.has_value() || entry_.published.has_value();
  return {entry_.base_checksum ? BasePath(root_, *entry_.base_checksum) : std::filesystem::path{},
          0, conflict};
}

void ProjectRecoveryStore::AdoptVerifiedPublication(std::optional<uint64_t> checksum) {
  std::lock_guard lock(mutex_);
  if (checksum && entry_.prepared && entry_.prepared->checksum == *checksum) {
    entry_.published = entry_.prepared;
    entry_.prepared.reset();
    WriteEntry(entry_);
  }
}

auto ProjectRecoveryStore::journal_path() const -> std::filesystem::path {
  return entry_.directory / "edits.journal";
}

void ProjectRecoveryStore::RequireReady() const {
  if (!pending_.isEmpty()) {
    throw std::runtime_error("Retry the failed project recovery journal write before continuing");
  }
}

void ProjectRecoveryStore::CommitRating(ProjectRatingRecoveryRecord record,
                                        const Mutation&             mutation) {
  auto            frame = EncodeRating(record);
  std::lock_guard lock(mutex_);
  RequireReady();
  mutation();
  pending_ = std::move(frame);
  AppendPending();
}

void ProjectRecoveryStore::AppendPending() {
  QFile      file(PathToQString(journal_path()));
  const auto boundary = static_cast<qint64>(durable_offset_);
  if (!file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly) || file.size() < boundary ||
      !file.seek(boundary)) {
    FileError("Cannot open the recovery journal at its durable offset", file);
  }
  const auto suffix = file.read(pending_.size() + 1);
  if (file.error() != QFileDevice::NoError || !pending_.startsWith(suffix)) {
    throw std::runtime_error("Project recovery journal changed during append");
  }
  if (suffix.size() < pending_.size()) {
    if (!file.seek(boundary + suffix.size()) ||
        file.write(pending_.constData() + suffix.size(), pending_.size() - suffix.size()) !=
            pending_.size() - suffix.size()) {
      FileError("Cannot append a project recovery record", file);
    }
  }
  FlushRecoveryFile(file);
  durable_offset_ += static_cast<uint64_t>(pending_.size());
  pending_.clear();
}

void ProjectRecoveryStore::RetryAppend() {
  std::lock_guard lock(mutex_);
  if (!pending_.isEmpty()) {
    AppendPending();
  }
}

auto ProjectRecoveryStore::Capture(const Mutation& capture) -> uint64_t {
  std::lock_guard lock(mutex_);
  RequireReady();
  capture();
  return durable_offset_;
}

void ProjectRecoveryStore::WriteEntry(const ProjectRecoveryEntry& entry) const {
  const json data{{"version", 1},
                  {"path", PathToQString(entry.package_path).toUtf8().toStdString()},
                  {"uuid", entry.project_uuid},
                  {"base", entry.base_checksum ? json(*entry.base_checksum) : json(nullptr)},
                  {"published", PublicationJson(entry.published)},
                  {"prepared", PublicationJson(entry.prepared)}};
  const auto bytes = data.dump();
  QSaveFile  file(PathToQString(entry.directory / "session.json"));
  if (!file.open(QIODevice::WriteOnly) ||
      file.write(bytes.data(), static_cast<qint64>(bytes.size())) !=
          static_cast<qint64>(bytes.size())) {
    FileError("Cannot write the local project recovery record", file);
  }
  FlushRecoveryFile(file);
  if (!file.commit()) {
    FileError("Cannot update the local project recovery record", file);
  }
}

void ProjectRecoveryStore::RecordPrepared(ProjectRecoveryPublication publication) {
  std::lock_guard lock(mutex_);
  RequireReady();
  if (publication.offset > durable_offset_) {
    throw std::runtime_error("Package capture offset exceeds the durable recovery journal");
  }
  const auto previous = std::exchange(entry_.prepared, publication);
  try {
    WriteEntry(entry_);
  } catch (...) {
    entry_.prepared = previous;
    throw;
  }
}

void ProjectRecoveryStore::RecordPublished(ProjectRecoveryPublication publication) {
  std::lock_guard lock(mutex_);
  if (entry_.prepared != publication) {
    throw std::runtime_error("Published package does not match the prepared recovery record");
  }
  // The package already replaced the old file. Retain this identity in memory even if
  // writing the record fails, so another save cannot erase the last published identity.
  entry_.published = publication;
  entry_.prepared.reset();
  WriteEntry(entry_);
}

void ProjectRecoveryStore::Replay(uint64_t offset, const ReplayRating& apply) const {
  std::lock_guard lock(mutex_);
  (void)ReadJournal(journal_path(), offset, apply);
}

void ProjectRecoveryStore::Retire(bool recovered_copy) {
  std::lock_guard lock(mutex_);
  if (!owner_.held() ||
      (!recovered_copy && (!pending_.isEmpty() ||
                           (durable_offset_ > 0 &&
                            (!entry_.published || entry_.published->offset != durable_offset_))))) {
    return;
  }
  const auto registry = LockRegistry(root_);
  owner_.Release();
  RemoveEntry(root_, entry_);
}

}  // namespace alcedo
