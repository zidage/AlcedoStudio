//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/project_module.hpp"

#include <QMetaObject>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QPointer>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <string>
#include <utility>

#include "app/project_package_backend.hpp"
#include "app/project_package_service.hpp"
#include "app/project_service.hpp"
#include "app/sleeve_service.hpp"
#include "ui/alcedo_main/album_backend/folder_controller.hpp"
#include "ui/alcedo_main/album_backend/library_module.hpp"
#include "ui/alcedo_main/album_backend/path_utils.hpp"
#include "utils/diagnostics/app_logging.hpp"

namespace altraw::ui {

using namespace album_util;
using namespace std::chrono_literals;
#define PL_TEXT(text, ...)                     \
  i18n::MakeLocalizedText(ALCEDO_I18N_CONTEXT, \
                          QT_TRANSLATE_NOOP(ALCEDO_I18N_CONTEXT, text) __VA_OPT__(, ) __VA_ARGS__)

namespace {

constexpr auto   kRecentProjectsKey                 = "projects/recent";
constexpr auto   kAcceleratorWarningAcknowledgedKey = "gpu/acceleratorWarningAcknowledged";
constexpr int    kMaxRecentProjects                 = 12;
constexpr size_t kAlbumMetadataPageSize             = 1000;
constexpr size_t kSearchMetadataPageSize            = 120;

auto             FormatCacheSize(size_t bytes) -> QString {
  if (bytes == 0) {
    return QStringLiteral("0 KiB");
  }
  if (bytes < 1024) {
    return QStringLiteral("< 1 KiB");
  }

  static constexpr const char* kUnits[] = {"KiB", "MiB", "GiB", "TiB"};
  double                       value    = static_cast<double>(bytes) / 1024.0;
  int                          unit_idx = 0;
  while (value >= 1024.0 && unit_idx < 3) {
    value /= 1024.0;
    ++unit_idx;
  }

  const int decimals = value >= 10.0 ? 1 : 2;
  return QStringLiteral("%1 %2").arg(value, 0, 'f', decimals).arg(QLatin1String(kUnits[unit_idx]));
}

class ThumbnailModelLoadingGuard {
 public:
  explicit ThumbnailModelLoadingGuard(AlbumThumbnailModel& model) : model_(model) {
    model_.setLoading(true);
  }

  ~ThumbnailModelLoadingGuard() { model_.setLoading(false); }

  ThumbnailModelLoadingGuard(const ThumbnailModelLoadingGuard&)            = delete;
  ThumbnailModelLoadingGuard& operator=(const ThumbnailModelLoadingGuard&) = delete;

 private:
  AlbumThumbnailModel& model_;
};

[[maybe_unused]] constexpr const char* kAcceleratorTranslationStrings[] = {
    QT_TRANSLATE_NOOP("Alcedo", "CPU"),
    QT_TRANSLATE_NOOP("Alcedo", "Auto"),
    QT_TRANSLATE_NOOP("Alcedo", "Unknown accelerator backend."),
    QT_TRANSLATE_NOOP("Alcedo", "Selected accelerator backend is unavailable."),
    QT_TRANSLATE_NOOP("Alcedo", "Failed to switch accelerator backend: %1"),
    QT_TRANSLATE_NOOP("Alcedo", "Failed to switch accelerator backend."),
    QT_TRANSLATE_NOOP("Alcedo", "Using %1 acceleration."),
    QT_TRANSLATE_NOOP("Alcedo", "Preparing OpenCL acceleration..."),
    QT_TRANSLATE_NOOP("Alcedo", "Compiling OpenCL kernels. This happens every launch."),
    QT_TRANSLATE_NOOP("Alcedo", "OpenCL acceleration is ready."),
    QT_TRANSLATE_NOOP("Alcedo", "OpenCL preparation failed: %1"),
    QT_TRANSLATE_NOOP("Alcedo", "The accelerator change will apply after AltRaw restarts."),
};

auto NormalizeRecentProjectPath(const std::filesystem::path& projectPath) -> QString {
  if (projectPath.empty()) {
    return {};
  }
  return QDir::cleanPath(QDir::fromNativeSeparators(
      QFileInfo(PathToQString(projectPath.lexically_normal())).absoluteFilePath()));
}

auto BuildRecentProjectEntry(const QString& normalizedPath, qint64 lastOpenedMs) -> QVariantMap {
  const QFileInfo info(normalizedPath);
  QString         display_name = info.completeBaseName();
  if (display_name.isEmpty()) {
    display_name = info.fileName();
  }
  if (display_name.isEmpty()) {
    display_name = normalizedPath;
  }

  return QVariantMap{
      {"path", normalizedPath},
      {"name", display_name},
      {"folderPath", info.absolutePath()},
      {"lastOpenedMs", lastOpenedMs},
  };
}

}  // namespace

ProjectModule::ProjectModule(QObject* parent) : QObject(parent), handler_(*this) {
  LoadRecentProjectsFromSettings();
  QObject::connect(&i18n::TranslationNotifier::Instance(),
                   &i18n::TranslationNotifier::LanguageChanged, this,
                   &ProjectModule::RefreshTranslations);
  SetServiceState(false, PL_TEXT("Select a project: load a .alcd package or create a new "
                                 "packed project."));
  task_status_text_ = PL_TEXT("Open or create a project to begin.");
}

ProjectModule::~ProjectModule() = default;

void ProjectModule::SetLifecycleHooks(ProjectLifecycleHooks hooks) {
  lifecycle_hooks_ = std::move(hooks);
}

void ProjectModule::SetRuntimeAcceleratorPreference(const AcceleratorBackendPreference preference) {
  // The backend of the start (Vulkan, #1408) is the backend of each project opened later.
  accelerator_preference_ = preference;
  emit AcceleratorStateChanged();
}

void ProjectModule::SetAcceleratorStartInfo(const QString& device, const QString& driver_version,
                                            const StartCheckState start_check) {
  accelerator_device_         = device;
  accelerator_driver_version_ = driver_version;
  accelerator_start_check_    = start_check;
  emit AcceleratorStateChanged();
}

QString ProjectModule::AcceleratorStartCheck() const {
  if (!accelerator_start_check_.has_value()) {
    return {};
  }
  switch (*accelerator_start_check_) {
    case StartCheckState::NotRun:
      return Tr("Not run at this start");
    case StartCheckState::PassSaved:
      return Tr("Passed for this driver and AltRaw version");
    case StartCheckState::Passed:
      return Tr("Passed at this start");
  }
  return {};
}

void ProjectModule::SetServiceMessage(const i18n::LocalizedText& message) {
  SetServiceMessageForCurrentProject(message);
}

void ProjectModule::NotifyProjectLoadStateChanged() { emit ProjectLoadStateChanged(); }

void ProjectModule::NotifyProjectEntryStateChanged() {
  emit ProjectEnteredChanged();
  emit WelcomeProjectChanged();
}

void ProjectModule::HandlePreviewLoadFailed(const std::filesystem::path& projectPath,
                                            const QString&               errorMessage) {
  RemoveRecentProject(projectPath);
  welcome_project_path_  = NormalizeRecentProjectPath(projectPath);
  preview_error_message_ = errorMessage;
  ReportPreviewError();
  emit WelcomeProjectChanged();
}

auto ProjectModule::PreviewError() const -> QVariantMap {
  if (preview_error_message_.isEmpty()) {
    return {};
  }
  return ErrorRecordVariant(ErrorRecordFromMessageOr(preview_error_message_.toStdString(),
                                                     ErrorCategory::ProjectFileUnreadable));
}

void ProjectModule::ReportPreviewError() {
  // The Welcome overview shows the record (#1304).
  if (error_records_ != nullptr && !preview_error_message_.isEmpty()) {
    error_records_->Report(ErrorRecordFromMessageOr(preview_error_message_.toStdString(),
                                                    ErrorCategory::ProjectFileUnreadable),
                           FunctionErrorDisplay::ReportingPath);
  }
}

auto ProjectModule::ProjectLoadEntryMode() const -> QString {
  if (!handler_.project_loading()) {
    return {};
  }
  return handler_.load_entry_mode() == ProjectEntryMode::kPreview ? QStringLiteral("preview")
                                                                  : QStringLiteral("enter");
}

auto ProjectModule::ProjectOverview() const -> QVariantMap {
  const auto& overview = handler_.project_overview();
  if (!overview.has_value()) {
    return {};
  }
  const auto to_date = [](const std::optional<std::string>& value) {
    return value.has_value() ? QDate::fromString(QString::fromStdString(*value), Qt::ISODate)
                             : QDate{};
  };
  return QVariantMap{
      {QStringLiteral("photoCount"), static_cast<qulonglong>(overview->photo_count_)},
      {QStringLiteral("editedPhotoCount"), static_cast<qulonglong>(overview->edited_photo_count_)},
      {QStringLiteral("earliestCaptureDate"), to_date(overview->earliest_capture_date_)},
      {QStringLiteral("latestCaptureDate"), to_date(overview->latest_capture_date_)},
  };
}

void ProjectModule::SetAcceleratorPreparationState(bool                       preparing,
                                                   const i18n::LocalizedText& status) {
  accelerator_preparing_               = preparing;
  accelerator_preparation_status_text_ = status;
  emit AcceleratorPreparationStateChanged();
}

void ProjectModule::StartAcceleratorPreparation() {
  // Vulkan needs no preparation before a project opens: the start check and the Vulkan context
  // ran before the window (#1302, #1409).
  if (accelerator_prepare_started_ || accelerator_preparing_) {
    return;
  }
  accelerator_prepare_started_ = true;
  SetAcceleratorPreparationState(false, {});
}

void ProjectModule::AcknowledgeAcceleratorWarning() {
  if (accelerator_warning_id_.isEmpty()) {
    return;
  }
  PersistAcceleratorWarningAcknowledgement();
  emit AcceleratorStateChanged();
}

bool ProjectModule::IsAcceleratorWarningAcknowledged() const {
  return !accelerator_warning_id_.isEmpty() &&
         QSettings{}.value(QLatin1String(kAcceleratorWarningAcknowledgedKey)).toString() ==
             accelerator_warning_id_;
}

void ProjectModule::PersistAcceleratorWarningAcknowledgement() const {
  if (!accelerator_warning_id_.isEmpty()) {
    QSettings{}.setValue(QLatin1String(kAcceleratorWarningAcknowledgedKey),
                         accelerator_warning_id_);
  }
}

bool ProjectModule::PromptAndLoadProject() {
  const QString start_dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
  const QString selected_path =
      QFileDialog::getOpenFileName(nullptr, tr("Select Project Package"), start_dir,
                                   tr("Packed Project (*.alcd);;All Files (*)"));
  if (selected_path.isEmpty()) {
    return false;
  }
  return LoadProject(QUrl::fromLocalFile(selected_path).toString());
}

bool ProjectModule::PromptAndCreateProject() {
  const QString start_dir    = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
  const QString selected_dir = QFileDialog::getExistingDirectory(
      nullptr, tr("Select Parent Folder for New Project"), start_dir,
      QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
  if (selected_dir.isEmpty()) {
    return false;
  }

  bool    accepted = false;
  QString project_name =
      QInputDialog::getText(nullptr, tr("Name New Project"), tr("Project name"), QLineEdit::Normal,
                            QStringLiteral("album_editor_project"), &accepted);
  if (!accepted) {
    return false;
  }

  project_name = project_name.trimmed();
  if (project_name.isEmpty()) {
    SetServiceMessageForCurrentProject(PL_TEXT("Project name cannot be empty."));
    return false;
  }

  return CreateProjectInFolderNamed(QUrl::fromLocalFile(selected_dir).toString(), project_name);
}

bool ProjectModule::LoadProject(const QString& metaFileUrlOrPath) {
  if (handler_.project_loading()) {
    SetServiceMessageForCurrentProject(PL_TEXT("A project load is already in progress."));
    return false;
  }

  const auto project_path_opt = InputToPath(metaFileUrlOrPath);
  if (!project_path_opt.has_value()) {
    SetServiceMessageForCurrentProject(PL_TEXT("Select a valid project file."));
    return false;
  }

  i18n::LocalizedText error;
  bool                file_rejected = false;
  if (StartPackedProjectLoad(*project_path_opt, ProjectEntryMode::kEnter, &error,
                             &file_rejected)) {
    return true;
  }
  if (file_rejected) {
    RemoveRecentProject(*project_path_opt);
  }
  if (!error.IsEmpty()) {
    SetServiceMessageForCurrentProject(error);
  }
  return false;
}

bool ProjectModule::ReloadAfterMaintenanceConflict() {
  const auto&         current_path = handler_.package_path();
  i18n::LocalizedText error;
  bool                file_rejected = false;
  if (!handler_.project_entered() || current_path.empty()) {
    error = PL_TEXT("No project is loaded yet.");
  } else if (lifecycle_hooks_.editor_session_busy && lifecycle_hooks_.editor_session_busy()) {
    error = PL_TEXT("Return to the Library and wait for the editor before reopening the project.");
  } else if (StartPackedProjectLoad(current_path, ProjectEntryMode::kEnter, &error, &file_rejected,
                                    false)) {
    return true;
  }
  if (!error.IsEmpty()) {
    SetServiceMessageForCurrentProject(error);
  }
  return false;
}

bool ProjectModule::PreviewProject(const QString& projectUrlOrPath) {
  if (handler_.project_loading() || !ProjectSwitchBlockReason().isEmpty()) {
    return false;
  }
  const auto project_path_opt = InputToPath(projectUrlOrPath);
  if (!project_path_opt.has_value()) {
    return false;
  }

  const QString normalized_path = NormalizeRecentProjectPath(*project_path_opt);
  const QString previous_path   = welcome_project_path_;
  const QString previous_error  = preview_error_message_;
  welcome_project_path_         = normalized_path;
  preview_error_message_.clear();

  const bool already_previewed =
      handler_.project() && !handler_.project_entered() &&
      NormalizeRecentProjectPath(handler_.recent_project_path()) == normalized_path;
  if (already_previewed) {
    emit WelcomeProjectChanged();
    return true;
  }

  i18n::LocalizedText error;
  bool                file_rejected = false;
  if (StartPackedProjectLoad(*project_path_opt, ProjectEntryMode::kPreview, &error,
                             &file_rejected)) {
    emit WelcomeProjectChanged();
    return true;
  }
  if (error.IsEmpty()) {
    // ProjectHandler refused the load; nothing started, so the welcome state stays as it was.
    welcome_project_path_  = previous_path;
    preview_error_message_ = previous_error;
    return false;
  }
  if (file_rejected) {
    HandlePreviewLoadFailed(*project_path_opt, error.Render());
  } else {
    preview_error_message_ = error.Render();
    ReportPreviewError();
    emit WelcomeProjectChanged();
  }
  return false;
}

bool ProjectModule::EnterLoadedProject() { return handler_.RequestEnterLoadedProject(); }

auto ProjectModule::ProjectCloseBlockReason() const -> QString {
  if (handler_.project_loading()) {
    return PL_TEXT("Please wait until project loading finishes.").Render();
  }
  if (!handler_.project()) {
    return PL_TEXT("No project is loaded yet.").Render();
  }
  if (project_save_pending_) {
    return PL_TEXT("A project save is already in progress.").Render();
  }
  return lifecycle_hooks_.project_switch_block_reason
             ? lifecycle_hooks_.project_switch_block_reason()
             : QString{};
}

auto ProjectModule::FinalProjectCloseBlockReason() const -> QString {
  const auto reason = ProjectCloseBlockReason();
  if (reason.isEmpty() && lifecycle_hooks_.editor_session_busy &&
      lifecycle_hooks_.editor_session_busy()) {
    return PL_TEXT("Close the editor image before you close the project.").Render();
  }
  return reason;
}

void ProjectModule::RequestCloseProject(bool persist, SaveCompletion completion) {
  if (const auto reason = FinalProjectCloseBlockReason(); !reason.isEmpty()) {
    SetServiceMessageForCurrentProject(PL_TEXT("%1", reason));
    completion(false, reason);
    return;
  }

  // The editor and mount scans have finished. Forget the last image of the old project.
  FinalizeEditorSession();
  if (!persist) {
    CompleteProjectClose(true);
    completion(true, {});
    return;
  }
  project_save_pending_ = true;
  SetTaskState(PL_TEXT("Saving project..."), 0, false);
  SaveOnWriter(true, [this, completion = std::move(completion)](bool saved, QString error) {
    if (saved) {
      CompleteProjectClose();
    } else {
      ReportSaveFailure(error);
    }
    completion(saved, error.isEmpty() && !saved ? ServiceMessage() : error);
  });
}

bool ProjectModule::CloseProjectWithoutSaving() {
  if (const auto reason = FinalProjectCloseBlockReason(); !reason.isEmpty()) {
    SetServiceMessageForCurrentProject(PL_TEXT("%1", reason));
    return false;
  }
  FinalizeEditorSession();
  CompleteProjectClose(true);
  return true;
}

void ProjectModule::CompleteProjectClose(bool discard_recovery) {
  handler_.CloseProject(discard_recovery);
  SetStackSaveState(false);
  welcome_project_path_.clear();
  preview_error_message_.clear();
  SetServiceState(false, PL_TEXT("Project closed."));
  SetTaskState(PL_TEXT("No background tasks"), 0, false);
  emit ProjectChanged();
  emit projectChanged();
  NotifyProjectEntryStateChanged();
}

bool ProjectModule::StartPackedProjectLoad(const std::filesystem::path& projectPath,
                                           const ProjectEntryMode       entryMode,
                                           i18n::LocalizedText* error, bool* fileRejected,
                                           bool persistPrevious, ProjectRecoveryOpenRequest recovery) {
  std::error_code ec;
  const bool exists = std::filesystem::is_regular_file(projectPath, ec);
  bool recoverable_missing_package = false;
  if (!exists && recovery.mode != ProjectRecoveryOpenMode::kOpenSaved) {
    try {
      recoverable_missing_package = !ProjectRecoveryStore::Discover(
          ProjectRecoveryStore::DefaultRoot(), projectPath).empty();
    } catch (const std::exception& failure) {
      *error = PL_TEXT("%1", QString::fromUtf8(failure.what()));
      return false;
    }
  }
  if (!exists && !recoverable_missing_package) {
    *fileRejected = true;
    *error        = PL_TEXT("Project file was not found.");
    return false;
  }

  ProjectPackageService package_service;
  if (exists && !package_service.IsSupportedProjectFile(projectPath) &&
      recovery.mode != ProjectRecoveryOpenMode::kRecoverAsCopy) {
    bool recoverable = false;
    if (recovery.mode == ProjectRecoveryOpenMode::kDetect) {
      try {
        recoverable = !ProjectRecoveryStore::Discover(ProjectRecoveryStore::DefaultRoot(),
                                                     projectPath).empty();
      } catch (const std::exception& failure) {
        *error = PL_TEXT("%1", QString::fromUtf8(failure.what()));
        return false;
      }
    }
    if (!recoverable) {
      *fileRejected = true;
      *error = PL_TEXT("Unsupported or damaged project package. Choose a valid .alcd file.");
      return false;
    }
  }

  if (!package_service.IsPackedProjectPath(projectPath)) {
    *error = PL_TEXT("Unsupported project format. Choose a .alcd file.");
    return false;
  }

  const QString         project_name = QFileInfo(PathToQString(projectPath)).completeBaseName();
  std::filesystem::path workspace_dir;
  project_pack::ProjectWorkspaceLock workspace_lock;
  QString                            workspace_error;
  const auto&                        workspace_package =
      recovery.mode == ProjectRecoveryOpenMode::kRecoverAsCopy ? recovery.copy_path : projectPath;
  if (!ProjectRecoveryStore::CreateWorkspace(ProjectRecoveryStore::DefaultRoot(), workspace_package,
                                             project_name, &workspace_dir, &workspace_lock,
                                             &workspace_error)) {
    *error = workspace_error.isEmpty() ? PL_TEXT("Failed to prepare project temp workspace.")
                                       : PL_TEXT("%1", workspace_error);
    return false;
  }

  // The loader thread unpacks the package, so the UI shows the loading state meanwhile.
  const bool started =
      handler_.OpenPackedProject(projectPath, workspace_dir, std::move(workspace_lock),
                                 project_name, entryMode, persistPrevious, std::move(recovery));
  if (!started) {
    CleanupWorkspaceDirectory(workspace_dir);
  }
  return started;
}

void ProjectModule::OfferProjectRecovery(std::filesystem::path package, ProjectEntryMode mode,
                                         bool persist_previous,
                                         std::vector<ProjectRecoveryEntry> entries, QString error) {
  recovery_package_ = std::move(package);
  recovery_entry_mode_ = mode;
  recovery_persist_previous_ = persist_previous;
  recovery_choices_ = std::move(entries);
  recovery_error_ = std::move(error);
  SetServiceMessageForCurrentProject(PL_TEXT("Choose how to open the project recovery."));
  SetTaskState(PL_TEXT("Project recovery"), 0, false);
  emit projectRecoveryChanged();
  emit projectRecoveryRequested();
}

auto ProjectModule::RecoveryChoices() const -> QStringList {
  QStringList choices;
  for (const auto& entry : recovery_choices_) {
    auto latest = QFileInfo(PathToQString(entry.directory)).lastModified();
    if (!entry.db_path.empty()) {
      auto wal_path = entry.db_path;
      wal_path += ".wal";
      latest =
          std::max({latest, QFileInfo(PathToQString(entry.db_path)).lastModified(),
                    QFileInfo(PathToQString(wal_path)).lastModified(),
                    QFileInfo(PathToQString(entry.directory / "editor-journal")).lastModified()});
    }
    choices.push_back(latest.toString(Qt::ISODateWithMs));
  }
  return choices;
}

bool ProjectModule::RecoveryCanOpenSaved() const {
  return !recovery_package_.empty() && project_pack::IsSupportedProjectFile(recovery_package_);
}

bool ProjectModule::ContinueProjectRecovery(ProjectRecoveryOpenRequest request) {
  if (recovery_choices_.empty()) {
    return false;
  }
  i18n::LocalizedText error;
  bool rejected = false;
  if (!StartPackedProjectLoad(recovery_package_, recovery_entry_mode_, &error, &rejected,
                              recovery_persist_previous_, std::move(request))) {
    recovery_error_ = error.IsEmpty() ? ServiceMessage() : error.Render();
    emit projectRecoveryChanged();
    return false;
  }
  recovery_error_.clear();
  emit projectRecoveryChanged();
  return true;
}

void ProjectModule::CancelProjectRecovery() {
  if (recovery_choices_.empty()) {
    return;
  }
  recovery_choices_.clear();
  recovery_package_.clear();
  recovery_error_.clear();
  emit projectRecoveryChanged();
}

void ProjectModule::ReportProjectRecoveryFailure(QString error) {
  if (recovery_choices_.empty()) {
    return;
  }
  recovery_error_ = std::move(error);
  emit projectRecoveryChanged();
  emit projectRecoveryRequested();
}

bool ProjectModule::OpenSavedProject() {
  return ContinueProjectRecovery({ProjectRecoveryOpenMode::kOpenSaved});
}

bool ProjectModule::RecoverProjectAsCopy(int index) {
  if (index < 0 || static_cast<size_t>(index) >= recovery_choices_.size()) {
    return false;
  }
  auto suggested = recovery_package_.parent_path() /
                   (recovery_package_.stem().wstring() + L" recovered.alcd");
  const auto selected = QFileDialog::getSaveFileName(
      nullptr, tr("Recover Project as Copy"), PathToQString(suggested), tr("Alcedo Project (*.alcd)"));
  return RecoverProjectAsCopyTo(index, selected);
}

bool ProjectModule::RecoverProjectAsCopyTo(int index, const QString& destination) {
  if (index < 0 || static_cast<size_t>(index) >= recovery_choices_.size()) {
    return false;
  }
  auto path = InputToPath(destination);
  if (!path) {
    return false;
  }
  if (path->extension().empty()) {
    *path += ".alcd";
  }
  std::error_code exists_error;
  if (!project_pack::IsPackedProjectPath(*path) || std::filesystem::exists(*path, exists_error) ||
      exists_error) {
    recovery_error_ = PL_TEXT("Choose a new .alcd file for the recovery copy.").Render();
    emit projectRecoveryChanged();
    return false;
  }
  return ContinueProjectRecovery({ProjectRecoveryOpenMode::kRecoverAsCopy,
                                 recovery_choices_[index].directory, std::move(*path)});
}

bool ProjectModule::CreateProjectInFolder(const QString& folderUrlOrPath) {
  return CreateProjectInFolderNamed(folderUrlOrPath, "album_editor_project");
}

bool ProjectModule::CreateProjectInFolderNamed(const QString& folderUrlOrPath,
                                               const QString& projectName) {
  if (handler_.project_loading()) {
    SetServiceMessageForCurrentProject(PL_TEXT("A project load is already in progress."));
    return false;
  }

  const auto folder_path_opt = InputToPath(folderUrlOrPath);
  if (!folder_path_opt.has_value()) {
    SetServiceMessageForCurrentProject(PL_TEXT("Select a valid folder for the new project."));
    return false;
  }

  ProjectPackageService package_service;

  QString               build_error;
  const auto            packed_path_opt = package_service.BuildUniquePackedProjectPath(
      folder_path_opt.value(), projectName, &build_error);
  if (!packed_path_opt.has_value()) {
    SetServiceMessageForCurrentProject(
        build_error.isEmpty()
            ? PL_TEXT("Failed to prepare project package path in selected folder.")
            : PL_TEXT("%1", build_error));
    return false;
  }

  std::filesystem::path              workspace_dir;
  project_pack::ProjectWorkspaceLock workspace_lock;
  QString                            workspace_error;
  if (!ProjectRecoveryStore::CreateWorkspace(ProjectRecoveryStore::DefaultRoot(),
                                             packed_path_opt.value(), projectName, &workspace_dir,
                                             &workspace_lock, &workspace_error)) {
    SetServiceMessageForCurrentProject(workspace_error.isEmpty()
                                           ? PL_TEXT("Failed to prepare project temp workspace.")
                                           : PL_TEXT("%1", workspace_error));
    return false;
  }

  const auto runtime_pair = package_service.BuildRuntimeProjectPair(workspace_dir, projectName);
  const bool started      = handler_.InitializeServices(
      runtime_pair.first, runtime_pair.second, ProjectOpenMode::kCreateNew, packed_path_opt.value(),
      workspace_dir, std::move(workspace_lock), packed_path_opt.value(), ProjectEntryMode::kEnter);
  if (!started) {
    CleanupWorkspaceDirectory(workspace_dir);
  }
  return started;
}

bool ProjectModule::StackCommandBusy() const {
  return lifecycle_hooks_.stack_command_busy && lifecycle_hooks_.stack_command_busy();
}

void ProjectModule::SetStackSaveState(bool pending, const QString& diagnostic) {
  if (pending == unsaved_stack_changes_ && diagnostic == stack_save_error_) return;
  unsaved_stack_changes_ = pending;
  stack_save_error_      = pending ? diagnostic : QString{};
  emit StackSaveStateChanged();
  emit stackSaveStateChanged();
}

bool ProjectModule::RetryStackSave() {
  if (StackCommandBusy() || project_save_pending_ || handler_.project_loading() ||
      !handler_.project()) {
    return false;
  }
  QString error;
  if (!handler_.MakeSaveAndPackageJob()(&error)) {
    SetStackSaveState(true, error);
    SetServiceMessageForCurrentProject(
        PL_TEXT("Stack changed, but project save failed: %1", error));
    return false;
  }
  SetStackSaveState(false);
  return true;
}

void ProjectModule::NoteProjectSaved() {
  if (!StackCommandBusy()) SetStackSaveState(false);
}

bool ProjectModule::SaveProject() {
  return RequestSaveProject([this](bool saved, const QString& message) {
    emit projectSaveFinished(saved, message);
  });
}

bool ProjectModule::RequestSaveProject(SaveCompletion completion) {
  if (StackCommandBusy()) {
    SetServiceMessageForCurrentProject(PL_TEXT("A photo stack command is running."));
    return false;
  }
  if (handler_.project_loading()) {
    SetServiceMessageForCurrentProject(PL_TEXT("Please wait until project loading finishes."));
    return false;
  }
  if (project_save_pending_) {
    SetServiceMessageForCurrentProject(PL_TEXT("A project save is already in progress."));
    return false;
  }
  if (!handler_.project() || handler_.meta_path().empty()) {
    SetServiceMessageForCurrentProject(PL_TEXT("No project is loaded yet."));
    SetTaskState(PL_TEXT("No project to save."), 0, false);
    return false;
  }

  project_save_pending_ = true;
  SetTaskState(PL_TEXT("Saving project..."), 0, false);
  auto finished = [this, completion = std::move(completion)](bool saved, QString error) {
    if (saved) {
      const bool packed = !handler_.package_path().empty();
      SetServiceMessageForCurrentProject(
          packed ? PL_TEXT("Project saved and packed to %1", PathToQString(handler_.package_path()))
                 : PL_TEXT("Project saved to %1", PathToQString(handler_.meta_path())));
      SetTaskState(packed ? PL_TEXT("Project saved and packed.") : PL_TEXT("Project saved."),
                   100, false);
      ScheduleIdleTaskStateReset(1200);
    } else {
      ReportSaveFailure(error);
    }
    const QString message = ServiceMessage();
    if (completion) {
      completion(saved, message);
    }
  };
  SettleEditorSession([this, finished = std::move(finished)](QString error) mutable {
    if (!error.isEmpty()) {
      project_save_pending_ = false;
      finished(false, std::move(error));
      return;
    }
    SaveOnWriter(false, std::move(finished));
  });
  return true;
}

void ProjectModule::SaveOnWriter(bool closing, SaveCompletion completion) {
  if ((!closing || handler_.project_entered()) && handler_.PurgeUninstalledSemanticModels() &&
      !closing && lifecycle_hooks_.refresh_semantic_state) {
    lifecycle_hooks_.refresh_semantic_state();
  }
  QPointer<ProjectModule> self(this);
  handler_.RequestSave(closing, [self, completion = std::move(completion)](
                                    ProjectSaveResult result) mutable {
    if (!self) {
      return;
    }
    QMetaObject::invokeMethod(self, [self, completion = std::move(completion),
                                    result = std::move(result)] {
      if (self) {
        self->project_save_pending_ = false;
        if (result.succeeded()) {
          self->NoteProjectSaved();
        }
        completion(result.succeeded(), result.error);
      }
    }, Qt::QueuedConnection);
  });
}

void ProjectModule::ReportSaveFailure(const QString& error) {
  if (HasUnsavedStackChanges()) {
    SetStackSaveState(true, error);
  }
  SetServiceMessageForCurrentProject(error.isEmpty() ? PL_TEXT("Project save failed.")
                                                     : PL_TEXT("%1", error));
  SetTaskState(PL_TEXT("Project save failed."), 0, false);
}

// ── Shared internal methods ─────────────────────────────────────────────────

void ProjectModule::SetServiceState(bool ready, const i18n::LocalizedText& message) {
  if (service_ready_ == ready && service_message_text_.source_ == message.source_ &&
      service_message_text_.args_ == message.args_) {
    return;
  }
  service_ready_        = ready;
  service_message_text_ = message;
  emit ServiceStateChanged();
}

void ProjectModule::SetServiceMessageForCurrentProject(const i18n::LocalizedText& message) {
  SetServiceState(handler_.project() != nullptr, message);
}

void ProjectModule::ScheduleIdleTaskStateReset(int delayMs) {
  QTimer::singleShot(std::max(delayMs, 0), this, [this]() {
    if ((!lifecycle_hooks_.export_inflight || !lifecycle_hooks_.export_inflight()) &&
        !task_cancel_visible_) {
      SetTaskState(PL_TEXT("No background tasks"), 0, false);
    }
  });
}

void ProjectModule::SetTaskState(const i18n::LocalizedText& status, int progress,
                                 bool cancelVisible) {
  task_status_text_    = status;
  task_progress_       = std::clamp(progress, 0, 100);
  task_cancel_visible_ = cancelVisible;
  emit TaskStateChanged();
}

void ProjectModule::RefreshTranslations() {
  if (lifecycle_hooks_.refresh_translations) {
    lifecycle_hooks_.refresh_translations();
  }
  emit ServiceStateChanged();
  emit AcceleratorStateChanged();
  emit TaskStateChanged();
  emit ProjectLoadStateChanged();
  emit RecentProjectsChanged();
}

void ProjectModule::HandleProjectOpened() {
  if (lifecycle_hooks_.project_opened) {
    lifecycle_hooks_.project_opened();
  }
}

void ProjectModule::ReportDamagedRowsOfOpenedProject() {
  const auto project = handler_.project();
  if (error_records_ == nullptr || !project || !project->GetSleeveService()) {
    return;
  }
  std::string detail;
  const auto  add_line = [&detail](const std::string& line) {
    if (!detail.empty()) {
      detail += '\n';
    }
    detail += line;
  };
  for (const auto& row : project->GetSleeveService()->DamagedFolderRows()) {
    add_line("Folder " + std::to_string(row.folder_id) + ": " + row.cause);
  }
  // #1535: the members of a damaged stack stay in the library as ordinary photos.
  for (const auto& stack : project->DamagedPhotoStacksAtOpen()) {
    add_line("Photo stack " + stack.stack_id + ": " + stack.cause);
  }
  if (detail.empty()) {
    return;
  }
  error_records_->Report(MakeErrorRecord(ErrorCategory::ProjectRowsSkipped, std::move(detail)));
}

void ProjectModule::ClearProjectUiState() {
  if (lifecycle_hooks_.clear_project_ui_state) {
    lifecycle_hooks_.clear_project_ui_state();
  }
}

auto ProjectModule::ProjectSwitchBlockReason() const -> QString {
  if (project_save_pending_) {
    return PL_TEXT("A project save is already in progress.").Render();
  }
  if (HasUnsavedStackChanges()) {
    return PL_TEXT(
               "Save pending photo stack changes or explicitly close the project with Discard "
               "before replacing it.")
        .Render();
  }
  return lifecycle_hooks_.project_switch_block_reason
             ? lifecycle_hooks_.project_switch_block_reason()
             : QString{};
}

void ProjectModule::FinalizeEditorSession() {
  if (lifecycle_hooks_.finalize_editor_session) {
    lifecycle_hooks_.finalize_editor_session();
  }
}

void ProjectModule::SettleEditorSession(std::function<void(QString)> completion) {
  Q_ASSERT(!editor_checkpoint_completion_);
  editor_checkpoint_completion_ = std::move(completion);
  editor_finalize_requested_ = false;
  EvaluateEditorCheckpoint();
}

void ProjectModule::EvaluateEditorCheckpoint() {
  if (!editor_checkpoint_completion_ ||
      (lifecycle_hooks_.editor_work_pending && lifecycle_hooks_.editor_work_pending())) {
    return;
  }
  if (!editor_finalize_requested_) {
    editor_finalize_requested_ = true;
    FinalizeEditorSession();
    if (lifecycle_hooks_.editor_work_pending && lifecycle_hooks_.editor_work_pending()) {
      return;
    }
  }

  QString error = lifecycle_hooks_.editor_checkpoint_error
                      ? lifecycle_hooks_.editor_checkpoint_error()
                      : QString{};
  if (error.isEmpty() && lifecycle_hooks_.library_writes_pending &&
      lifecycle_hooks_.library_writes_pending()) {
    return;
  }
  auto completion = std::exchange(editor_checkpoint_completion_, {});
  completion(std::move(error));
}

auto ProjectModule::BeginStopMountScans() -> std::shared_future<void> {
  return lifecycle_hooks_.begin_stop_mount_scans ? lifecycle_hooks_.begin_stop_mount_scans()
                                                 : std::shared_future<void>{};
}

void ProjectModule::ResumeMountScans() {
  if (lifecycle_hooks_.resume_mount_scans) {
    lifecycle_hooks_.resume_mount_scans();
  }
}

bool ProjectModule::ShouldKeepSemanticModelData(const QString& profileId) const {
  return !lifecycle_hooks_.should_keep_semantic_model_data ||
         lifecycle_hooks_.should_keep_semantic_model_data(profileId);
}

void ProjectModule::LoadRecentProjectsFromSettings() {
  const QVariantList stored_entries = QSettings{}.value(QLatin1String(kRecentProjectsKey)).toList();

  QVariantList       normalized_entries;
  QStringList        seen_paths;
  bool               changed = false;
  ProjectPackageService package_service;

  for (const QVariant& entry_variant : stored_entries) {
    const QVariantMap entry_map = entry_variant.toMap();
    const QString     raw_path  = entry_map.value(QStringLiteral("path")).toString().trimmed();
    if (raw_path.isEmpty()) {
      changed = true;
      continue;
    }

    const QString normalized_path =
        NormalizeRecentProjectPath(std::filesystem::path(raw_path.toStdWString()));
    if (normalized_path.isEmpty() || seen_paths.contains(normalized_path)) {
      changed = true;
      continue;
    }

    const QFileInfo info(normalized_path);
    if (!info.exists() || !info.isFile()) {
      changed = true;
      continue;
    }
    if (!package_service.IsSupportedProjectFile(
            std::filesystem::path(normalized_path.toStdWString()))) {
      changed = true;
      continue;
    }

    const qint64 last_opened_ms = entry_map.value(QStringLiteral("lastOpenedMs")).toLongLong();
    normalized_entries.push_back(
        BuildRecentProjectEntry(normalized_path, last_opened_ms > 0 ? last_opened_ms : 0));
    seen_paths.push_back(normalized_path);

    if (normalized_entries.size() >= kMaxRecentProjects) {
      if (stored_entries.size() > normalized_entries.size()) {
        changed = true;
      }
      break;
    }
  }

  recent_projects_ = normalized_entries;
  if (changed || stored_entries != normalized_entries) {
    PersistRecentProjects();
  }
}

void ProjectModule::PersistRecentProjects() const {
  QSettings{}.setValue(QLatin1String(kRecentProjectsKey), recent_projects_);
}

void ProjectModule::RegisterRecentProject(const std::filesystem::path& projectPath) {
  const QString normalized_path = NormalizeRecentProjectPath(projectPath);
  if (normalized_path.isEmpty()) {
    return;
  }

  QVariantList next_entries;
  next_entries.push_back(BuildRecentProjectEntry(
      normalized_path, QDateTime::currentDateTimeUtc().toMSecsSinceEpoch()));

  for (const QVariant& entry_variant : recent_projects_) {
    const QVariantMap entry_map  = entry_variant.toMap();
    const QString     entry_path = entry_map.value(QStringLiteral("path")).toString();
    if (entry_path.isEmpty() || entry_path == normalized_path) {
      continue;
    }
    next_entries.push_back(entry_map);
    if (next_entries.size() >= kMaxRecentProjects) {
      break;
    }
  }

  if (recent_projects_ == next_entries) {
    return;
  }

  recent_projects_ = next_entries;
  PersistRecentProjects();
  emit RecentProjectsChanged();
}

void ProjectModule::RemoveRecentProject(const std::filesystem::path& projectPath) {
  const QString normalized_path = NormalizeRecentProjectPath(projectPath);
  if (normalized_path.isEmpty()) {
    return;
  }

  QVariantList next_entries;
  next_entries.reserve(recent_projects_.size());
  for (const QVariant& entry_variant : recent_projects_) {
    const QVariantMap entry_map = entry_variant.toMap();
    if (entry_map.value(QStringLiteral("path")).toString() == normalized_path) {
      continue;
    }
    next_entries.push_back(entry_map);
  }

  if (recent_projects_ == next_entries) {
    return;
  }

  recent_projects_ = next_entries;
  PersistRecentProjects();
  emit RecentProjectsChanged();
}

}  // namespace altraw::ui

#undef PL_TEXT
