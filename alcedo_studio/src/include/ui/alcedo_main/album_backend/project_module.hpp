//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "app/semantic_generation_service.hpp"
#include "edit/pipeline/pipeline_accelerator.hpp"
#include "edit/runtime/lut_resource_resolver.hpp"
#include "ui/alcedo_main/album_backend/error_record_service.hpp"
#include "ui/alcedo_main/album_backend/project_handler.hpp"
#include "ui/alcedo_main/album_backend/ui_status_sink.hpp"
#include "ui/alcedo_main/i18n.hpp"

namespace alcedo::ui {

/// Narrow lifecycle callbacks used by ProjectModule and ProjectHandler. These
/// are behavior seams, not a service bag: project code can ask the composition
/// root to perform one lifecycle operation without acquiring sibling modules.
struct ProjectLifecycleHooks {
  std::function<QString()>            project_switch_block_reason;
  std::function<void()>               finalize_editor_session;
  /// True while the editor session has an image or runs a close or a persist.
  std::function<bool()>               editor_session_busy;
  std::function<void()>               clear_project_ui_state;
  std::function<void()>               project_opened;
  std::function<bool(const QString&)> should_keep_semantic_model_data;
  std::function<void()>               refresh_semantic_state;
  std::function<bool()>               export_inflight;
  std::function<void()>               refresh_translations;
  /// Stop the scans of the mounted folders before the services of the project close; the call
  /// waits for the worker of the running scan (MountScanCoordinator::Stop).
  std::function<void()>               stop_mount_scans;
  /// Request the stop of the scans of the mounted folders without a wait
  /// (MountScanCoordinator::BeginStop). The result is ready when the worker of the running scan
  /// has ended; it is invalid when no worker runs.
  std::function<std::shared_future<void>()> begin_stop_mount_scans;
  /// Start the scans again when a close of the project failed.
  std::function<void()>               resume_mount_scans;
};

/// Project lifecycle module: open/create/save, accelerator preference, recent
/// projects, and the legacy task status surface. Implements IUiStatusSink so
/// other modules report status without depending on the host.
class ProjectModule final : public QObject, public IUiStatusSink {
  Q_OBJECT
  Q_PROPERTY(bool serviceReady READ ServiceReady NOTIFY ServiceStateChanged)
  Q_PROPERTY(QString serviceMessage READ ServiceMessage NOTIFY ServiceStateChanged)
  Q_PROPERTY(QVariantList recentProjects READ RecentProjects NOTIFY RecentProjectsChanged)
  Q_PROPERTY(QVariantList acceleratorOptions READ AcceleratorOptions NOTIFY AcceleratorStateChanged)
  Q_PROPERTY(QString acceleratorBackend READ AcceleratorBackend NOTIFY AcceleratorStateChanged)
  // True when every start uses Vulkan and acceleratorBackend is its fallback backend (#1284).
  Q_PROPERTY(bool acceleratorChoiceIsFallback READ AcceleratorChoiceIsFallback NOTIFY
                 AcceleratorStateChanged)
  Q_PROPERTY(
      QString acceleratorBackendInUse READ AcceleratorBackendInUse NOTIFY AcceleratorStateChanged)
  Q_PROPERTY(QString acceleratorWarning READ AcceleratorWarning NOTIFY AcceleratorStateChanged)
  Q_PROPERTY(
      bool acceleratorPreparing READ AcceleratorPreparing NOTIFY AcceleratorPreparationStateChanged)
  Q_PROPERTY(QString acceleratorPreparationStatus READ AcceleratorPreparationStatus NOTIFY
                 AcceleratorPreparationStateChanged)
  Q_PROPERTY(bool projectLoading READ ProjectLoading NOTIFY ProjectLoadStateChanged)
  Q_PROPERTY(
      QString projectLoadingMessage READ ProjectLoadingMessage NOTIFY ProjectLoadStateChanged)
  Q_PROPERTY(bool projectEntered READ ProjectEntered NOTIFY ProjectEnteredChanged)
  Q_PROPERTY(
      QString projectLoadEntryMode READ ProjectLoadEntryMode NOTIFY ProjectLoadStateChanged)
  Q_PROPERTY(QString welcomeProjectPath READ WelcomeProjectPath NOTIFY WelcomeProjectChanged)
  Q_PROPERTY(QVariantMap projectOverview READ ProjectOverview NOTIFY WelcomeProjectChanged)
  /// The error record of the last failed preview load (`project_file_unreadable`, or the
  /// category of a known text; ErrorRecordVariant, #1304); empty without one.
  Q_PROPERTY(QVariantMap previewError READ PreviewError NOTIFY WelcomeProjectChanged)
  Q_PROPERTY(QString taskStatus READ TaskStatus NOTIFY TaskStateChanged)
  Q_PROPERTY(int taskProgress READ TaskProgress NOTIFY TaskStateChanged)
  Q_PROPERTY(bool taskCancelVisible READ TaskCancelVisible NOTIFY TaskStateChanged)

 public:
  explicit ProjectModule(QObject* parent = nullptr);
  ~ProjectModule() override;

  void               SetLifecycleHooks(ProjectLifecycleHooks hooks);

  // ── Core accessors ─────────────────────────────────────────────────────
  [[nodiscard]] auto handler() -> ProjectHandler& { return handler_; }
  [[nodiscard]] auto handler() const -> const ProjectHandler& { return handler_; }
  [[nodiscard]] auto accelerator_preference() const -> AcceleratorBackendPreference {
    return accelerator_preference_;
  }
  void         SetRuntimeAcceleratorPreference(AcceleratorBackendPreference preference);
  /// The backend of the export and thumbnail renders of projects opened later, when it is not
  /// @ref accelerator_preference: Vulkan from the headless option `--batch-backend vulkan`
  /// (#1036, phase VK17). Empty otherwise.
  [[nodiscard]] auto batch_accelerator_preference() const
      -> std::optional<AcceleratorBackendPreference> {
    return batch_accelerator_preference_;
  }
  void SetRuntimeBatchAcceleratorPreference(std::optional<AcceleratorBackendPreference> preference) {
    batch_accelerator_preference_ = preference;
  }
  /// The receiver of the error record of a failed accelerator preparation (#1299).
  void         SetErrorRecordService(ErrorRecordService* records) { error_records_ = records; }
  /// LUT resolver (the application LUT library) that projects opened later pass to their
  /// render executors. Set once by the application module host before any project opens.
  void         SetLutResources(std::shared_ptr<const LutResourceResolver> resources) {
    lut_resources_ = std::move(resources);
  }
  [[nodiscard]] auto lut_resources() const -> const std::shared_ptr<const LutResourceResolver>& {
    return lut_resources_;
  }
  // ── Q_PROPERTY getters ─────────────────────────────────────────────────
  bool         ServiceReady() const { return service_ready_; }
  QString      ServiceMessage() const { return service_message_text_.Render(); }
  QVariantList RecentProjects() const { return recent_projects_; }
  QVariantList AcceleratorOptions() const { return accelerator_options_; }
  QString      AcceleratorBackend() const { return accelerator_backend_key_; }
  bool         AcceleratorChoiceIsFallback() const { return accelerator_choice_is_fallback_; }
  /// The display label of the backend of this process (@ref accelerator_preference).
  QString      AcceleratorBackendInUse() const;
  QString      AcceleratorWarning() const {
    return IsAcceleratorWarningAcknowledged() ? QString{} : accelerator_warning_text_.Render();
  }
  bool    AcceleratorPreparing() const { return accelerator_preparing_; }
  QString AcceleratorPreparationStatus() const {
    return accelerator_preparation_status_text_.Render();
  }
  bool    ProjectLoading() const { return handler_.project_loading(); }
  QString ProjectLoadingMessage() const { return handler_.project_loading_message(); }
  bool    ProjectEntered() const { return handler_.project_entered(); }
  /// `"preview"` or `"enter"` for the running load; empty when no load runs.
  QString ProjectLoadEntryMode() const;
  /// Normalized path of the project that the welcome surface describes.
  QString WelcomeProjectPath() const { return welcome_project_path_; }
  /// `{photoCount, editedPhotoCount, earliestCaptureDate, latestCaptureDate}` of the loaded
  /// project; an empty map when no project is loaded. A date is an invalid QDate when no file
  /// has a capture date.
  QVariantMap ProjectOverview() const;
  /// Error text of the last failed preview load; cleared by the next PreviewProject.
  QString PreviewErrorMessage() const { return preview_error_message_; }
  QVariantMap PreviewError() const;
  QString TaskStatus() const { return task_status_text_.Render(); }
  int     TaskProgress() const { return task_progress_; }
  bool    TaskCancelVisible() const { return task_cancel_visible_; }

  // ── IUiStatusSink ──────────────────────────────────────────────────────
  void    SetServiceMessage(const i18n::LocalizedText& message) override;
  void SetTaskState(const i18n::LocalizedText& status, int progress, bool cancelVisible) override;
  void ScheduleIdleTaskStateReset(int delayMs) override;

  void SetServiceState(bool ready, const i18n::LocalizedText& message);
  void SetServiceMessageForCurrentProject(const i18n::LocalizedText& message);

  // ── Project lifecycle Q_INVOKABLE ──────────────────────────────────────
  Q_INVOKABLE bool   PromptAndLoadProject();
  Q_INVOKABLE bool   PromptAndCreateProject();
  Q_INVOKABLE bool   SetAcceleratorBackend(const QString& backendKey);
  Q_INVOKABLE void   StartAcceleratorPreparation();
  Q_INVOKABLE void   AcknowledgeAcceleratorWarning();
  Q_INVOKABLE bool   LoadProject(const QString& metaFileUrlOrPath);
  /// After explicit confirmation, replace the loaded workspace with its on-disk package.
  /// Refuses if @p confirmedPath is no longer the current package or the editor is busy.
  /// A failed load keeps the current workspace. UI thread only.
  bool               ReopenProjectFromDisk(const QString& confirmedPath);
  Q_INVOKABLE bool   CreateProjectInFolder(const QString& folderUrlOrPath);
  Q_INVOKABLE bool   CreateProjectInFolderNamed(const QString& folderUrlOrPath,
                                                const QString& projectName);
  Q_INVOKABLE bool   SaveProject();
  /// Loads the project at @p projectUrlOrPath in preview mode for the welcome surface.
  /// Returns false and changes nothing when a load runs or a project switch is blocked. When
  /// the project is already loaded and not entered, only sets the welcome project path.
  /// A pre-check failure or a load failure removes the recent entry and sets
  /// previewError; the loaded project stays loaded.
  Q_INVOKABLE bool   PreviewProject(const QString& projectUrlOrPath);
  /// Enters the previewed project (ProjectHandler::RequestEnterLoadedProject).
  Q_INVOKABLE bool   EnterLoadedProject();
  /// The reason why the loaded project cannot close now: a load runs, no project is loaded, or
  /// an import or an export runs. Empty when the project can close. The editor session rule of
  /// CloseProject is not part of it.
  [[nodiscard]] auto ProjectCloseBlockReason() const -> QString;
  /// Closes the loaded project. With @p persist, saves and packs it first
  /// (ProjectHandler::PersistProjectForClose); without it, the changes since the last save are
  /// discarded. Returns false, sets the service message, and keeps the project open when
  /// ProjectCloseBlockReason is not empty, the editor session still has an image or runs a
  /// close or a persist, or the save fails. On success no project is loaded, and ProjectChanged
  /// and ProjectEnteredChanged are emitted.
  bool               CloseProject(bool persist);

  // ── Internals used by ProjectHandler / host ────────────────────────────
  void               InitializeAcceleratorSettings();
  void               RefreshTranslations();
  void               LoadRecentProjectsFromSettings();
  void               RegisterRecentProject(const std::filesystem::path& projectPath);
  void               RemoveRecentProject(const std::filesystem::path& projectPath);
  void               NotifyProjectLoadStateChanged();
  /// Publishes projectEntered, the overview, and the welcome project state after a change.
  void               NotifyProjectEntryStateChanged();
  /// Applies the preview failure rules: removes the recent entry of @p projectPath and shows
  /// @p errorMessage for it on the welcome surface.
  void               HandlePreviewLoadFailed(const std::filesystem::path& projectPath,
                                             const QString&               errorMessage);
  void               HandleProjectOpened();
  void               ClearProjectUiState();
  [[nodiscard]] auto ProjectSwitchBlockReason() const -> QString;
  void               FinalizeEditorSession();
  /// Calls ProjectLifecycleHooks::stop_mount_scans.
  void               StopMountScans();
  /// Calls ProjectLifecycleHooks::begin_stop_mount_scans. An invalid future when the hook is
  /// empty.
  auto               BeginStopMountScans() -> std::shared_future<void>;
  /// Calls ProjectLifecycleHooks::resume_mount_scans.
  void               ResumeMountScans();
  [[nodiscard]] bool ShouldKeepSemanticModelData(const QString& profileId) const;

 signals:
  void ServiceStateChanged();
  void projectReopenFailed(const QString& message);
  void RecentProjectsChanged();
  void AcceleratorStateChanged();
  void AcceleratorPreparationStateChanged();
  void TaskStateChanged();
  void ProjectChanged();
  void projectChanged();
  void ProjectLoadStateChanged();
  void ProjectEnteredChanged();
  void WelcomeProjectChanged();

 private:
  void           StartOpenClPreparationIfNeeded();
  void           SetAcceleratorPreparationState(bool preparing, const i18n::LocalizedText& status);
  void           RebuildAcceleratorOptions();
  bool           IsAcceleratorWarningAcknowledged() const;
  void           PersistAcceleratorWarningAcknowledgement() const;
  void           PersistRecentProjects() const;
  // Checks that @p projectPath is a supported packed project and starts its load. Returns
  // false on failure. A pre-check failure writes its reason to @p error and sets
  // @p fileRejected when the file itself is the cause. A refusal by ProjectHandler leaves
  // @p error empty; the handler already set the service message.
  bool StartPackedProjectLoad(const std::filesystem::path& projectPath, ProjectEntryMode entryMode,
                              i18n::LocalizedText* error, bool* fileRejected,
                              bool persistPrevious = true);

  ProjectHandler handler_;

  ProjectLifecycleHooks        lifecycle_hooks_{};

  i18n::LocalizedText          service_message_text_{};
  QPointer<ErrorRecordService> error_records_;
  /// Reports the record of the preview error to the service (#1304).
  void                         ReportPreviewError();
  bool                         service_ready_ = false;
  QVariantList                 recent_projects_{};
  QString                      welcome_project_path_{};
  QString                      preview_error_message_{};
  // Set in the constructor (InitializeAcceleratorSettings) and by the start
  // (SetRuntimeAcceleratorPreference).
  AcceleratorBackendPreference accelerator_preference_ = AcceleratorBackendPreference::CPU;
  std::optional<AcceleratorBackendPreference> batch_accelerator_preference_;
  std::shared_ptr<const LutResourceResolver> lut_resources_;
  QString                      accelerator_backend_key_{};
  QString                      accelerator_warning_id_{};
  QVariantList                 accelerator_options_{};
  i18n::LocalizedText          accelerator_warning_text_{};
  i18n::LocalizedText          accelerator_preparation_status_text_{};
  bool                         accelerator_preparing_       = false;
  bool                         accelerator_prepare_started_ = false;
  bool                         cuda_backend_available_      = false;
  bool                         opencl_backend_available_    = false;
  bool                         vulkan_backend_available_    = false;
  bool                         metal_backend_available_     = false;
  // Windows with Vulkan (#1284): the list holds the fallback backends of the Vulkan start.
  bool                                        accelerator_choice_is_fallback_ = false;
  i18n::LocalizedText          task_status_text_{};
  int                          task_progress_       = 0;
  bool                         task_cancel_visible_ = false;
  // Join kernel preparation before this module and the process OpenCL library
  // are destroyed. Closing the window can occur while clBuildProgram is active.
  std::thread opencl_preparation_thread_;
};

}  // namespace alcedo::ui
