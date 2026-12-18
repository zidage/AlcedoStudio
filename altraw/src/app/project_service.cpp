//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/project_service.hpp"

#include <limits>

#include <QCoreApplication>
#include <QDir>
#include <QMetaObject>
#include <QSettings>
#include <QThread>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <functional>
#include <json.hpp>
#include <optional>
#include <random>
#include <stdexcept>
#include <vector>

#include "app/model_asset_catalog.hpp"
#include "app/project_package_backend.hpp"
#include "app/project_package_service.hpp"
#include "app/semantic_query_embedding_cache.hpp"
#include "sidecar_client/dto/semantic_embedding.hpp"
#include "storage/store/semantic/semantic_vector_search.hpp"
#include "storage/store/storage_maintenance.hpp"
#include "utils/diagnostics/app_logging.hpp"
#include "utils/string/convert.hpp"
#include "uuid.h"

namespace altraw {
namespace {

using namespace std::chrono_literals;

constexpr auto kAiSidecarRuntimeStartupTimeout = 60s;
constexpr auto kJinaClipProfileId              = "jina-clip-v2-int8-multilingual";
constexpr auto kSiglip2ProfileId               = "siglip2-b32-256-multilingual";

auto QStringToPath(const QString& value) -> std::filesystem::path {
#ifdef _WIN32
  return std::filesystem::path(value.toStdWString());
#else
  return std::filesystem::path(value.toStdString());
#endif
}

auto SemanticModelKeyFromInfo(const AiSidecarRuntimeModelInfo& info) -> std::string {
  if (info.revision.empty()) {
    return info.model_id;
  }
  return info.model_id + "@" + info.revision;
}

auto ProfileIdForModel(const SemanticModelRecord& model) -> std::string {
  for (const auto& profile : SemanticModelProfiles()) {
    if (model.profile_id_ == profile.profile_id || model.model_id_ == profile.model_id) {
      return profile.profile_id;
    }
  }
  if (!model.profile_id_.empty()) {
    return model.profile_id_;
  }
  return {};
}

auto EmbeddingTimeoutForModel(const SemanticModelRecord& model) -> std::chrono::milliseconds {
  const auto profile_id = ProfileIdForModel(model);
  if (profile_id == kJinaClipProfileId) {
    return 120s;
  }
  if (profile_id == kSiglip2ProfileId) {
    return 60s;
  }
  return 30s;
}

auto RuntimeOptionsForSemanticModel(const SemanticModelRecord& model) -> AiSidecarRuntimeOptions {
  const QString base_dir   = ConfiguredSemanticModelDirectory();
  const auto    profile_id = ProfileIdForModel(model);
  const QString root =
      profile_id.empty() ? base_dir : QDir(base_dir).filePath(QString::fromStdString(profile_id));

  AiSidecarRuntimeOptions options;
  options.model_root         = QStringToPath(root);
  options.model_id           = model.model_id_;
  options.revision           = model.revision_;
  options.hf_endpoint        = EffectiveSemanticModelEndpoint().toStdString();
  options.allow_download     = false;
  options.require_model_info = true;
  options.startup_timeout    = kAiSidecarRuntimeStartupTimeout;
  return options;
}

auto ValidateSearchEmbedding(const SemanticEmbeddingResult& result, const std::string& request_id,
                             int expected_dimension) -> std::optional<std::string> {
  if (!result.ok) {
    return result.error.empty() ? "text embedding request failed" : result.error;
  }
  if (result.request_id != request_id) {
    return "text embedding response request id mismatch";
  }
  if (result.embedding.size() != static_cast<size_t>(expected_dimension)) {
    return "text embedding dimension mismatch";
  }
  if (result.dimension != 0 && result.dimension != static_cast<uint32_t>(expected_dimension)) {
    return "text embedding response dimension mismatch";
  }
  double norm_sq = 0.0;
  for (const auto value : result.embedding) {
    if (!std::isfinite(value)) {
      return "text embedding contains NaN or infinity";
    }
    norm_sq += static_cast<double>(value) * static_cast<double>(value);
  }
  if (norm_sq <= 0.0) {
    return "text embedding norm is zero";
  }
  return std::nullopt;
}

auto MakeSemanticTextRequestId(const std::string& model_key, const std::string& text)
    -> std::string {
  const auto hash = std::hash<std::string>{}(model_key + '\n' + text);
  return "semantic-text-" + std::to_string(hash);
}

/**
 * Embeds natural-language query text for the active model of the project. Each text is
 * embedded once per model: the vectors stay in a SemanticQueryEmbeddingCache, so a repeated
 * query and the neutral text take no sidecar lease. A cache miss takes the sidecar lease only
 * while it starts the runtime (when needed) and embeds the text.
 */
class ProjectSemanticSearchProvider final : public SemanticSearchProvider {
 public:
  ProjectSemanticSearchProvider(
      std::shared_ptr<Storage>                                  storage_service,
      std::function<std::shared_ptr<AiSidecarRuntimeService>()> runtime_factory)
      : storage_(std::move(storage_service)), runtime_factory_(std::move(runtime_factory)) {}

  [[nodiscard]] auto EmbedQuery(const std::wstring& query) -> SemanticQueryEmbedding override {
    diag::TraceScope trace(diag::semanticLog(), QStringLiteral("semantic.search.embed_query"),
                           QStringLiteral("query_chars=%1").arg(static_cast<qulonglong>(query.size())));
    if (query.empty()) {
      throw std::runtime_error("Semantic search query is empty.");
    }
    const auto             active_model = ActiveModel();
    const auto query_text   = conv::ToBytes(query);
    const auto neutral_text = std::string(SemanticVectorSearch::kNeutralText);
    SemanticQueryEmbedding embedding{.model_key_ = active_model->model_key_,
                                     .dimension_ = active_model->embedding_dim_};
    embedding.query_ = cache_.GetOrEmbed(active_model->model_key_, query_text, [&] {
      return EncodeText(*active_model, query_text);
    });
    embedding.neutral_ = cache_.GetOrEmbed(active_model->model_key_, neutral_text, [&] {
      return EncodeText(*active_model, neutral_text);
    });
    return embedding;
  }

  void Prewarm() override {
    diag::TraceScope trace(diag::semanticLog(), QStringLiteral("semantic.search.prewarm"), {});
    const auto       active_model = ActiveModel();
    const auto       neutral_text = std::string(SemanticVectorSearch::kNeutralText);
    (void)cache_.GetOrEmbed(active_model->model_key_, neutral_text,
                            [&] { return EncodeText(*active_model, neutral_text); });
  }

  [[nodiscard]] auto IsPrewarmed() -> bool override {
    if (!storage_) {
      return false;
    }
    const auto active_model = storage_->GetSemanticModelRegistry().ActiveModel(nullptr);
    return active_model.has_value() &&
           cache_.Contains(active_model->model_key_,
                           std::string(SemanticVectorSearch::kNeutralText));
  }

 private:
  /// The active semantic model of the project. @throws std::runtime_error when there is none.
  [[nodiscard]] auto ActiveModel() const -> std::optional<SemanticModelRecord> {
    if (!storage_) {
      throw std::runtime_error("Semantic storage service is unavailable.");
    }
    std::string error;
    auto        active_model = storage_->GetSemanticModelRegistry().ActiveModel(&error);
    if (!active_model.has_value()) {
      throw std::runtime_error(error.empty() ? "No active semantic model is registered." : error);
    }
    return active_model;
  }

  /// Starts the runtime when needed, checks that it serves @p model, and embeds @p text.
  /// @throws std::runtime_error on a start failure, a model mismatch, or an invalid vector.
  [[nodiscard]] auto EncodeText(const SemanticModelRecord& model, const std::string& text) const
      -> std::vector<float> {
    auto runtime = runtime_factory_ ? runtime_factory_() : nullptr;
    if (!runtime) {
      throw std::runtime_error("Semantic runtime service is unavailable.");
    }

    const auto runtime_options = RuntimeOptionsForSemanticModel(model);
    auto       sidecar_lease   = runtime->AcquireLease();
    if (!sidecar_lease) {
      throw std::runtime_error("Semantic runtime service is unavailable.");
    }
    // The interactive start runs the boot on the owner (UI) thread and keeps its event loop
    // running, so a cold start from the query worker does not freeze the UI. A running process
    // of the same model returns at once; one of another model restarts when no other operation
    // holds a lease.
    if (!runtime->StartAndWaitInteractive(runtime_options)) {
      const auto failed_status = runtime->Status();
      throw std::runtime_error(failed_status.message.empty() ? "Semantic runtime failed to start."
                                                             : failed_status.message);
    }
    const auto runtime_status = runtime->Status();
    if (runtime_status.state != AiSidecarRuntimeState::kReady ||
        !runtime_status.model_info.has_value()) {
      throw std::runtime_error(runtime_status.message.empty()
                                   ? "Semantic runtime did not report model information."
                                   : runtime_status.message);
    }

    const auto& info = *runtime_status.model_info;
    if (SemanticModelKeyFromInfo(info) != model.model_key_) {
      throw std::runtime_error("Semantic runtime model does not match the active project model.");
    }
    if (static_cast<int>(info.embedding_dimension) != model.embedding_dim_) {
      throw std::runtime_error("Semantic runtime embedding dimension does not match storage.");
    }
    if (static_cast<int>(info.image_size) != model.image_size_) {
      throw std::runtime_error("Semantic runtime image size does not match storage.");
    }

    const auto request_id = MakeSemanticTextRequestId(model.model_key_, text);
    qCInfo(diag::semanticLog).noquote()
        << QStringLiteral("semantic.search.embedding.request request_id=%1 model_key=%2")
               .arg(QString::fromStdString(request_id), QString::fromStdString(model.model_key_));
    const auto client_session = runtime->ClientSession();
    if (!client_session) {
      throw std::runtime_error("Semantic runtime client session is unavailable.");
    }
    auto embedding = client_session->semantic().EmbedText(request_id, text,
                                                          EmbeddingTimeoutForModel(model));
    if (const auto validation =
            ValidateSearchEmbedding(embedding, request_id, model.embedding_dim_);
        validation.has_value()) {
      throw std::runtime_error(*validation);
    }
    return std::move(embedding.embedding);
  }

  std::shared_ptr<Storage>                                  storage_;
  std::function<std::shared_ptr<AiSidecarRuntimeService>()> runtime_factory_;
  SemanticQueryEmbeddingCache                               cache_;
};

auto ParseSemVer(std::string_view version, std::array<int, 3>* out) -> bool {
  std::array<int, 3> parts{};
  size_t             begin = 0;
  for (size_t index = 0; index < parts.size(); ++index) {
    const size_t end = version.find('.', begin);
    const auto   token =
        version.substr(begin, end == std::string_view::npos ? version.size() - begin : end - begin);
    if (token.empty()) {
      return false;
    }
    int value = 0;
    for (const char ch : token) {
      if (ch < '0' || ch > '9') {
        return false;
      }
      value = value * 10 + (ch - '0');
    }
    parts[index] = value;
    if (index + 1 < parts.size()) {
      if (end == std::string_view::npos) {
        return false;
      }
      begin = end + 1;
    } else if (end != std::string_view::npos) {
      return false;
    }
  }
  *out = parts;
  return true;
}

auto IsSupportedProjectVersion(std::string_view version) -> bool {
  std::array<int, 3> parsed{};
  std::array<int, 3> min_supported{};
  std::array<int, 3> max_supported{};
  return ParseSemVer(version, &parsed) &&
         ParseSemVer(project_pack::kMinSupportedProjectFileVersion, &min_supported) &&
         ParseSemVer(project_pack::kMaxSupportedProjectFileVersion, &max_supported) &&
         parsed >= min_supported && parsed <= max_supported;
}

auto GenerateProjectUUID() -> std::string {
  std::random_device random_device;
  std::seed_seq      seed{random_device(), random_device(), random_device(), random_device()};
  std::mt19937       generator(seed);
  uuids::uuid_random_generator uuid_gen(generator);
  return uuids::to_string(uuid_gen());
}

auto ReadAiSidecarIdleStopSeconds() -> int {
  QSettings settings;
  bool      ok    = false;
  const int value = settings
                        .value(QLatin1String(ProjectService::kAiSidecarIdleStopSecondsKey),
                               ProjectService::kDefaultAiSidecarIdleStopSeconds)
                        .toInt(&ok);
  return ProjectService::NormalizedAiSidecarIdleStopSeconds(
      ok ? value : ProjectService::kDefaultAiSidecarIdleStopSeconds);
}

auto MakeAiSidecarRuntimeService() -> std::shared_ptr<AiSidecarRuntimeService> {
  return std::shared_ptr<AiSidecarRuntimeService>(
      new AiSidecarRuntimeService(), [](AiSidecarRuntimeService* runtime) {
        if (runtime == nullptr) {
          return;
        }
        runtime->StopForProjectClose();
        if (QThread::currentThread() == runtime->thread()) {
          delete runtime;
          return;
        }
        QMetaObject::invokeMethod(
            runtime, [runtime]() { delete runtime; }, Qt::BlockingQueuedConnection);
      });
}

// Diagnostic summary of the project database: per-table row counts and min/max key ranges
// (StorageMaintenance::ReadDataSummary). This is NOT a strong integrity check: a mismatch
// produces a warning, not a load failure. Use data_fingerprint (L3) for semantic verification.
auto ComputeProjectDataSummary(const std::vector<StorageTableSummary>& table_summary)
    -> nlohmann::json {
  nlohmann::json tables = nlohmann::json::object();
  for (const auto& table : table_summary) {
    nlohmann::json entry;
    entry["rows"] = table.rows;
    if (table.min_key.has_value() && table.max_key.has_value()) {
      entry["min_id"] = *table.min_key;
      entry["max_id"] = *table.max_key;
    }
    tables[table.table] = entry;
  }

  nlohmann::json summary;
  summary["version"] = 1;
  summary["tables"]  = tables;
  return summary;
}

/// Build the common metadata from the database that the reader will open.
auto ProjectMetadata(const std::filesystem::path& db_path,
                     const std::filesystem::path& meta_path, const std::string& project_uuid,
                     sl_element_id_t element_id, image_id_t image_id,
                     const std::vector<StorageTableSummary>& table_summary)
    -> nlohmann::json {
  return {
      {"db_path", conv::ToBytes(db_path.wstring())},
      {"meta_path", conv::ToBytes(meta_path.wstring())},
      {"project_uuid", project_uuid},
      {"project_file_version", std::string(project_pack::kProjectFileVersion)},
      {"project_file_min_supported_version", std::string(project_pack::kMinSupportedProjectFileVersion)},
      {"project_file_max_supported_version", std::string(project_pack::kMaxSupportedProjectFileVersion)},
      {"start_id", element_id},
      {"image_pool_start_id", image_id},
      {"data_summary", ComputeProjectDataSummary(table_summary)},
  };
}

void WriteProjectMetadata(const std::filesystem::path& path, const nlohmann::json& metadata) {
  std::ofstream file(path);
  if (!file.is_open()) {
    throw std::runtime_error("Failed to open meta file for writing");
  }
  file << metadata.dump(4);
  file.close();
  if (!file) {
    throw std::runtime_error("Failed to write project metadata");
  }
}

}  // namespace

ProjectService::ProjectService(const std::filesystem::path& db_path,
                               const std::filesystem::path& meta_path, ProjectOpenMode open_mode)
    : db_path_(db_path), meta_path_(meta_path) {
  const auto create_new_project = [this]() {
    storage_ = std::make_shared<Storage>(db_path_);
    pool_service_ = std::make_shared<ImagePoolService>(storage_, 0);
    RecreateSleeveService(0);
    filter_service_ = std::make_shared<SleeveFilterService>(storage_);
    RegisterSemanticSearchProvider();
    browse_service_  = std::make_shared<AlbumBrowseService>(sleeve_service_, filter_service_);
    photo_stack_service_ = std::make_shared<PhotoStackService>(storage_);
    package_service_ = std::make_shared<ProjectPackageService>();
    mount_service_   = std::make_shared<MountService>(storage_, sleeve_service_, pool_service_);

    project_uuid_    = GenerateProjectUUID();
  };

  switch (open_mode) {
    case ProjectOpenMode::kLoadExisting:
      LoadProject(meta_path);
      return;
    case ProjectOpenMode::kRecoverExisting:
      LoadProject(meta_path, true);
      return;
    case ProjectOpenMode::kCreateNew:
      create_new_project();
      return;
    case ProjectOpenMode::kLoadOrCreate:
      break;
  }

  std::error_code ec;
  const bool      meta_exists = std::filesystem::exists(meta_path, ec);
  if (ec) {
    throw std::runtime_error("Failed to inspect project metadata path");
  }
  if (meta_exists) {
    LoadProject(meta_path);
    return;
  }
  create_new_project();
}

void ProjectService::StopAiSidecarRuntime() {
  std::shared_ptr<AiSidecarRuntimeService> runtime;
  {
    std::lock_guard lock(ai_sidecar_runtime_mutex_);
    runtime = std::move(ai_sidecar_runtime_service_);
  }
  if (runtime) {
    runtime->StopForProjectClose();
    runtime.reset();
  }
}

ProjectService::~ProjectService() {
  mount_service_.reset();
  photo_stack_service_.reset();
  package_service_.reset();
  StopAiSidecarRuntime();
  browse_service_.reset();
  filter_service_.reset();
  pool_service_.reset();
  sleeve_service_.reset();
  storage_.reset();
}

void ProjectService::UseRecoveryIdentity(const std::string& uuid) {
  if (!project_uuid_from_metadata_) {
    project_uuid_ = uuid;
  }
  if (project_uuid_ != uuid) {
    throw std::runtime_error("The recovery workspace has a different project identity");
  }
}

void ProjectService::SaveProject(const std::filesystem::path& meta_path) {
  if (!sleeve_service_) {
    throw std::runtime_error("SleeveService is not initialized");
  }

  std::lock_guard lock(save_project_mutex_);
  meta_path_ = meta_path;

  WriteProjectMetadata(
      meta_path_,
      ProjectMetadata(db_path_, meta_path_, project_uuid_, sleeve_service_->GetCurrentID(),
                      pool_service_->GetCurrentID(), storage_->Maintenance().ReadDataSummary()));
}

void ProjectService::WritePackageMetadata(const std::filesystem::path& metadata_path,
                                          const std::filesystem::path& snapshot_path) {
  const auto table_summary = StorageMaintenance::ReadSnapshotDataSummary(snapshot_path);
  // Allocation can continue after capture. A higher next ID is safe, and LoadProject also
  // checks stored ID bounds before allocating anything.
  std::lock_guard lock(save_project_mutex_);
  WriteProjectMetadata(
      metadata_path, ProjectMetadata(db_path_, meta_path_, project_uuid_,
                                     sleeve_service_->GetCurrentID(), pool_service_->GetCurrentID(),
                                     table_summary));
}

void ProjectService::RefreshPackageDataSummary(const std::filesystem::path& meta_path,
                                               Storage&                     storage) {
  std::ifstream input(meta_path);
  if (!input) throw std::runtime_error("Cannot read staged project metadata");
  auto metadata = nlohmann::json::parse(input);
  input.close();
  metadata["data_summary"] = ComputeProjectDataSummary(storage.Maintenance().ReadDataSummary());
  std::ofstream output(meta_path, std::ios::trunc);
  output << metadata.dump(4);
  output.flush();
  if (!output) throw std::runtime_error("Cannot write staged project metadata");
}

void ProjectService::LoadProject(const std::filesystem::path& meta_path,
                                 bool                         require_workspace_paths) {
  const auto                               initial_db_path = db_path_;
  std::shared_ptr<AiSidecarRuntimeService> previous_runtime;
  {
    std::lock_guard lock(ai_sidecar_runtime_mutex_);
    previous_runtime = std::move(ai_sidecar_runtime_service_);
  }
  if (previous_runtime) {
    previous_runtime->StopForProjectClose();
    previous_runtime.reset();
  }

  std::ifstream file(meta_path);
  if (!file.is_open()) {
    throw std::runtime_error("Failed to open meta file for reading");
  }

  nlohmann::json metadata;
  file >> metadata;

  if (!metadata.contains("project_file_version") ||
      !metadata.at("project_file_version").is_string()) {
    throw std::runtime_error(
        "Incompatible project format: project metadata version is missing. "
        "This build does not migrate older project packages.");
  }
  {
    const auto file_version = metadata.at("project_file_version").get<std::string>();
    if (!project_pack::ProjectVersionIsSupported(file_version)) {
      throw std::runtime_error(
          "Incompatible project format: project file version '" + file_version +
          "' is not supported (supported " +
          std::string(project_pack::kMinSupportedProjectFileVersion) + " to " +
          std::string(project_pack::kMaxSupportedProjectFileVersion) + "). "
          "This build does not migrate older history, pipeline, or journal layouts.");
    }
  }

  project_uuid_from_metadata_ =
      metadata.contains("project_uuid") && metadata.at("project_uuid").is_string();
  if (project_uuid_from_metadata_) {
    project_uuid_ = metadata.at("project_uuid").get<std::string>();
  } else {
    project_uuid_ = GenerateProjectUUID();
  }

  if (!metadata.contains("db_path")) {
    throw std::runtime_error("Project metadata missing db_path");
  }

  db_path_   = std::filesystem::path(conv::FromBytes(metadata.at("db_path")));
  meta_path_ = meta_path;
  if (metadata.contains("meta_path")) {
    const auto stored_meta_path = std::filesystem::path(conv::FromBytes(metadata.at("meta_path")));
    if (!stored_meta_path.empty()) {
      meta_path_ = stored_meta_path;
    }
  }

  if (require_workspace_paths && (db_path_ != initial_db_path || meta_path_ != meta_path)) {
    throw std::runtime_error("Recovery metadata points outside its working project");
  }
  if (db_path_.empty()) {
    throw std::runtime_error("Project metadata db_path is empty");
  }
  if (!std::filesystem::exists(db_path_)) {
    throw std::runtime_error("Project database file does not exist");
  }

  // Parse data_summary for diagnostic purposes — mismatch is a
  // warning, not a load failure. Old projects carry db_checksum_xxh3_64
  // instead; that field is silently ignored here.
  std::optional<nlohmann::json> expected_summary;
  if (metadata.contains("data_summary") && metadata.at("data_summary").is_object()) {
    expected_summary = metadata.at("data_summary");
  }

  sl_element_id_t start_id = 0;
  if (metadata.contains("start_id")) {
    start_id = static_cast<sl_element_id_t>(metadata.at("start_id"));
  }

  sl_element_id_t image_pool_start_id =
      metadata.contains("image_pool_start_id")
          ? static_cast<sl_element_id_t>(metadata.at("image_pool_start_id"))
          : 0;

  storage_ = std::make_shared<Storage>(db_path_);

  // #1535: a damaged photo stack does not stop the open. Library reads show its members as
  // ordinary photos; ProjectModule reports the stacks in the project_rows_skipped record.
  damaged_photo_stacks_ = storage_->GetPhotoStackStore().FindDamagedStacks();
  for (const auto& stack : damaged_photo_stacks_) {
    qCWarning(diag::projectLog).noquote()
        << QStringLiteral("project.open.photo_stack_skipped stack=%1 cause=%2")
               .arg(QString::fromStdString(stack.stack_id), QString::fromStdString(stack.cause));
  }

  // #1015: the metadata start ids are the values of the last save. A database that was written
  // after that save (a mount scan, then an exit without a save) holds larger ids. Each generator
  // starts at the larger value, so a new element or image never takes an id that a row holds.
  {
    const auto stored = storage_->Maintenance().ReadLargestStoredIds();
    const auto raise  = [](sl_element_id_t& start, int64_t largest_stored, const char* name) {
      if (largest_stored > static_cast<int64_t>(start)) {
        qCWarning(diag::projectLog).noquote()
            << QStringLiteral("project.open.start_id_raised generator=%1 metadata=%2 stored=%3")
                   .arg(QString::fromLatin1(name))
                   .arg(static_cast<qulonglong>(start))
                   .arg(static_cast<qlonglong>(largest_stored));
        start = static_cast<sl_element_id_t>(largest_stored);
      }
    };
    raise(start_id, stored.element_id, "element");
    raise(image_pool_start_id, stored.image_id, "image");
  }

  // Older projects have HNSW indexes on the semantic embedding tables. Search no
  // longer uses them, and while one exists every embedding write needs the vss
  // extension. Drop them; when that fails, the project does not open.
  try {
    storage_->Maintenance().DropHnswIndexesOfOlderProject();
  } catch (const std::exception& e) {
    throw std::runtime_error(std::string("Unable to drop the HNSW index of an older project: ") +
                             e.what());
  }

  if (expected_summary.has_value()) {
    try {
      const auto actual_summary =
          ComputeProjectDataSummary(storage_->Maintenance().ReadDataSummary());
      if (actual_summary != *expected_summary) {
        qCWarning(diag::projectLog).noquote()
            << "Project data summary differs from saved metadata. This may indicate data "
               "changes since the project was saved.";
      }
    } catch (const std::exception& e) {
      qCWarning(diag::projectLog).noquote()
          << "Unable to compute project data summary for comparison:" << e.what();
    } catch (...) {
      qCWarning(diag::projectLog) << "Unable to compute project data summary for comparison.";
    }
  }

  // Best-effort cleanup of Image rows that no library file references (left by imports
  // before failed entries were removed from the image pool). SyncImports is the fix; this
  // only clears rows already on disk. A failure leaves the rows and does not stop the load.
  try {
    storage_->GetImageStore().RemoveImagesWithoutFileBinding();
  } catch (const std::exception& e) {
    qCWarning(diag::projectLog).noquote()
        << "Unable to remove Image rows without a library file:" << e.what();
  }

  // Label assignment stores canonical label keys. Projects from older versions can hold the
  // label text of the model's prompt language (for example 沙漠); rewrite it once here so
  // groups, statistics, and filters compare keys. Best-effort: on failure the rows stay as
  // they are, the project still opens, and the next open tries again.
  {
    std::string label_error;
    const auto  rewritten = storage_->GetSemanticLabelStore().CanonicalizeImageLabels(&label_error);
    if (!rewritten.has_value()) {
      qCWarning(diag::semanticLog).noquote()
          << QStringLiteral("project.open.label_canonicalize_failed error=%1")
                 .arg(QString::fromStdString(label_error));
    } else if (*rewritten > 0) {
      qCInfo(diag::semanticLog).noquote()
          << QStringLiteral("project.open.label_canonicalized texts=%1").arg(*rewritten);
    }
  }

  pool_service_ = std::make_shared<ImagePoolService>(storage_, image_pool_start_id);
  RecreateSleeveService(start_id);
  filter_service_ = std::make_shared<SleeveFilterService>(storage_);
  RegisterSemanticSearchProvider();
  browse_service_  = std::make_shared<AlbumBrowseService>(sleeve_service_, filter_service_);
  photo_stack_service_ = std::make_shared<PhotoStackService>(storage_);
  package_service_ = std::make_shared<ProjectPackageService>();
  mount_service_   = std::make_shared<MountService>(storage_, sleeve_service_, pool_service_);
}

void ProjectService::RecreateSleeveService(sl_element_id_t start_id) {
  if (!storage_) {
    throw std::runtime_error("Storage is not initialized");
  }
  sleeve_service_ =
      std::make_shared<SleeveServiceImpl>(storage_, pool_service_, db_path_, start_id);
}

void ProjectService::RegisterSemanticSearchProvider() {
  if (!filter_service_ || !storage_) {
    return;
  }
  filter_service_->SetSemanticSearchProvider(std::make_shared<ProjectSemanticSearchProvider>(
      storage_, [this]() { return GetAiSidecarRuntimeService(); }));
}

auto ProjectService::GetAiSidecarRuntimeService() const
    -> std::shared_ptr<AiSidecarRuntimeService> {
  std::lock_guard lock(ai_sidecar_runtime_mutex_);
  if (!ai_sidecar_runtime_service_) {
    ai_sidecar_runtime_service_ = MakeAiSidecarRuntimeService();
    ai_sidecar_runtime_service_->SetIdleStopDelay(
        std::chrono::seconds(ReadAiSidecarIdleStopSeconds()));
  }
  return ai_sidecar_runtime_service_;
}

auto ProjectService::NormalizedAiSidecarIdleStopSeconds(int seconds) -> int {
  switch (seconds) {
    case 0:
    case 30:
    case 60:
    case 300:
    case 900:
    case -1:
      return seconds;
    default:
      return kDefaultAiSidecarIdleStopSeconds;
  }
}

void ProjectService::SetAiSidecarIdleStopSeconds(int seconds) {
  GetAiSidecarRuntimeService()->SetIdleStopDelay(
      std::chrono::seconds(NormalizedAiSidecarIdleStopSeconds(seconds)));
}

};  // namespace altraw
