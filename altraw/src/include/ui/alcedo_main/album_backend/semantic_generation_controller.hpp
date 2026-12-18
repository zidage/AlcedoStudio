//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantList>
#include <chrono>
#include <cstddef>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/model_asset_catalog.hpp"
#include "app/semantic_generation_service.hpp"
#include "sleeve/storage.hpp"
#include "storage/store/semantic/semantic_label_config.hpp"
#include "ui/alcedo_main/album_backend/editor_gpu_resource_release.hpp"
#include "ui/alcedo_main/album_backend/error_record_service.hpp"
#include "ui/alcedo_main/i18n.hpp"

namespace altraw::ui {

class BackgroundTaskController;
class LibraryModule;
class ModelDownloadController;
class NikonHeRecoveryController;
class ProjectModule;
class IUiStatusSink;

// Drives semantic (AI content) label generation and model activation. Owns the
// generation pipeline state (progress, prompt, album summary) and the
// active-model surface. Model download / install / settings live in
// ModelDownloadController; this controller reads the install state to activate an
// installed model for the open project (activation per project, AI Models plan A3).
class SemanticGenerationController final : public QObject {
  Q_OBJECT
  Q_PROPERTY(bool promptVisible READ PromptVisible NOTIFY StateChanged)
  Q_PROPERTY(bool running READ Running NOTIFY StateChanged)
  Q_PROPERTY(int pendingCount READ PendingCount NOTIFY StateChanged)
  Q_PROPERTY(int total READ Total NOTIFY StateChanged)
  Q_PROPERTY(int embedded READ Embedded NOTIFY StateChanged)
  Q_PROPERTY(int skipped READ Skipped NOTIFY StateChanged)
  Q_PROPERTY(int failed READ Failed NOTIFY StateChanged)
  Q_PROPERTY(int canceled READ Canceled NOTIFY StateChanged)
  Q_PROPERTY(QString statusText READ StatusText NOTIFY StateChanged)
  Q_PROPERTY(int remainingSeconds READ RemainingSeconds NOTIFY StateChanged)
  Q_PROPERTY(int albumTotalCount READ AlbumTotalCount NOTIFY StateChanged)
  Q_PROPERTY(int albumLabeledCount READ AlbumLabeledCount NOTIFY StateChanged)
  Q_PROPERTY(int albumUnlabeledCount READ AlbumUnlabeledCount NOTIFY StateChanged)
  Q_PROPERTY(QString albumSummaryText READ AlbumSummaryText NOTIFY StateChanged)
  Q_PROPERTY(QString importPreference READ ImportPreference NOTIFY StateChanged)
  Q_PROPERTY(QString activeModelProfileId READ ActiveModelProfileId NOTIFY StateChanged)
  Q_PROPERTY(QString activeModelDisplayName READ ActiveModelDisplayName NOTIFY StateChanged)
  Q_PROPERTY(QString activeModelKey READ ActiveModelKeyQString NOTIFY StateChanged)
  Q_PROPERTY(bool modelActivationRunning READ ModelActivationRunning NOTIFY StateChanged)
  /// Profile that activateModel() is activating; empty when no activation runs.
  Q_PROPERTY(QString activatingModelProfileId READ ActivatingModelProfileId NOTIFY StateChanged)
  /// "Keep AI model loaded" in seconds: 0, 60, 300, 900, or -1 (while the project is open).
  Q_PROPERTY(int sidecarIdleStopSeconds READ SidecarIdleStopSeconds WRITE SetSidecarIdleStopSeconds
                 NOTIFY StateChanged)

 public:
  SemanticGenerationController(ProjectModule* project, LibraryModule* library,
                               ModelDownloadController* model_download,
                               BackgroundTaskController* background_tasks, IUiStatusSink* status,
                               QObject* parent = nullptr);

  void BindCollaborators(NikonHeRecoveryController* nikon);
  /// The service that receives the error records of the generation and the activation (#1304).
  void SetErrorRecordService(ErrorRecordService* records) { error_records_ = records; }
  /// Editor GPU release of the semantic generation holder. A generation calls `release` after its
  /// checks and before the sidecar boot and the job, continues from the release completion, and
  /// calls `resume` once when it ends: finished, cancelled, failed to start, or release failed.
  void SetEditorGpuResourceRelease(EditorGpuResourceReleaseHooks hooks);

  bool               PromptVisible() const;
  bool               Running() const { return running_; }
  int                PendingCount() const { return static_cast<int>(pending_items_.size()); }
  int                Total() const { return total_; }
  int                Embedded() const { return embedded_; }
  int                Skipped() const { return skipped_; }
  int                Failed() const { return failed_; }
  int                Canceled() const { return canceled_; }
  QString            StatusText() const { return status_text_.Render(); }
  int                AlbumTotalCount() const { return album_total_count_; }
  int                AlbumLabeledCount() const { return album_labeled_count_; }
  int                AlbumUnlabeledCount() const { return album_unlabeled_count_; }
  QString            AlbumSummaryText() const { return album_summary_text_.Render(); }
  QString            ImportPreference() const;
  QString            ActiveModelProfileId() const;
  QString            ActiveModelDisplayName() const;
  QString            ActiveModelKeyQString() const;
  /// Background task of the running generation; empty before it is registered and after the
  /// generation finished.
  QString            BackgroundTaskId() const { return background_task_id_; }
  /// Estimated seconds until the running generation finishes, or -1 while no estimate exists.
  int                RemainingSeconds() const { return remaining_seconds_; }
  bool               ModelActivationRunning() const { return model_activation_running_; }
  QString            ActivatingModelProfileId() const { return activating_profile_id_; }
  int                SidecarIdleStopSeconds() const;
  /// Writes the setting and applies it at once to the sidecar process of the open project
  /// (ProjectService::SetAiSidecarIdleStopSeconds). The text encoder idle time follows at the
  /// next sidecar start.
  void               SetSidecarIdleStopSeconds(int seconds);

  Q_INVOKABLE void   StartPendingGeneration(bool forceRegenerate = false);
  Q_INVOKABLE void   SkipPendingGeneration(bool rememberChoice = false);
  Q_INVOKABLE void   SetImportPreference(const QString& preference);
  /// Activates the installed model @p profileId for the open project: registers it, computes
  /// the label prototypes when they are not cached (sidecar), and sets the project's active
  /// model key. Returns false, with the reason in the error of the model's row in
  /// ModelDownloadController, without an open project, for a model that is not installed or
  /// already active, and while generation or another activation runs.
  bool               ActivateModel(const QString& profileId);
  Q_INVOKABLE bool   activateModel(const QString& profileId) { return ActivateModel(profileId); }
  Q_INVOKABLE void   CancelGeneration();
  Q_INVOKABLE void   RefreshAlbumSummary();
  Q_INVOKABLE void   StartAlbumGeneration(bool forceRegenerate = false);

  void               QueuePrompt(std::vector<SemanticGenerationItem> items);
  void               ResumeQueuedWorkflow();

  [[nodiscard]] auto ActiveModelKey() const -> std::string;
  [[nodiscard]] auto RuntimeOptionsForCurrentSidecarSnapshot(bool requireModelInfo) const
      -> AiSidecarRuntimeOptions;
  [[nodiscard]] auto LabelDisplayText(sl_element_id_t elementId) const -> QString;
  // Full post-open / post-purge refresh: fresh on-disk install state, album
  // counts, and an unconditional
  // StateChanged so live DB bindings (activeModelName/activeModelKey) refresh
  // even when the counts are unchanged. Called on project open and after a
  // save-time purge.
  void               RefreshSemanticState();

 signals:
  void StateChanged();

 private:
  [[nodiscard]] auto StoredModelKey() const -> std::string;
  // A project is "fresh" w.r.t. the semantic feature when no model has ever
  // been registered in its DB (no SemanticModel rows). That also implies no
  // active model and no embeddings, since both require a registered model.
  [[nodiscard]] bool IsFreshProject() const;
  void StartGenerationForItems(std::vector<SemanticGenerationItem> items, bool forceRegenerate);
  void ContinueGenerationForItems(bool forceRegenerate);
  // The part of the start after the editor released its GPU resources: the sidecar boot, the
  // model registration, and the job. @p released is false with @p error when the release failed.
  void ContinueAfterEditorGpuRelease(bool forceRegenerate, bool released, const std::string& error);
  // Ends a start that did not reach the job with @p status: no running generation, no pending
  // items, no sidecar lease, the background task (when registered) finished as Canceled when
  // @p canceled and as Failed otherwise, and the editor GPU resumed.
  /// Ends a start that did not run. @p fallback: the category of the record of a failure
  /// (ErrorRecordFromMessageOr of @p status, #1304); none for a cancel or a precondition.
  void EndStart(i18n::LocalizedText status, bool canceled,
                std::optional<ErrorCategory> fallback = std::nullopt);
  void ReportRecord(const ErrorRecord& record, FunctionErrorDisplay display);
  // Calls the `resume` hook once when this generation holds the editor GPU release.
  void ResumeEditorGpu();
  void UpdateProgress(const SemanticGenerationProgress& progress);
  // The time estimate of the running job, from the rate of finished images in the last minute.
  void UpdateRemainingTimeEstimate(const SemanticGenerationProgress& progress);
  void ResetRemainingTimeEstimate();
  void Finish(std::vector<SemanticGenerationItemResult> results);
  void ClearPrompt();
  void ResetCounters();
  // Build the `affectedTargets` list ({elementId,imageId} maps) for the task
  // snapshot from the in-flight `pending_items_` set.
  auto BuildAffectedTargets() const -> QVariantList;
  // Register this run as a background task (Phase 1 mirroring) and return the
  // assigned task id. No-op (returns empty) when no registry is reachable.
  auto RegisterBackgroundTask() -> QString;
  // Phase 2: register the model-activation run as a background task (non-
  // cancelable — activation runs on a detached thread with no cancel path; Phase
  // 5 owns the shutdown wait) and return its id. No-op (returns empty) when no
  // registry is reachable. Publishes locks for sidecar snapshot settings so the
  // policy blocks model/provider/download changes during activation.
  auto RegisterActivationTask(const QString& profileId) -> QString;
  // Fails an activation request of @p profileId: the reason goes to the model's row.
  bool RejectActivation(const QString& profileId, const i18n::LocalizedText& reason);
  // After the files of @p profileId are removed: when it is the open project's active model,
  // the project has no active model afterwards (its rows stay until the save purge).
  void OnModelRemoved(const QString& profileId);
  // Sidecar options for an installed catalog profile.
  [[nodiscard]] auto RuntimeOptionsForProfile(const ModelProfileSpec& profile) const
      -> AiSidecarRuntimeOptions;

  ProjectModule*                            project_          = nullptr;
  LibraryModule*                            library_          = nullptr;
  ModelDownloadController*                  model_download_   = nullptr;
  BackgroundTaskController*                 background_tasks_ = nullptr;
  IUiStatusSink*                            status_           = nullptr;
  QPointer<ErrorRecordService>              error_records_;
  NikonHeRecoveryController*                nikon_            = nullptr;
  EditorGpuResourceReleaseHooks             editor_gpu_release_{};
  // True from the `release` call of a generation until its `resume` call.
  bool                                      editor_gpu_released_ = false;
  std::vector<SemanticGenerationItem>    pending_items_{};
  std::shared_ptr<SemanticGenerationJob> job_{};
  std::shared_ptr<void>                  sidecar_lease_{};
  // Phase 1 background-task mirroring id; empty when no task is registered.
  QString                                background_task_id_;
  // Phase 2: the model-activation background-task id (separate from the
  // generation task id so the two task lifecycles never collide). Empty when no
  // activation task is registered.
  QString                                model_activation_task_id_;
  QString                                activating_profile_id_;
  i18n::LocalizedText                    status_text_{};
  i18n::LocalizedText                    album_summary_text_{};
  std::string                            model_key_{};
  bool                                   model_activation_running_ = false;
  bool                                   prompt_pending_           = false;
  bool                                   running_                  = false;
  // True when the user pressed Cancel before job_ exists: while the editor GPU release or the
  // interactive sidecar boot runs. The start reads it after the release and after a failed
  // boot to finish the background task as Canceled instead of Failed.
  bool                                   start_canceled_           = false;
  int                                    total_                    = 0;
  int                                    embedded_                 = 0;
  int                                    skipped_                  = 0;
  int                                    failed_                   = 0;
  int                                    canceled_                 = 0;
  int                                    album_total_count_        = 0;
  int                                    album_labeled_count_      = 0;
  int                                    album_unlabeled_count_    = 0;
  int                                       remaining_seconds_        = -1;
  // (time, finished images) at progress updates of the last minute, oldest first.
  std::deque<std::pair<std::chrono::steady_clock::time_point, size_t>> rate_samples_;
};

/// Semantic label display language of the current UI language setting.
auto CurrentUiSemanticLabelLanguage() -> SemanticLabelLanguage;

/// Display text of one stored image label: the labels of @p top_scores_json (the stored top
/// scores) joined by ", ", or the display text of @p label when that list names none. No storage
/// read: the library query worker formats the labels that its page read returns.
auto FormatSemanticLabelDisplayText(const std::string& label, const std::string& top_scores_json,
                                    SemanticLabelLanguage language) -> QString;

/// FormatSemanticLabelDisplayText of the label stored for @p file_id under @p model_key; empty when
/// there is no label. Reads only @p storage.
auto ReadSemanticLabelDisplayText(Storage& storage, sl_element_id_t file_id,
                                  const std::string& model_key, SemanticLabelLanguage language)
    -> QString;

}  // namespace altraw::ui
