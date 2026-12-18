//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/semantic_generation_service.hpp"
#include "edit/pipeline/pipeline_accelerator.hpp"
#include "edit/runtime/lut_resource_resolver.hpp"
#include "ui/alcedo_main/album_backend/error_record_service.hpp"
#include "ui/alcedo_main/album_backend/project_handler.hpp"
#include "ui/alcedo_main/album_backend/ui_status_sink.hpp"
#include "ui/alcedo_main/i18n.hpp"

namespace altraw::ui {

/// Narrow lifecycle callbacks used by ProjectModule and ProjectHandler. These
/// are behavior seams, not a service bag: project code can ask the composition
/// root to perform one lifecycle operation without acquiring sibling modules.
struct ProjectLifecycleHooks {
  std::function<QString()>            project_switch_block_reason;
  std::function<void()>               finalize_editor_session;
  /// True until a stack command and its save completion have reached the GUI thread.
  std::function<bool()>               stack_command_busy;
  /// True while the editor session has an image or runs a close or a persist.
  std::function<bool()>               editor_session_busy;
  /// True only while the editor is completing an asynchronous command.
  std::function<bool()>               editor_work_pending;
  /// True while an earlier library job can still commit project changes.
  std::function<bool()>               library_writes_pending;
  /// The editor error after a checkpoint ends, empty on success.
  std::function<QString()>            editor_checkpoint_error;
  std::function<void()>               clear_project_ui_state;
  std::function<void()>               project_opened;
  std::function<bool(const QString&)> should_keep_semantic_model_data;
  std::function<void()>               refresh_semantic_state;
  std::function<bool()>               export_inflight;
  std::function<void()>               refresh_translations;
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
  Q_PROPERTY(bool hasUnsavedStackChanges READ HasUnsavedStackChanges NOTIFY StackSaveStateChanged)
  Q_PROPERTY(QString stackSaveError READ StackSaveError NOTIFY StackSaveStateChanged)
  Q_PROPERTY(bool serviceReady READ ServiceReady NOTIFY ServiceStateChanged)
  Q_PROPERTY(QString serviceMessage READ ServiceMessage NOTIFY ServiceStateChanged)
  Q_PROPERTY(QVariantList recentProjects READ RecentProjects NOTIFY RecentProjectsChanged)
  // Settings > Acceleration (#1417): the Vulkan device of this process, its driver version, and
  // the state of the Vulkan start check of this start. Empty before the start sets them.
  Q_PROPERTY(QString acceleratorDevice READ AcceleratorDevice NOTIFY AcceleratorStateChanged)
  Q_PROPERTY(
      QString acceleratorDriverVersion READ AcceleratorDriverVersion NOTIFY AcceleratorStateChanged)
  Q_PROPERTY(
      QString acceleratorStartCheck READ AcceleratorStartCheck NOTIFY AcceleratorStateChanged)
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
  Q_PROPERTY(QStringList recoveryChoices READ RecoveryChoices NOTIFY projectRecoveryChanged)
  Q_PROPERTY(bool recoveryCanOpenSaved READ RecoveryCanOpenSaved NOTIFY projectRecoveryChanged)
  Q_PROPERTY(QString recoveryError READ RecoveryError NOTIFY projectRecoveryChanged)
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
  /// The state of the Vulkan start check (#1302) of this start.
  enum class StartCheckState {
    NotRun,     ///< The start ran no check (a test host).
    PassSaved,  ///< A saved pass of this GPU driver and application version: no child.
    Passed,     ///< The child of this start passed.
  };
  /// The Vulkan device of this process, its driver version, and the start check of this start, as
  /// Settings > Acceleration shows them. The GUI start sets them after the Vulkan start.
  void SetAcceleratorStartInfo(const QString& device, const QString& driver_version,
                               StartCheckState start_check);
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
  QString      AcceleratorDevice() const { return accelerator_device_; }
  QString      AcceleratorDriverVersion() const { return accelerator_driver_version_; }
  /// The translated state of the start check of this start; empty before the start sets it.
  QString      AcceleratorStartCheck() const;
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
  Q_INVOKABLE void   StartAcceleratorPreparation();
  Q_INVOKABLE void   AcknowledgeAcceleratorWarning();
  Q_INVOKABLE bool   LoadProject(const QString& metaFileUrlOrPath);
  /// Used by Maintenance after a package conflict and explicit discard confirmation.
  /// The current workspace stays open until the saved package loads. UI thread only.
  bool               ReloadAfterMaintenanceConflict();
  Q_INVOKABLE bool   CreateProjectInFolder(const QString& folderUrlOrPath);
  Q_INVOKABLE bool   CreateProjectInFolderNamed(const QString& folderUrlOrPath,
                                                const QString& projectName);
  /// Start Save Project on the UI thread. The signal reports publication, including failure.
  Q_INVOKABLE bool   SaveProject();
  using SaveCompletion = std::function<void(bool, QString)>;
  /// Start the same save for a caller that needs a reply tied to this request.
  bool RequestSaveProject(SaveCompletion completion);
  [[nodiscard]] auto RecoveryChoices() const -> QStringList;
  [[nodiscard]] bool RecoveryCanOpenSaved() const;
  [[nodiscard]] auto RecoveryError() const -> QString { return recovery_error_; }
  /// Choose the disk version while retaining its abandoned local recovery entries.
  Q_INVOKABLE bool OpenSavedProject();
  /// Prompt for an unused package path and recover the selected entry as a copy.
  Q_INVOKABLE bool RecoverProjectAsCopy(int index);
  /// Start recovery to an explicitly selected package path.
  bool RecoverProjectAsCopyTo(int index, const QString& destination);
  /// Dismiss the active decision without changing either package or journal.
  Q_INVOKABLE void CancelProjectRecovery();
  /// Return to the decision when loading or publishing the chosen copy fails.
  void ReportProjectRecoveryFailure(QString error);
  /// Publish a recovery decision after the loader has released its load state.
  void OfferProjectRecovery(std::filesystem::path package, ProjectEntryMode mode,
                            bool persist_previous, std::vector<ProjectRecoveryEntry> entries,
                            QString error);
  [[nodiscard]] auto project_save_pending() const -> bool { return project_save_pending_; }
  /// GUI-thread retry of persistence only. Refuses during a stack command; failure keeps pending.
  Q_INVOKABLE bool      RetryStackSave();
  [[nodiscard]] bool    HasUnsavedStackChanges() const { return unsaved_stack_changes_; }
  [[nodiscard]] QString StackSaveError() const { return stack_save_error_; }
  [[nodiscard]] bool    StackCommandBusy() const;
  /// Consume a committed command outcome, or a successful project save. GUI thread only.
  void                  SetStackSaveState(bool pending, const QString& diagnostic = {});
  /// GUI completion of a successful package save. A live stack command publishes its own result.
  void                  NoteProjectSaved();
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
  /// Called after the editor and mount worker finish. A failed save keeps the runtime.
  void RequestCloseProject(bool persist, SaveCompletion completion);
  /// Discard a workspace after Maintenance finishes its guarded replacement.
  bool CloseProjectWithoutSaving();

  // ── Internals used by ProjectHandler / host ────────────────────────────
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
  /// Reports the folder rows (#1526) and photo stacks (#1535) that the open of the current
  /// project skipped as one `project_rows_skipped` record, which the service message shows.
  /// No record without one.
  void               ReportDamagedRowsOfOpenedProject();
  void               ClearProjectUiState();
  [[nodiscard]] auto ProjectSwitchBlockReason() const -> QString;
  void               FinalizeEditorSession();
  /// Seal the editor image and settle prior library writes before completing on the UI thread.
  void SettleEditorSession(std::function<void(QString)> completion);
  /// Resume the checkpoint when the editor reports a state change.
  void EvaluateEditorCheckpoint();
  /// Calls ProjectLifecycleHooks::begin_stop_mount_scans. An invalid future when the hook is
  /// empty.
  auto               BeginStopMountScans() -> std::shared_future<void>;
  /// Calls ProjectLifecycleHooks::resume_mount_scans.
  void               ResumeMountScans();
  [[nodiscard]] bool ShouldKeepSemanticModelData(const QString& profileId) const;

 signals:
  void projectRecoveryChanged();
  void projectRecoveryRequested();
  void projectSaveFinished(bool saved, const QString& message);
  void StackSaveStateChanged();
  void stackSaveStateChanged();
  void ServiceStateChanged();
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
  [[nodiscard]] auto FinalProjectCloseBlockReason() const -> QString;
  void CompleteProjectClose(bool discard_recovery = false);
  void SaveOnWriter(bool closing, SaveCompletion completion);
  void ReportSaveFailure(const QString& error);
  std::function<void(QString)> editor_checkpoint_completion_;
  bool editor_finalize_requested_ = false;
  bool project_save_pending_ = false;
  void           SetAcceleratorPreparationState(bool preparing, const i18n::LocalizedText& status);
  bool           IsAcceleratorWarningAcknowledged() const;
  void           PersistAcceleratorWarningAcknowledgement() const;
  void           PersistRecentProjects() const;
  // Checks that @p projectPath is a supported packed project and starts its load. Returns
  // false on failure. A pre-check failure writes its reason to @p error and sets
  // @p fileRejected when the file itself is the cause. A refusal by ProjectHandler leaves
  // @p error empty; the handler already set the service message.
  bool StartPackedProjectLoad(const std::filesystem::path& projectPath, ProjectEntryMode entryMode,
                              i18n::LocalizedText* error, bool* fileRejected,
                              bool persistPrevious = true, ProjectRecoveryOpenRequest recovery = {});
  bool ContinueProjectRecovery(ProjectRecoveryOpenRequest request);

  std::filesystem::path recovery_package_;
  ProjectEntryMode recovery_entry_mode_ = ProjectEntryMode::kEnter;
  bool recovery_persist_previous_ = true;
  std::vector<ProjectRecoveryEntry> recovery_choices_;
  QString recovery_error_;

  ProjectHandler handler_;
  bool           unsaved_stack_changes_ = false;
  QString        stack_save_error_;

  ProjectLifecycleHooks        lifecycle_hooks_{};

  i18n::LocalizedText          service_message_text_{};
  QPointer<ErrorRecordService> error_records_;
  /// Reports the record of the preview error to the service (#1304).
  void                         ReportPreviewError();
  bool                         service_ready_ = false;
  QVariantList                 recent_projects_{};
  QString                      welcome_project_path_{};
  QString                      preview_error_message_{};
  // Set by the start (SetRuntimeAcceleratorPreference): Vulkan.
  AcceleratorBackendPreference accelerator_preference_ = AcceleratorBackendPreference::None;
  std::shared_ptr<const LutResourceResolver> lut_resources_;
  QString                      accelerator_device_{};
  QString                      accelerator_driver_version_{};
  std::optional<StartCheckState> accelerator_start_check_{};
  QString                      accelerator_warning_id_{};
  i18n::LocalizedText          accelerator_warning_text_{};
  i18n::LocalizedText          accelerator_preparation_status_text_{};
  bool                         accelerator_preparing_       = false;
  bool                         accelerator_prepare_started_ = false;
  i18n::LocalizedText          task_status_text_{};
  int                          task_progress_       = 0;
  bool                         task_cancel_visible_ = false;
};

}  // namespace altraw::ui
