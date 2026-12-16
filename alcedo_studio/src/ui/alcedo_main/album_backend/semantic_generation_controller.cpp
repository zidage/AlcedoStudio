//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/semantic_generation_controller.hpp"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMetaObject>
#include <QPointer>
#include <QSettings>
#include <QTimer>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <limits>
#include <string>
#include <thread>
#include <utility>

#include "app/album_browse_service.hpp"
#include "app/model_asset_catalog.hpp"
#include "app/project_service.hpp"
#include "app/semantic_input_image_service.hpp"
#include "storage/store/semantic/semantic_label_config.hpp"
#include "ui/alcedo_main/album_backend/background_task_controller.hpp"
#include "ui/alcedo_main/album_backend/library_module.hpp"
#include "ui/alcedo_main/album_backend/model_download_controller.hpp"
#include "ui/alcedo_main/album_backend/nikon_he_recovery_controller.hpp"
#include "ui/alcedo_main/album_backend/project_module.hpp"
#include "ui/alcedo_main/album_backend/semantic_generation_controller.hpp"
#include "ui/alcedo_main/album_backend/ui_status_sink.hpp"

namespace alcedo::ui {

using namespace std::chrono_literals;

#define PL_TEXT(text, ...)                     \
  i18n::MakeLocalizedText(ALCEDO_I18N_CONTEXT, \
                          QT_TRANSLATE_NOOP(ALCEDO_I18N_CONTEXT, text) __VA_OPT__(, ) __VA_ARGS__)

namespace {

constexpr auto   kSemanticGenerationImportPreferenceKey = "semantic/importGenerationPreference";
constexpr auto   kSemanticPreferenceAsk                 = "ask";
constexpr auto   kSemanticPreferenceAlways              = "always";
constexpr auto   kSemanticPreferenceNever               = "never";
constexpr auto   kAiSidecarRuntimeStartupTimeout        = 60s;
constexpr auto   kJinaClipProfileId                     = "jina-clip-v2-int8-multilingual";
constexpr auto   kSiglip2ProfileId                      = "siglip2-b32-256-multilingual";
constexpr auto   kSiglip2CoreMlProfileId                = "siglip2-base-256-coreml-macos";
constexpr size_t kMobileClipBatchSize                   = 64;
constexpr size_t kJinaClipBatchSize                     = 4;
constexpr size_t kSiglip2BatchSize                      = 32;
constexpr size_t kCoreMlImageBatchSize                  = 1;
constexpr size_t kCoreMlTextBatchSize                   = 8;

auto             SemanticModelKeyFromInfo(const AiSidecarRuntimeModelInfo& info) -> std::string {
  if (info.revision.empty()) {
    return info.model_id;
  }
  return info.model_id + "@" + info.revision;
}

auto NormalizedSemanticPreference(QString preference) -> QString {
  preference = preference.trimmed().toLower();
  if (preference == QLatin1String(kSemanticPreferenceAlways) ||
      preference == QLatin1String(kSemanticPreferenceNever)) {
    return preference;
  }
  return QString::fromLatin1(kSemanticPreferenceAsk);
}

auto ClampToInt(size_t value) -> int {
  return static_cast<int>(
      std::min<size_t>(value, static_cast<size_t>(std::numeric_limits<int>::max())));
}

auto QStringToPath(const QString& value) -> std::filesystem::path {
#ifdef _WIN32
  return std::filesystem::path(value.toStdWString());
#else
  return std::filesystem::path(value.toStdString());
#endif
}

auto ModelLabelLanguage(const AiSidecarRuntimeModelInfo& info) -> SemanticLabelLanguage {
  return SemanticLabelLanguageForModel(info.profile_id.empty() ? info.model_id : info.profile_id,
                                       info.language);
}

auto ModelLabelLanguage(const SemanticResolvedModelManifest& manifest) -> SemanticLabelLanguage {
  return SemanticLabelLanguageForModel(
      manifest.profile_id.empty() ? manifest.model_id : manifest.profile_id, manifest.language);
}

auto EmbeddingBatchSizeForProfile(const AiSidecarRuntimeModelInfo& info) -> size_t {
  const auto profile_id = info.profile_id.empty() ? info.model_id : info.profile_id;
  if (profile_id == kJinaClipProfileId) {
    return kJinaClipBatchSize;
  }
  if (profile_id == kSiglip2CoreMlProfileId) {
    return kCoreMlImageBatchSize;
  }
  if (profile_id == kSiglip2ProfileId) {
    return kSiglip2BatchSize;
  }
  return kMobileClipBatchSize;
}

auto LabelPrototypeBatchSizeForProfile(const AiSidecarRuntimeModelInfo& info) -> size_t {
  const auto profile_id = info.profile_id.empty() ? info.model_id : info.profile_id;
  if (profile_id == kSiglip2CoreMlProfileId) {
    return kCoreMlTextBatchSize;
  }
  return EmbeddingBatchSizeForProfile(info);
}

auto LabelPrototypeBatchSizeForProfile(const SemanticResolvedModelManifest& manifest) -> size_t {
  const AiSidecarRuntimeModelInfo info{.profile_id = manifest.profile_id,
                                       .model_id   = manifest.model_id};
  return LabelPrototypeBatchSizeForProfile(info);
}

auto EmbeddingTimeoutForProfile(const AiSidecarRuntimeModelInfo& info)
    -> std::chrono::milliseconds {
  const auto profile_id = info.profile_id.empty() ? info.model_id : info.profile_id;
  if (profile_id == kJinaClipProfileId) {
    return 120s;
  }
  if (profile_id == kSiglip2CoreMlProfileId) {
    return 120s;
  }
  if (profile_id == kSiglip2ProfileId) {
    return 60s;
  }
  return 30s;
}

auto EmbeddingTimeoutForProfile(const SemanticResolvedModelManifest& manifest)
    -> std::chrono::milliseconds {
  const AiSidecarRuntimeModelInfo info{.profile_id = manifest.profile_id,
                                       .model_id   = manifest.model_id};
  return EmbeddingTimeoutForProfile(info);
}

}  // namespace

SemanticGenerationController::SemanticGenerationController(
    ProjectModule* project, LibraryModule* library, ModelDownloadController* model_download,
    BackgroundTaskController* background_tasks, IUiStatusSink* status, QObject* parent)
    : QObject(parent), project_(project), library_(library), model_download_(model_download),
      background_tasks_(background_tasks), status_(status) {
  connect(model_download_, &ModelDownloadController::ModelRemoved, this,
          [this](const QString& profileId) { OnModelRemoved(profileId); });
}

void SemanticGenerationController::SetEditorGpuResourceRelease(
    EditorGpuResourceReleaseHooks hooks) {
  editor_gpu_release_ = std::move(hooks);
}

void SemanticGenerationController::BindCollaborators(NikonHeRecoveryController* nikon) {
  nikon_ = nikon;
}

bool SemanticGenerationController::PromptVisible() const {
  return prompt_pending_ && !running_ && !(nikon_ && nikon_->is_active());
}

void SemanticGenerationController::StartPendingGeneration(bool forceRegenerate) {
  StartGenerationForItems(pending_items_, forceRegenerate);
}

void SemanticGenerationController::SkipPendingGeneration(bool rememberChoice) {
  if (rememberChoice) {
    SetImportPreference(QString::fromLatin1(kSemanticPreferenceNever));
  }
  ClearPrompt();
  status_text_ = PL_TEXT("Semantic generation skipped.");
  emit StateChanged();
}

QString SemanticGenerationController::ImportPreference() const {
  return NormalizedSemanticPreference(
      QSettings{}
          .value(QLatin1String(kSemanticGenerationImportPreferenceKey),
                 QLatin1String(kSemanticPreferenceAsk))
          .toString());
}

void SemanticGenerationController::SetImportPreference(const QString& preference) {
  QSettings{}.setValue(QLatin1String(kSemanticGenerationImportPreferenceKey),
                       NormalizedSemanticPreference(preference));
  emit StateChanged();
}

int SemanticGenerationController::SidecarIdleStopSeconds() const {
  bool      ok    = false;
  const int value = QSettings{}
                        .value(QLatin1String(ProjectService::kAiSidecarIdleStopSecondsKey),
                               ProjectService::kDefaultAiSidecarIdleStopSeconds)
                        .toInt(&ok);
  return ProjectService::NormalizedAiSidecarIdleStopSeconds(
      ok ? value : ProjectService::kDefaultAiSidecarIdleStopSeconds);
}

void SemanticGenerationController::SetSidecarIdleStopSeconds(int seconds) {
  const int normalized = ProjectService::NormalizedAiSidecarIdleStopSeconds(seconds);
  QSettings{}.setValue(QLatin1String(ProjectService::kAiSidecarIdleStopSecondsKey), normalized);
  if (auto project = project_->handler().project()) {
    project->SetAiSidecarIdleStopSeconds(normalized);
  }
  emit StateChanged();
}

QString SemanticGenerationController::ActiveModelProfileId() const {
  auto project = project_->handler().project();
  if (!project) {
    return {};
  }
  std::string error;
  const auto  model =
      project->GetStorage()->GetSemanticModelRegistry().ActiveModel(&error);
  if (!model.has_value()) {
    return {};
  }
  return QString::fromStdString(model->profile_id_.empty() ? model->model_id_ : model->profile_id_);
}

QString SemanticGenerationController::ActiveModelDisplayName() const {
  auto project = project_->handler().project();
  if (!project) {
    return PL_TEXT("No active model").Render();
  }
  std::string error;
  const auto  model =
      project->GetStorage()->GetSemanticModelRegistry().ActiveModel(&error);
  if (!model.has_value()) {
    return PL_TEXT("No active model").Render();
  }
  if (const auto* profile = model_download_->FindProfile(QString::fromStdString(
          model->profile_id_.empty() ? model->model_id_ : model->profile_id_))) {
    return QString::fromLatin1(profile->display_name);
  }
  return QString::fromStdString(model->model_id_);
}

QString SemanticGenerationController::ActiveModelKeyQString() const {
  return QString::fromStdString(ActiveModelKey());
}

auto SemanticGenerationController::RuntimeOptionsForCurrentSidecarSnapshot(
    bool requireModelInfo) const -> AiSidecarRuntimeOptions {
  // The sidecar identity is the open project's active model (AI Models plan, P10). Without one
  // the sidecar starts without a semantic model; AI Mask and image analysis still run.
  if (const auto* profile = model_download_->FindProfile(ActiveModelProfileId())) {
    auto options               = RuntimeOptionsForProfile(*profile);
    options.require_model_info = requireModelInfo;
    return options;
  }
  AiSidecarRuntimeOptions options;
  options.model_root  = QStringToPath(model_download_->ModelDownloadDirectory());
  options.hf_endpoint = model_download_->EffectiveModelEndpoint().toStdString();
  options.allow_download     = false;
  options.require_model_info = false;
  options.startup_timeout    = kAiSidecarRuntimeStartupTimeout;
  return options;
}

void SemanticGenerationController::RefreshSemanticState() {
  model_download_->RefreshModels();
  RefreshAlbumSummary();
  emit StateChanged();
}

bool SemanticGenerationController::RejectActivation(const QString&             profileId,
                                                    const i18n::LocalizedText& reason) {
  model_download_->SetModelMessage(profileId, reason, true);
  emit StateChanged();
  return false;
}

bool SemanticGenerationController::ActivateModel(const QString& profileId) {
  const auto* profile = model_download_->FindProfile(profileId);
  if (profile == nullptr) {
    return false;
  }
  const QString profile_id = QString::fromLatin1(profile->profile_id);
  if (model_activation_running_) {
    return RejectActivation(profile_id, PL_TEXT("Another model activation is running."));
  }
  if (running_) {
    return RejectActivation(
        profile_id,
        PL_TEXT("Finish or cancel semantic generation before activating another model."));
  }
  auto project = project_->handler().project();
  if (!project) {
    return RejectActivation(profile_id,
                            PL_TEXT("Open a project before activating a semantic model."));
  }

  QString    manifest_error;
  const auto manifest = model_download_->LoadResolvedManifest(profile_id, &manifest_error);
  if (!manifest.has_value()) {
    return RejectActivation(profile_id, manifest_error.isEmpty()
                                            ? PL_TEXT("Install the model before activating it.")
                                            : PL_TEXT("Cannot activate model: %1", manifest_error));
  }
  const std::string model_key = manifest->revision.empty()
                                    ? manifest->model_id
                                    : manifest->model_id + "@" + manifest->revision;
  if (project->GetStorage()->GetSemanticModelRegistry().ActiveModelKey() == model_key) {
    return RejectActivation(profile_id, PL_TEXT("This model is already active for this project."));
  }
  auto runtime = project->GetAiSidecarRuntimeService();
  if (!runtime) {
    return RejectActivation(profile_id, PL_TEXT("Semantic runtime service is unavailable."));
  }
  auto sidecar_lease = runtime->AcquireLease();
  if (!sidecar_lease) {
    return RejectActivation(profile_id, PL_TEXT("Semantic runtime service is unavailable."));
  }

  const auto label_language  = ModelLabelLanguage(*manifest);
  const auto runtime_options = RuntimeOptionsForProfile(*profile);
  model_activation_running_  = true;
  activating_profile_id_     = profile_id;
  model_download_->SetModelMessage(profile_id, PL_TEXT("Activating model and preparing labels..."),
                                   false);
  emit StateChanged();
  // The task bar shows the activation, and its locks block a model swap, a second generation,
  // and model file changes.
  model_activation_task_id_ = RegisterActivationTask(profile_id);

  QPointer<SemanticGenerationController> self(this);
  std::thread([self, project = std::move(project), runtime = std::move(runtime),
               manifest      = *manifest, model_key, label_language, runtime_options, profile_id,
               sidecar_lease = std::move(sidecar_lease)]() mutable {
    bool        ok             = false;
    bool        prototype_warm = false;
    std::string message;

    auto        finish = [&]() {
      if (!self) {
        return;
      }
      QMetaObject::invokeMethod(
          self,
          [self, ok, prototype_warm, model_key, profile_id,
           message = std::move(message)]() mutable {
            if (!self) {
              return;
            }
            self->model_activation_running_ = false;
            self->activating_profile_id_.clear();
            i18n::LocalizedText text;
            if (ok) {
              self->model_key_ = model_key;
              text =
                  prototype_warm
                      ? PL_TEXT("%1 is active for this project. Label prompts are ready.",
                                self->ActiveModelDisplayName())
                      : PL_TEXT("%1 is active for this project.", self->ActiveModelDisplayName());
            } else {
              const QString detail = QString::fromUtf8(message.c_str());
              text                 = detail.isEmpty() ? PL_TEXT("Semantic model activation failed.")
                                                      : PL_TEXT("Semantic model activation failed: %1", detail);
              // The model row and the task entry show it (#1304).
              self->ReportRecord(ErrorRecordFromMessageOr(text.Render().toStdString(),
                                                          ErrorCategory::SemanticLabelsFailed),
                                 FunctionErrorDisplay::ReportingPath);
            }
            self->model_download_->SetModelMessage(profile_id, text, !ok);
            if (!self->model_activation_task_id_.isEmpty()) {
              self->background_tasks_->FinishTask(
                  self->model_activation_task_id_,
                  ok ? BackgroundTaskState::Succeeded : BackgroundTaskState::Failed, text.Render());
              self->model_activation_task_id_.clear();
            }
            if (ok) {
              self->RefreshAlbumSummary();
              self->library_->ReloadCurrentFolder();
            }
            emit self->StateChanged();
          },
          Qt::QueuedConnection);
    };

    auto&       models         = project->GetStorage()->GetSemanticModelRegistry();
    auto&       labels         = project->GetStorage()->GetSemanticLabelStore();
    const auto  prompt_hash    = SemanticPromptConfigHashForLanguage(label_language);
    const bool  already_active = models.ActiveModelKey() == model_key;
    std::string error;
    if (!models.UpsertModel(
            SemanticModelRecord{.model_key_     = model_key,
                                .model_id_      = manifest.model_id,
                                .revision_      = manifest.revision,
                                .embedding_dim_ = static_cast<int>(manifest.embedding_dimension),
                                .image_size_    = static_cast<int>(manifest.image_size),
                                .engine_id_     = manifest.engine_profile_id,
                                .profile_id_    = manifest.profile_id,
                                .supported_text_languages_json_ =
                                    SemanticSupportedTextLanguagesJson(label_language),
                                .prompt_config_hash_  = prompt_hash,
                                .asset_manifest_json_ = {},
                                .active_              = already_active},
            &error)) {
      message = error;
      finish();
      return;
    }

    const auto query_count     = labels.CountLabelQueries(prompt_hash);
    const auto prototype_count = labels.CountLabelPrototypes(model_key, prompt_hash);
    prototype_warm             = query_count > 0 && prototype_count >= query_count;
    if (!prototype_warm) {
      auto runtime_status = runtime->Status();
      if (runtime_status.state != AiSidecarRuntimeState::kReady ||
          !runtime_status.model_info.has_value() ||
          runtime_status.model_info->model_id != manifest.model_id) {
        // Interactive boot: this runs on the worker thread, but
        // StartAndWaitInteractive marshals to the runtime's (UI) thread via
        // BlockingQueuedConnection and pumps the event loop there during the
        // readiness poll — so the UI stays responsive while the cold sidecar
        // comes up. A running sidecar of another model (or of no model) restarts
        // with this model when no other operation holds it.
        if (!runtime->StartAndWaitInteractive(runtime_options)) {
          runtime_status = runtime->Status();
          message        = runtime_status.message.empty() ? "semantic runtime failed to start"
                                                          : runtime_status.message;
          finish();
          return;
        }
        runtime_status = runtime->Status();
      }
      if (runtime_status.state != AiSidecarRuntimeState::kReady ||
          !runtime_status.model_info.has_value()) {
        message = runtime_status.message.empty()
                      ? "semantic runtime did not report model information"
                      : runtime_status.message;
        finish();
        return;
      }
      if (runtime_status.model_info->model_id != manifest.model_id) {
        message =
            "the running semantic runtime serves another model; finish the running AI "
            "task and activate again";
        finish();
        return;
      }
      auto embedder = std::make_shared<AiSidecarRuntimeImageEmbeddingClient>(runtime);
      SemanticGenerationPersistenceOptions persistence;
      persistence.label_store                = &labels;
      persistence.embedding_store            = &project->GetStorage()->GetSemanticEmbeddingStore();
      persistence.model_key                  = model_key;
      persistence.prompt_config_hash         = prompt_hash;
      persistence.label_prototype_batch_size = LabelPrototypeBatchSizeForProfile(manifest);
      if (!SemanticGenerationService::EnsureLabelPrototypes(
              persistence, embedder, EmbeddingTimeoutForProfile(manifest), &error)) {
        message = error;
        finish();
        return;
      }
      prototype_warm = true;
    }

    if (!models.SetActiveModelKey(model_key, &error)) {
      message = error;
      finish();
      return;
    }

    ok = true;
    finish();
  }).detach();
  return true;
}

void SemanticGenerationController::OnModelRemoved(const QString& profileId) {
  auto        project = project_->handler().project();
  const auto* active  = model_download_->FindProfile(ActiveModelProfileId());
  if (!project || active == nullptr || QString::fromLatin1(active->profile_id) != profileId) {
    return;
  }
  std::string error;
  if (!project->GetStorage()->GetSemanticModelRegistry().ClearActiveModel(&error)) {
    model_download_->SetModelMessage(
        profileId,
        PL_TEXT("The project still uses the removed model: %1", QString::fromStdString(error)),
        true);
    emit StateChanged();
    return;
  }
  model_key_.clear();
  RefreshAlbumSummary();
  library_->ReloadCurrentFolder();
  emit StateChanged();
}

void SemanticGenerationController::CancelGeneration() {
  if (job_) {
    job_->Cancel();
    if (!background_task_id_.isEmpty()) {
      background_tasks_->UpdateTaskState(background_task_id_,
                                                BackgroundTaskState::Canceling);
    }
    status_text_ = PL_TEXT("Cancelling semantic generation...");
    emit StateChanged();
    return;
  }
  if (!running_) {
    return;
  }
  // Start phase: the editor GPU release or the interactive sidecar boot is still running (job_ is
  // null). Flag the cancel so the start ends after the release, or the boot-failure path finishes
  // the task as Canceled, and ask the runtime to abort the boot at its next poll checkpoint.
  start_canceled_ = true;
  auto project = project_->handler().project();
  auto runtime = project ? project->GetAiSidecarRuntimeService() : nullptr;
  if (runtime) {
    runtime->RequestCancelStart();
  }
  if (!background_task_id_.isEmpty()) {
    background_tasks_->UpdateTaskState(background_task_id_,
                                              BackgroundTaskState::Canceling);
  }
  status_text_ = PL_TEXT("Cancelling semantic generation...");
  emit StateChanged();
}

void SemanticGenerationController::RefreshAlbumSummary() {
  const auto previous_total     = album_total_count_;
  const auto previous_labeled   = album_labeled_count_;
  const auto previous_unlabeled = album_unlabeled_count_;
  const auto previous_summary   = album_summary_text_;

  auto       project            = project_->handler().project();
  auto       browse             = project ? project->GetAlbumBrowseService() : nullptr;
  if (!project || !browse) {
    album_total_count_     = 0;
    album_labeled_count_   = 0;
    album_unlabeled_count_ = 0;
    album_summary_text_    = PL_TEXT("Open a project before running AI content recognition.");
    if (previous_total != album_total_count_ || previous_labeled != album_labeled_count_ ||
        previous_unlabeled != album_unlabeled_count_ ||
        previous_summary.source_ != album_summary_text_.source_ ||
        previous_summary.args_ != album_summary_text_.args_) {
      emit StateChanged();
    }
    return;
  }

  album_total_count_   = static_cast<int>(std::min<size_t>(
      browse->CountFilesInFolderById(0), static_cast<size_t>(std::numeric_limits<int>::max())));

  const auto model_key = ActiveModelKey();
  if (model_key.empty()) {
    album_labeled_count_ = 0;
  } else {
    album_labeled_count_ = static_cast<int>(std::min<size_t>(
        project->GetStorage()->GetSemanticLabelStore().CountImageLabelsInFolder(
            0, model_key),
        static_cast<size_t>(std::numeric_limits<int>::max())));
  }
  album_unlabeled_count_ = std::max(0, album_total_count_ - album_labeled_count_);
  album_summary_text_    = PL_TEXT("%1 image(s) total. %2 already have labels, %3 need labels.",
                                   album_total_count_, album_labeled_count_, album_unlabeled_count_);
  if (previous_total != album_total_count_ || previous_labeled != album_labeled_count_ ||
      previous_unlabeled != album_unlabeled_count_ ||
      previous_summary.source_ != album_summary_text_.source_ ||
      previous_summary.args_ != album_summary_text_.args_) {
    emit StateChanged();
  }
}

void SemanticGenerationController::StartAlbumGeneration(bool forceRegenerate) {
  auto project = project_->handler().project();
  auto browse  = project ? project->GetAlbumBrowseService() : nullptr;
  if (!project || !browse) {
    status_text_ = PL_TEXT("Semantic generation is unavailable without an open project.");
    emit StateChanged();
    return;
  }

  std::vector<SemanticGenerationItem> items;
  const auto                          files = browse->ListFilesInFolderById(0);
  items.reserve(files.size());
  for (const auto& file : files) {
    if (file.file_id_ == 0 || file.image_id_ == 0) {
      continue;
    }
    items.push_back(SemanticGenerationItem{file.file_id_, file.image_id_});
  }

  StartGenerationForItems(std::move(items), forceRegenerate);
}

void SemanticGenerationController::QueuePrompt(std::vector<SemanticGenerationItem> items) {
  pending_items_  = std::move(items);
  prompt_pending_ = !pending_items_.empty();
  total_          = static_cast<int>(pending_items_.size());
  embedded_       = 0;
  skipped_        = 0;
  failed_         = 0;
  canceled_       = 0;
  if (prompt_pending_) {
    status_text_ = PL_TEXT("Generate semantic labels for %1 imported image(s)?", total_);
  }
  emit StateChanged();
  ResumeQueuedWorkflow();
}

void SemanticGenerationController::ResumeQueuedWorkflow() {
  if (!prompt_pending_ || running_ || (nikon_ && nikon_->is_active())) {
    emit StateChanged();
    return;
  }

  const QString preference =
      NormalizedSemanticPreference(QSettings{}
                                       .value(QLatin1String(kSemanticGenerationImportPreferenceKey),
                                              QLatin1String(kSemanticPreferenceAsk))
                                       .toString());
  // "never" suppresses the generate prompt — users who opt out of AI features
  // never see it.
  if (preference == QLatin1String(kSemanticPreferenceNever)) {
    ClearPrompt();
    // QueuePrompt already emitted StateChanged while prompt_pending_ was true,
    // which synchronously opened the dialog. Re-emit so the QML binding
    // re-evaluates promptVisible to false and the dialog actually closes;
    // otherwise the suppression is invisible to the UI.
    emit StateChanged();
    return;
  }
  // A fresh project (no model registered) can't generate labels yet. Drop the
  // import batch silently — users install/activate a model in Settings when
  // they want labels; album Generate covers unlabeled images later.
  if (IsFreshProject()) {
    ClearPrompt();
    status_text_ = PL_TEXT(
        "No AI model activated — open Settings to install one before generating labels.");
    emit StateChanged();
    return;
  }
  if (preference == QLatin1String(kSemanticPreferenceAlways)) {
    StartPendingGeneration(false);
    return;
  }
  emit StateChanged();
}

auto SemanticGenerationController::StoredModelKey() const -> std::string {
  auto project = project_->handler().project();
  if (!project) {
    return {};
  }
  return project->GetStorage()->GetSemanticModelRegistry().ActiveModelKey();
}

bool SemanticGenerationController::IsFreshProject() const {
  auto project = project_->handler().project();
  if (!project) {
    return false;
  }
  return project->GetStorage()->GetSemanticModelRegistry().ListModels().empty();
}

auto SemanticGenerationController::ActiveModelKey() const -> std::string {
  const auto stored = StoredModelKey();
  if (!stored.empty()) {
    return stored;
  }
  return model_key_;
}

auto SemanticGenerationController::LabelDisplayText(sl_element_id_t elementId) const -> QString {
  const auto model_key = ActiveModelKey();
  if (model_key.empty()) {
    return {};
  }
  auto project = project_->handler().project();
  if (!project) {
    return {};
  }
  return ReadSemanticLabelDisplayText(*project->GetStorage(), elementId, model_key,
                                      CurrentUiSemanticLabelLanguage());
}

void SemanticGenerationController::StartGenerationForItems(
    std::vector<SemanticGenerationItem> items, bool forceRegenerate) {
  if (running_) {
    return;
  }
  if (items.empty()) {
    prompt_pending_ = false;
    status_text_    = PL_TEXT("No images are waiting for semantic generation.");
    RefreshAlbumSummary();
    emit StateChanged();
    return;
  }

  pending_items_  = std::move(items);
  prompt_pending_ = false;
  running_        = true;
  start_canceled_ = false;
  embedded_       = 0;
  skipped_        = 0;
  failed_         = 0;
  canceled_       = 0;
  total_          = 0;
  status_text_    = PL_TEXT("Preparing semantic generation...");
  status_->SetTaskState(status_text_, 0, true);
  emit                                   StateChanged();

  QPointer<SemanticGenerationController> self(this);
  QTimer::singleShot(160, this, [self, forceRegenerate]() {
    if (self) {
      self->ContinueGenerationForItems(forceRegenerate);
    }
  });
}

void SemanticGenerationController::ContinueGenerationForItems(bool forceRegenerate) {
  if (!running_) {
    return;
  }

  auto project   = project_->handler().project();
  auto pipelines = project_->handler().pipeline_service();
  if (!project || !pipelines) {
    EndStart(PL_TEXT("Semantic generation is unavailable without an open project."), false,
             ErrorCategory::SemanticLabelsFailed);
    return;
  }

  auto runtime = project->GetAiSidecarRuntimeService();
  if (!runtime) {
    EndStart(PL_TEXT("Semantic runtime service is unavailable."), false,
             ErrorCategory::AiRuntimeUnavailable);
    return;
  }
  sidecar_lease_ = runtime->AcquireLease();
  if (!sidecar_lease_) {
    EndStart(PL_TEXT("Semantic runtime service is unavailable."), false,
             ErrorCategory::AiRuntimeUnavailable);
    return;
  }
  if (model_download_->FindProfile(ActiveModelProfileId()) == nullptr) {
    EndStart(PL_TEXT("Activate an AI model in Settings before generating labels."), false);
    return;
  }
  if (!editor_gpu_release_.release) {
    ContinueAfterEditorGpuRelease(forceRegenerate, true, {});
    return;
  }
  // The editor keeps the GPU resources of the open image; the sidecar model and the committed-state
  // renders of the job allocate only after the editor released them.
  editor_gpu_released_ = true;
  QPointer<SemanticGenerationController> self(this);
  editor_gpu_release_.release([self, forceRegenerate](bool success, std::string error) {
    if (!self) {
      return;
    }
    QMetaObject::invokeMethod(
        self,
        [self, forceRegenerate, success, error = std::move(error)]() {
          if (self) {
            self->ContinueAfterEditorGpuRelease(forceRegenerate, success, error);
          }
        },
        Qt::QueuedConnection);
  });
}

void SemanticGenerationController::ContinueAfterEditorGpuRelease(bool               forceRegenerate,
                                                                 bool               released,
                                                                 const std::string& error) {
  if (!running_) {
    ResumeEditorGpu();
    return;
  }
  if (!released) {
    EndStart(
        PL_TEXT("Releasing the editor GPU resources failed: %1", QString::fromStdString(error)),
        false, ErrorCategory::SemanticLabelsFailed);
    return;
  }
  if (start_canceled_) {
    EndStart(PL_TEXT("Semantic generation canceled."), true);
    return;
  }
  // The project can close while the release runs.
  auto project   = project_->handler().project();
  auto pipelines = project_->handler().pipeline_service();
  auto runtime   = project ? project->GetAiSidecarRuntimeService() : nullptr;
  if (!project || !pipelines || !runtime) {
    EndStart(PL_TEXT("Semantic generation is unavailable without an open project."), false,
             ErrorCategory::SemanticLabelsFailed);
    return;
  }

  AiSidecarRuntimeOptions runtime_options = RuntimeOptionsForCurrentSidecarSnapshot(true);
  auto                    runtime_status  = runtime->Status();
  if (runtime_status.state != AiSidecarRuntimeState::kReady ||
      !runtime_status.model_info.has_value()) {
    status_text_ = PL_TEXT("Starting semantic runtime...");
    emit StateChanged();
    // Register the run as a background task BEFORE the boot so the task bar
    // mirrors the sidecar startup as part of the job and the user can cancel
    // mid-boot. The interactive boot pumps the Qt event loop, keeping the UI
    // responsive while the cold sidecar comes up (a sync StartAndWait here
    // would freeze the UI for up to the 60s startup timeout).
    if (background_task_id_.isEmpty()) {
      background_task_id_ = RegisterBackgroundTask();
    }
    if (!runtime->StartAndWaitInteractive(runtime_options)) {
      if (start_canceled_) {
        EndStart(PL_TEXT("Semantic generation canceled."), true);
        return;
      }
      runtime_status        = runtime->Status();
      const QString message = QString::fromStdString(runtime_status.message);
      EndStart(message.isEmpty() ? PL_TEXT("Semantic runtime failed to start.")
                                 : PL_TEXT("Semantic runtime failed to start: %1", message),
               false, ErrorCategory::AiRuntimeUnavailable);
      return;
    }

    runtime_status = runtime->Status();
    if (runtime_status.state != AiSidecarRuntimeState::kReady ||
        !runtime_status.model_info.has_value()) {
      const QString message = QString::fromStdString(runtime_status.message);
      EndStart(message.isEmpty() ? PL_TEXT("Semantic runtime did not report model information.")
                                 : PL_TEXT("Semantic runtime is not ready: %1", message),
               false, ErrorCategory::AiRuntimeUnavailable);
      return;
    }
  }

  auto&             storage        = *project->GetStorage();
  const std::string model_key      = SemanticModelKeyFromInfo(*runtime_status.model_info);
  const auto        label_language = ModelLabelLanguage(*runtime_status.model_info);
  std::string       registration_error;
  if (!storage.GetSemanticModelRegistry().UpsertModel(
          SemanticModelRecord{
              .model_key_     = model_key,
              .model_id_      = runtime_status.model_info->model_id,
              .revision_      = runtime_status.model_info->revision,
              .embedding_dim_ = static_cast<int>(runtime_status.model_info->embedding_dimension),
              .image_size_    = static_cast<int>(runtime_status.model_info->image_size),
              .engine_id_     = runtime_status.model_info->provider,
              .profile_id_    = runtime_status.model_info->profile_id,
              .supported_text_languages_json_ = SemanticSupportedTextLanguagesJson(label_language),
              .prompt_config_hash_            = SemanticPromptConfigHashForLanguage(label_language),
              .active_                        = true},
          &registration_error)) {
    EndStart(PL_TEXT("Semantic model registration failed: %1",
                     QString::fromStdString(registration_error)),
             false, ErrorCategory::SemanticLabelsFailed);
    return;
  }

  // The job skips the images that already have labels, with one query on its worker thread.
  model_key_ = model_key;
  total_     = ClampToInt(pending_items_.size());
  embedded_  = 0;
  skipped_   = 0;
  failed_    = 0;
  canceled_  = 0;
  ResetRemainingTimeEstimate();
  status_text_ = PL_TEXT("Generating semantic labels for %1 image(s)...", total_);

  SemanticGenerationOptions options;
  options.embedding_batch_size = EmbeddingBatchSizeForProfile(*runtime_status.model_info);
  options.embedding_timeout    = EmbeddingTimeoutForProfile(*runtime_status.model_info);
  options.expected_model_info  = runtime_status.model_info;
  options.force_regenerate     = forceRegenerate;
  SemanticGenerationPersistenceOptions persistence;
  persistence.label_store        = &storage.GetSemanticLabelStore();
  persistence.embedding_store    = &storage.GetSemanticEmbeddingStore();
  persistence.model_key          = model_key;
  persistence.prompt_config_hash = SemanticPromptConfigHashForLanguage(label_language);
  persistence.label_prototype_batch_size =
      LabelPrototypeBatchSizeForProfile(*runtime_status.model_info);
  options.persistence = persistence;

  // The model input images come from their own service: camera previews of unedited RAW files and
  // renders of the committed state for the others. The job ends the service on its thread.
  auto inputs         = std::make_shared<SemanticInputImageService>(
      project->GetImagePoolService(), pipelines,
      std::max<uint32_t>(1, runtime_status.model_info->image_size));
  auto embedder = std::make_shared<AiSidecarRuntimeImageEmbeddingClient>(runtime);
  auto service  = std::make_shared<SemanticGenerationService>(std::move(inputs), embedder);
  QPointer<SemanticGenerationController> self(this);
  auto                                   job = service->StartGeneration(
      pending_items_, options,
      [self](const SemanticGenerationProgress& progress) {
        if (!self) {
          return;
        }
        QMetaObject::invokeMethod(
            self,
            [self, progress]() {
              if (self) {
                self->UpdateProgress(progress);
              }
            },
            Qt::QueuedConnection);
      },
      [self](std::vector<SemanticGenerationItemResult> results) {
        if (!self) {
          return;
        }
        QMetaObject::invokeMethod(
            self,
            [self, results = std::move(results)]() mutable {
              if (self) {
                self->Finish(std::move(results));
              }
            },
            Qt::QueuedConnection);
      });

  job_                = std::move(job);
  // Register the run as a background task now if it wasn't already registered
  // before the sidecar boot (the no-boot path — runtime was already ready).
  if (background_task_id_.isEmpty()) {
    background_task_id_ = RegisterBackgroundTask();
  }
  // Observers see the running job together with its background task.
  emit StateChanged();
}

auto SemanticGenerationController::RuntimeOptionsForProfile(const ModelProfileSpec& profile) const
    -> AiSidecarRuntimeOptions {
  AiSidecarRuntimeOptions options;
  options.model_root =
      model_download_->ModelRootForProfile(QString::fromLatin1(profile.profile_id));
  options.model_id    = profile.model_id;
  options.revision    = profile.revision;
  options.hf_endpoint = model_download_->EffectiveModelEndpoint().toStdString();
  options.allow_download     = false;
  options.require_model_info = true;
  options.startup_timeout    = kAiSidecarRuntimeStartupTimeout;
  return options;
}

void SemanticGenerationController::UpdateProgress(const SemanticGenerationProgress& progress) {
  total_              = static_cast<int>(progress.total);
  embedded_           = static_cast<int>(progress.embedded);
  skipped_            = static_cast<int>(progress.skipped);
  failed_             = static_cast<int>(progress.failed);
  canceled_           = static_cast<int>(progress.canceled);
  const int completed = embedded_ + skipped_ + failed_ + canceled_;
  const int pct       = total_ > 0 ? (completed * 100) / total_ : 0;
  status_text_ =
      PL_TEXT("Generating semantic labels... %1/%2 complete", completed, std::max(total_, 1));
  status_->SetTaskState(status_text_, pct, true);
  // The album counts are read again when the job finishes; during the job the worker writes
  // every batch, and a count here would wait for those writes on the GUI thread.
  UpdateRemainingTimeEstimate(progress);
  if (!background_task_id_.isEmpty()) {
    background_tasks_->UpdateTask(background_task_id_, status_text_.Render(), QString(),
                                         pct);
  }
  emit StateChanged();
}

void SemanticGenerationController::Finish(std::vector<SemanticGenerationItemResult> results) {
  running_ = false;
  job_.reset();
  // The job ended its input service and embedding requests: the editor renders again.
  ResumeEditorGpu();
  pending_items_.clear();
  prompt_pending_ = false;

  int embedded    = 0;
  int skipped     = 0;
  int failed      = 0;
  int canceled    = 0;
  for (const auto& result : results) {
    switch (result.status) {
      case SemanticGenerationItemStatus::kEmbedded:
        ++embedded;
        break;
      case SemanticGenerationItemStatus::kSkipped:
        ++skipped;
        break;
      case SemanticGenerationItemStatus::kCanceled:
        ++canceled;
        break;
      case SemanticGenerationItemStatus::kError:
        ++failed;
        break;
      default:
        break;
    }
  }
  embedded_    = embedded;
  skipped_     = skipped;
  failed_      = failed;
  canceled_    = canceled;
  total_       = static_cast<int>(results.size());

  ResetRemainingTimeEstimate();
  const bool all_labeled = embedded == 0 && failed == 0 && canceled == 0 && skipped > 0;
  status_text_           = all_labeled
                               ? PL_TEXT("All images already have semantic labels.")
                               : PL_TEXT("Semantic generation complete: %1 generated, %2 skipped, %3 failed.",
                                         embedded, skipped, failed + canceled);
  status_->SetTaskState(status_text_, 100, false);
  status_->ScheduleIdleTaskStateReset(2200);
  RefreshAlbumSummary();
  library_->ReloadCurrentFolder();
  if (project_->handler().PersistCurrentProjectState()) {
    QString ignored_error;
    (void)project_->handler().PackageCurrentProjectFiles(&ignored_error);
  }
  const bool generation_failed = canceled == 0 && embedded == 0 && !all_labeled && failed > 0;
  if (generation_failed) {
    ReportRecord(
        MakeErrorRecord(ErrorCategory::SemanticLabelsFailed, status_text_.Render().toStdString()),
        background_task_id_.isEmpty() ? FunctionErrorDisplay::ServiceMessage
                                      : FunctionErrorDisplay::ReportingPath);
  }
  if (!background_task_id_.isEmpty()) {
    const BackgroundTaskState final_state =
        canceled > 0 ? BackgroundTaskState::Canceled
                     : (embedded > 0 || all_labeled ? BackgroundTaskState::Succeeded
                                                    : BackgroundTaskState::Failed);
    background_tasks_->FinishTask(background_task_id_, final_state, status_text_.Render());
    background_task_id_.clear();
  }
  sidecar_lease_.reset();
  emit StateChanged();
}

void SemanticGenerationController::ResetRemainingTimeEstimate() {
  rate_samples_.clear();
  remaining_seconds_ = -1;
}

void SemanticGenerationController::UpdateRemainingTimeEstimate(
    const SemanticGenerationProgress& progress) {
  // Work is an image that got an embedding or failed. Skipped images are no work, and the
  // estimate starts at the first finished image, after the sidecar start and the label
  // prototypes. The rate is the one of the last kRateWindow.
  constexpr auto kRateWindow    = std::chrono::seconds(60);
  constexpr auto kMinRateWindow = std::chrono::seconds(3);
  const size_t   done           = progress.embedded + progress.failed;
  const size_t   work_total     = progress.total > progress.skipped + progress.canceled
                                      ? progress.total - progress.skipped - progress.canceled
                                      : 0;
  const auto     now            = std::chrono::steady_clock::now();
  if (done == 0) {
    remaining_seconds_ = -1;
    return;
  }
  if (rate_samples_.empty() || rate_samples_.back().second != done) {
    rate_samples_.emplace_back(now, done);
  }
  while (rate_samples_.size() > 2 && now - rate_samples_[1].first >= kRateWindow) {
    rate_samples_.pop_front();
  }
  const auto& oldest = rate_samples_.front();
  const auto  span   = std::chrono::duration<double>(now - oldest.first);
  if (span < kMinRateWindow || done <= oldest.second) {
    return;
  }
  const double rate      = static_cast<double>(done - oldest.second) / span.count();
  const size_t remaining = work_total > done ? work_total - done : 0;
  remaining_seconds_ =
      static_cast<int>(std::min(std::ceil(static_cast<double>(remaining) / rate),
                                static_cast<double>(std::numeric_limits<int>::max())));
}

void SemanticGenerationController::EndStart(i18n::LocalizedText status, bool canceled,
                                            std::optional<ErrorCategory> fallback) {
  running_        = false;
  start_canceled_ = false;
  pending_items_.clear();
  sidecar_lease_.reset();
  ResumeEditorGpu();
  status_text_ = std::move(status);
  if (fallback.has_value()) {
    // The task entry shows the failure of a registered task; an earlier failure has no entry
    // and goes to the error notice (#1304).
    ReportRecord(ErrorRecordFromMessageOr(status_text_.Render().toStdString(), *fallback),
                 background_task_id_.isEmpty() ? FunctionErrorDisplay::ServiceMessage
                                               : FunctionErrorDisplay::ReportingPath);
  }
  if (!background_task_id_.isEmpty()) {
    background_tasks_->FinishTask(
        background_task_id_, canceled ? BackgroundTaskState::Canceled : BackgroundTaskState::Failed,
        status_text_.Render());
    background_task_id_.clear();
  }
  status_->SetTaskState(status_text_, 0, false);
  RefreshAlbumSummary();
  emit StateChanged();
}

void SemanticGenerationController::ReportRecord(const ErrorRecord&   record,
                                                FunctionErrorDisplay display) {
  if (error_records_ != nullptr) {
    error_records_->Report(record, display);
  }
}

void SemanticGenerationController::ResumeEditorGpu() {
  if (std::exchange(editor_gpu_released_, false) && editor_gpu_release_.resume) {
    editor_gpu_release_.resume();
  }
}

void SemanticGenerationController::ClearPrompt() {
  pending_items_.clear();
  prompt_pending_ = false;
  ResetCounters();
}

void SemanticGenerationController::ResetCounters() {
  total_    = 0;
  embedded_ = 0;
  skipped_  = 0;
  failed_   = 0;
  canceled_ = 0;
}

auto SemanticGenerationController::BuildAffectedTargets() const -> QVariantList {
  QVariantList out;
  for (const auto& it : pending_items_) {
    QVariantMap m;
    m.insert(QStringLiteral("elementId"), static_cast<uint>(it.element_id));
    m.insert(QStringLiteral("imageId"), static_cast<uint>(it.image_id));
    out.append(m);
  }
  return out;
}

auto SemanticGenerationController::RegisterBackgroundTask() -> QString {
  BackgroundTaskSnapshot snapshot;
  snapshot.kind_             = BackgroundTaskKind::SemanticGeneration;
  snapshot.state_            = BackgroundTaskState::Running;
  snapshot.title_            = status_text_.Render();
  snapshot.progress_percent_ = 0;
  snapshot.cancelable_       = true;
  snapshot.shutdown_policy_  = BackgroundTaskShutdownPolicy::CancelAndWait;
  snapshot.affected_targets_ = BuildAffectedTargets();
  // Phase 2: generation holds the model + download settings stable (don't
  // delete/swap the model files it is using) and blocks a second run. All three
  // are global locks (element_id_ == 0).
  snapshot.locks_.push_back(InteractionLock{
      InteractionCapability::ChangeSemanticModel, 0,
      PL_TEXT("Semantic generation is running; change the model after it finishes.").Render()});
  snapshot.locks_.push_back(
      InteractionLock{InteractionCapability::RunSemanticGeneration, 0,
                      PL_TEXT("Semantic generation is already running.").Render()});
  snapshot.locks_.push_back(InteractionLock{
      InteractionCapability::ChangeModelDownloadSettings, 0,
      PL_TEXT("Semantic generation is running; don't change model files now.").Render()});
  QPointer<SemanticGenerationController> self(this);
  return background_tasks_->RegisterTask(snapshot, [self]() {
    if (self) {
      self->CancelGeneration();
    }
  });
}

auto SemanticGenerationController::RegisterActivationTask(const QString& profileId) -> QString {
  BackgroundTaskSnapshot snapshot;
  snapshot.kind_             = BackgroundTaskKind::ModelActivation;
  snapshot.state_            = BackgroundTaskState::Running;
  snapshot.title_            = PL_TEXT("Activating model and preparing labels...").Render();
  snapshot.progress_percent_ = -1;     // indeterminate — activation has no progress ticks
  snapshot.cancelable_       = false;  // no cancel path; Phase 5 owns the shutdown wait
  snapshot.shutdown_policy_  = BackgroundTaskShutdownPolicy::WaitForFinish;
  snapshot.affected_targets_ = QVariantList{profileId};
  snapshot.locks_.push_back(InteractionLock{
      InteractionCapability::ChangeSemanticModel, 0,
      PL_TEXT("A model activation is running; change the model after it finishes.").Render()});
  snapshot.locks_.push_back(InteractionLock{
      InteractionCapability::RunSemanticGeneration, 0,
      PL_TEXT("A model activation is running; wait for it to finish before generating labels.")
          .Render()});
  snapshot.locks_.push_back(InteractionLock{
      InteractionCapability::ChangeModelDownloadSettings, 0,
      PL_TEXT("A model activation is running; don't change model files now.").Render()});
  // Non-cancelable: no cancel callback. The activation finish callback
  // (hopped back to the UI thread) calls FinishTask on this id.
  return background_tasks_->RegisterTask(snapshot);
}

auto CurrentUiSemanticLabelLanguage() -> SemanticLabelLanguage {
  QString code =
      QSettings{}.value(QStringLiteral("ui/language"), QStringLiteral("system")).toString();
  if (code.compare(QStringLiteral("system"), Qt::CaseInsensitive) == 0) {
    code = QLocale::system().bcp47Name();
  }
  return code.startsWith(QStringLiteral("zh"), Qt::CaseInsensitive)
             ? SemanticLabelLanguage::kChinese
             : SemanticLabelLanguage::kEnglish;
}

auto ReadSemanticLabelDisplayText(Storage& storage, sl_element_id_t file_id,
                                  const std::string& model_key, SemanticLabelLanguage language)
    -> QString {
  if (model_key.empty()) {
    return {};
  }
  std::string error;
  const auto  label =
      storage.GetSemanticLabelStore().GetImageLabelForFile(file_id, model_key, &error);
  if (!label.has_value()) {
    return {};
  }
  return FormatSemanticLabelDisplayText(label->label_, label->top_scores_json_, language);
}

auto FormatSemanticLabelDisplayText(const std::string& label, const std::string& top_scores_json,
                                    SemanticLabelLanguage language) -> QString {
  const auto display_label = [&](const std::string& value) {
    return QString::fromUtf8(::alcedo::SemanticLabelDisplayText(value, language).c_str());
  };
  // top_scores_json is already elbow-truncated at assignment time, so it holds exactly
  // the tags worth showing for this image (a single entry when top-1 dominates, several
  // when the score distribution supports them). Display them as-is rather than
  // re-filtering against a fixed margin here.
  const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(top_scores_json));
  if (!doc.isArray()) {
    return display_label(label);
  }
  const auto  array = doc.array();
  QStringList labels;
  for (const auto& value : array) {
    const auto object = value.toObject();
    const auto name   = object.value(QStringLiteral("label")).toString();
    if (name.isEmpty()) {
      continue;
    }
    labels.push_back(display_label(name.toStdString()));
    if (labels.size() >= static_cast<qsizetype>(kMaxSemanticImageLabelCount)) {
      break;
    }
  }
  return labels.isEmpty() ? display_label(label) : labels.join(QStringLiteral(", "));
}

}  // namespace alcedo::ui

#undef PL_TEXT
