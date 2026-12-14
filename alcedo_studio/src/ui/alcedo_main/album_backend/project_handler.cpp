//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/project_handler.hpp"

#include <QMetaObject>
#include <QPointer>
#include <QScopeGuard>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

#include "app/mask_thumbnail_service.hpp"
#include "app/project_package_service.hpp"
#include "app/raw_import_look_settings.hpp"
#include "image/image.hpp"
#include "ui/alcedo_main/album_backend/path_utils.hpp"
#include "ui/alcedo_main/album_backend/project_module.hpp"
#include "utils/diagnostics/app_logging.hpp"

namespace alcedo::ui {

#define PL_TEXT(text, ...)                                                                      \
  i18n::MakeLocalizedText(ALCEDO_I18N_CONTEXT, QT_TRANSLATE_NOOP(ALCEDO_I18N_CONTEXT, text) \
                                                     __VA_OPT__(, ) __VA_ARGS__)

ProjectHandler::ProjectHandler(ProjectModule& project_module) : project_module_(project_module) {}

bool ProjectHandler::InitializeServices(
    const std::filesystem::path& dbPath, const std::filesystem::path& metaPath,
    ProjectOpenMode openMode, const std::filesystem::path& packagePath,
    const std::filesystem::path& workspaceDir, project_pack::ProjectWorkspaceLock workspaceLock,
    const std::filesystem::path& recentProjectPath, ProjectEntryMode entryMode) {
  return StartProjectLoad(dbPath, metaPath, openMode, packagePath, workspaceDir,
                          std::move(workspaceLock), recentProjectPath, std::nullopt, entryMode,
                          true);
}

bool ProjectHandler::OpenPackedProject(const std::filesystem::path&       packagePath,
                                       const std::filesystem::path&       workspaceDir,
                                       project_pack::ProjectWorkspaceLock workspaceLock,
                                       const QString& projectName, ProjectEntryMode entryMode,
                                       bool persistPrevious) {
  return StartProjectLoad({}, {}, ProjectOpenMode::kLoadExisting, packagePath, workspaceDir,
                          std::move(workspaceLock), packagePath, projectName, entryMode,
                          persistPrevious);
}

bool ProjectHandler::RequestEnterLoadedProject() {
  if (project_loading_) {
    if (load_entry_mode_ != ProjectEntryMode::kPreview) {
      return false;
    }
    // The completion runs on this thread too, so it reads the changed mode.
    load_entry_mode_ = ProjectEntryMode::kEnter;
    project_module_.NotifyProjectLoadStateChanged();
    return true;
  }
  if (!project_ || project_entered_) {
    return false;
  }
  project_entered_ = true;
  project_module_.RegisterRecentProject(recent_project_path_);
  project_module_.NotifyProjectEntryStateChanged();
  return true;
}

bool ProjectHandler::StartProjectLoad(
    const std::filesystem::path& dbPath, const std::filesystem::path& metaPath,
    ProjectOpenMode openMode, const std::filesystem::path& packagePath,
    const std::filesystem::path& workspaceDir, project_pack::ProjectWorkspaceLock workspaceLock,
    const std::filesystem::path& recentProjectPath, std::optional<QString> unpackProjectName,
    ProjectEntryMode entryMode, bool persistPrevious) {
  if (project_loading_) {
    project_module_.SetServiceMessageForCurrentProject(PL_TEXT("A project load is already in progress."));
    return false;
  }

  const QString switch_block_reason = project_module_.ProjectSwitchBlockReason();
  if (!switch_block_reason.isEmpty()) {
    project_module_.SetServiceMessageForCurrentProject(PL_TEXT("%1", switch_block_reason));
    return false;
  }

  project_module_.FinalizeEditorSession();
  // The loader saves the current project and the load replaces its services. The stop request
  // returns at once; the loader thread waits for the scan worker, which completes a batch that
  // started its import, before it saves the project. A load that fails keeps the current
  // project; the end of the load starts its scans again.
  auto mount_scan_worker_ended = project_module_.BeginStopMountScans();

  load_entry_mode_ = entryMode;

  project_module_.SetServiceMessageForCurrentProject((openMode == ProjectOpenMode::kCreateNew)
                                                  ? PL_TEXT("Creating project...")
                                                  : PL_TEXT("Loading project..."));
  SetProjectLoadingState(true, (openMode == ProjectOpenMode::kCreateNew)
                                   ? PL_TEXT("Creating project...")
                                   : PL_TEXT("Loading project..."));
  project_module_.SetTaskState(PL_TEXT("Opening project..."), 0, false);

  const auto request_id = ++project_load_request_id_;
  const auto accelerator_preference = project_module_.accelerator_preference();
  auto                    lut_resources          = project_module_.lut_resources();

  auto old_project   = project_;
  auto old_pipeline  = pipeline_service_;
  auto old_thumbnail = thumbnail_service_;
  auto old_meta      = meta_path_;
  auto old_package   = project_package_path_;
  auto old_workspace = project_workspace_dir_;
  // A preview has no user changes. A confirmed reopen explicitly drops the previous workspace
  // after the on-disk package loads. Neither case needs to save the previous project.
  const bool              save_previous          = persistPrevious && project_entered_;

  QPointer<ProjectModule> self(&project_module_);
  std::thread([self, request_id, mount_scan_worker_ended = std::move(mount_scan_worker_ended),
               old_project = std::move(old_project), old_pipeline = std::move(old_pipeline),
               old_thumbnail = std::move(old_thumbnail), old_meta = std::move(old_meta),
               old_package = std::move(old_package), old_workspace = std::move(old_workspace),
               save_previous, started_as_preview = entryMode == ProjectEntryMode::kPreview,
               dbPath = std::filesystem::path(dbPath), metaPath = std::filesystem::path(metaPath),
               packagePath, workspaceDir, workspace_lock = std::move(workspaceLock),
               recentProjectPath, openMode, accelerator_preference,
               lut_resources     = std::move(lut_resources),
               unpackProjectName = std::move(unpackProjectName)]() mutable {
    struct LoadResult {
      bool                                    success_ = false;
      QString                                 error_{};
      std::shared_ptr<ProjectService>         project_{};
      std::shared_ptr<PipelineMgmtService>    pipeline_{};
      std::shared_ptr<ThumbnailService>       thumbnail_{};
      std::unique_ptr<ImportServiceImpl>      import_{};
      std::shared_ptr<ExportService>          export_{};
      std::filesystem::path                   db_path_{};
      std::filesystem::path                   meta_path_{};
      std::filesystem::path                   package_path_{};
      std::filesystem::path                   workspace_dir_{};
      project_pack::ProjectWorkspaceLock      workspace_lock_{};
      std::filesystem::path                   recent_project_path_{};
      std::filesystem::path                   workspace_to_cleanup_{};
      ProjectOverviewCounts                   overview_{};
    };

    auto result = std::make_shared<LoadResult>();

    try {
      // The scan worker writes the old project until it ends; the save below follows it.
      if (mount_scan_worker_ended.valid()) {
        mount_scan_worker_ended.wait();
      }
      if (old_pipeline && save_previous) {
        old_pipeline->Sync();
      }
      // The thumbnail cache index is not part of the project package; flush it for every project.
      if (old_thumbnail) {
        auto stats = old_thumbnail->GetDiskCacheStats();
        if (stats.enabled) {
          old_thumbnail->FlushDiskCacheMetadata();
        }
      }

      if (old_project && save_previous && !old_meta.empty()) {
        old_project->GetSleeveService()->Sync();
        old_project->GetImagePoolService()->SyncWithStorage();
        old_project->SaveProject(old_meta);

        if (!old_package.empty()) {
          auto package_service = old_project->GetProjectPackageService();
          if (!package_service) {
            throw std::runtime_error("Project package service is unavailable.");
          }

          QString               package_error;
          std::filesystem::path snapshot_path;
          if (!package_service->BuildTempDbSnapshotPath(&snapshot_path, &package_error) ||
              !package_service->CreateLiveDbSnapshot(old_project, snapshot_path, &package_error) ||
              !package_service->SaveProjectPackage(old_package, old_meta, snapshot_path,
                                                   &package_error)) {
            std::error_code ec;
            if (!snapshot_path.empty()) {
              std::filesystem::remove(snapshot_path, ec);
            }
            const QByteArray err = package_error.toUtf8();
            throw std::runtime_error(err.isEmpty() ? "Failed to pack previous project."
                                                   : err.constData());
          }

          std::error_code ec;
          std::filesystem::remove(snapshot_path, ec);
        }
      }

      result->workspace_to_cleanup_ = old_workspace;

      uint64_t opened_package_checksum = 0;
      if (unpackProjectName.has_value()) {
        ProjectPackageService package_service;
        QString               unpack_error;
        if (!package_service.UnpackProjectToWorkspace(packagePath, workspaceDir, *unpackProjectName,
                                                      &dbPath, &metaPath, &unpack_error,
                                                      &opened_package_checksum)) {
          const QByteArray err =
              (unpack_error.isEmpty() ? PL_TEXT("Failed to unpack project package.").Render()
                                      : unpack_error)
                  .toUtf8();
          throw std::runtime_error(err.constData());
        }
      }

      result->project_   = std::make_shared<ProjectService>(dbPath, metaPath, openMode);
      if (unpackProjectName) {
        result->project_->GetProjectPackageService()->SetOpenedPackageChecksum(
            opened_package_checksum);
      }
      result->pipeline_             = std::make_shared<PipelineMgmtService>(
          result->project_->GetStorage(), accelerator_preference, lut_resources);
      qCInfo(alcedo::diag::appLog, "pipeline.accelerator backend=%s source=active-editor-backend",
             AcceleratorBackendPreferenceToString(accelerator_preference).data());
      result->thumbnail_ = std::make_shared<ThumbnailService>(
          result->project_->GetSleeveService(), result->project_->GetImagePoolService(),
          result->pipeline_, result->project_->GetStorage(), result->project_->GetProjectUUID());
      // RAW imports take the look of the Import defaults settings (#918).
      result->import_ = std::make_unique<ImportServiceImpl>(
          result->project_->GetSleeveService(), result->project_->GetImagePoolService(),
          result->pipeline_, std::make_shared<const RawImportLookSettings>());
      result->export_ = std::make_shared<ExportService>(result->project_->GetSleeveService(),
                                                        result->project_->GetImagePoolService(),
                                                        result->pipeline_);

      if (openMode == ProjectOpenMode::kCreateNew) {
        result->project_->GetSleeveService()->Sync();
        result->project_->GetImagePoolService()->SyncWithStorage();
        result->project_->SaveProject(metaPath);
      }

      result->overview_ = result->project_->GetAlbumBrowseService()->ReadProjectOverview();

      result->db_path_   = result->project_->GetDBPath();
      result->meta_path_ = result->project_->GetMetaPath();
      if (result->meta_path_.empty()) {
        result->meta_path_ = metaPath;
      }
      result->package_path_  = packagePath;
      result->workspace_dir_ = workspaceDir;
      result->workspace_lock_ = std::move(workspace_lock);
      result->recent_project_path_ = recentProjectPath;
      result->success_       = true;
    } catch (const std::exception& e) {
      result->success_ = false;
      result->error_   = QString::fromUtf8(e.what());
    } catch (...) {
      result->success_ = false;
      result->error_   = PL_TEXT("Unknown project load error.").Render();
    }

    if (!result->success_ && !workspaceDir.empty()) {
      workspace_lock.Release();
      (void)album_util::CleanupWorkspaceDirectory(workspaceDir);
    }

    if (!self) {
      return;
    }

    QMetaObject::invokeMethod(
        self,
        [self, request_id, result, started_as_preview,
         failed_project_path = recentProjectPath]() mutable {
          if (!self || request_id != self->handler().project_load_request_id()) {
            return;
          }

          auto& ph = self->handler();

          if (!result->success_) {
            // The message is set before the load state changes, so a reader of the load end
            // reads the failure.
            self->SetServiceMessageForCurrentProject(
                ph.project_ ? PL_TEXT("Requested project failed to open: %1", result->error_)
                            : PL_TEXT("Project open failed: %1", result->error_));
            self->SetTaskState(PL_TEXT("Project open failed."), 0, false);
            ph.SetProjectLoadingState(false, {});
            // A load that PreviewProject started reports the failure on the welcome surface,
            // also when the user changed it to kEnter while it ran.
            if (started_as_preview) {
              self->HandlePreviewLoadFailed(failed_project_path, result->error_);
            }
            return;
          }

          // The replaced project's services are retired after the new project is installed.
          auto retired = std::make_shared<RetiredProject>();
          retired->project_                = std::move(ph.project_);
          retired->pipeline_service_       = std::move(ph.pipeline_service_);
          retired->thumbnail_service_      = std::move(ph.thumbnail_service_);
          retired->mask_thumbnail_service_ = std::move(ph.mask_thumbnail_service_);
          retired->import_service_         = std::move(ph.import_service_);
          retired->export_service_         = std::move(ph.export_service_);

          ph.project_               = std::move(result->project_);
          ph.pipeline_service_      = std::move(result->pipeline_);
          ph.thumbnail_service_     = std::move(result->thumbnail_);
          ph.import_service_        = std::move(result->import_);
          ph.export_service_        = std::move(result->export_);
          ph.db_path_               = std::move(result->db_path_);
          ph.meta_path_             = std::move(result->meta_path_);
          ph.project_package_path_  = std::move(result->package_path_);
          ph.project_workspace_dir_ = std::move(result->workspace_dir_);
          retired->workspace_lock_   = std::move(ph.project_workspace_lock_);
          ph.project_workspace_lock_ = std::move(result->workspace_lock_);
          ph.mask_thumbnail_service_ = std::make_shared<alcedo::MaskThumbnailService>();
          ph.recent_project_path_    = result->recent_project_path_.empty()
                                           ? (!ph.project_package_path_.empty()
                                                  ? ph.project_package_path_
                                                  : ph.meta_path_)
                                           : result->recent_project_path_;
          ph.project_overview_       = std::move(result->overview_);
          ph.project_entered_        = ph.load_entry_mode_ == ProjectEntryMode::kEnter;

          if (ph.project_) {
            (void)ph.project_->GetAiSidecarRuntimeService();
          }

          ph.ClearProjectData();
          self->HandleProjectOpened();
          self->SetTaskState(PL_TEXT("No background tasks"), 0, false);

          self->SetServiceState(
              true, ph.project_package_path_.empty()
                        ? PL_TEXT("Loaded project. DB: %1  Meta: %2",
                                  album_util::PathToQString(ph.db_path_),
                                  album_util::PathToQString(ph.meta_path_))
                        : PL_TEXT("Loaded packed project: %1 (DB temp: %2)",
                                  album_util::PathToQString(ph.project_package_path_),
                                  album_util::PathToQString(ph.db_path_)));
          // After the loaded message, so the service message shows the skipped rows (#1526).
          self->ReportDamagedRowsOfOpenedProject();
          if (ph.project_entered_) {
            self->RegisterRecentProject(ph.recent_project_path_);
          }
          emit self->ProjectChanged();
          emit self->projectChanged();
          self->NotifyProjectEntryStateChanged();
          ph.SetProjectLoadingState(false, {});

          if (!result->workspace_to_cleanup_.empty() &&
              result->workspace_to_cleanup_ != ph.project_workspace_dir_) {
            retired->workspace_dir_ = result->workspace_to_cleanup_;
          }
          ph.RetireProject(std::move(retired));
        },
        Qt::QueuedConnection);
  }).detach();

  return true;
}

void ProjectHandler::RetireProject(std::shared_ptr<RetiredProject> retired) {
  if (!retired) {
    return;
  }
  // The sidecar runtime stops on the UI thread (its owner). Everything left runs without it.
  if (retired->project_) {
    retired->project_->StopAiSidecarRuntime();
  }
  project_retirement_thread_.Submit([retired]() {
    // Services first, then the project that owns the database they use. A service another
    // module still holds is destroyed by that module's last release instead.
    retired->import_service_.reset();
    retired->export_service_.reset();
    retired->thumbnail_service_.reset();
    retired->mask_thumbnail_service_.reset();
    retired->pipeline_service_.reset();
    retired->project_.reset();
    retired->workspace_lock_.Release();
    if (!retired->workspace_dir_.empty()) {
      (void)album_util::CleanupWorkspaceDirectory(retired->workspace_dir_);
    }
  });
}

bool ProjectHandler::PurgeUninstalledSemanticModels() {
  if (!project_) {
    return false;
  }
  auto&      semantic = project_->GetStorage()->GetSemanticModelRegistry();
  std::string err;
  const auto  models = semantic.ListModels(&err);
  bool        changed = false;
  for (const auto& model : models) {
    const auto lookup = model.profile_id_.empty() ? model.model_id_ : model.profile_id_;
    if (project_module_.ShouldKeepSemanticModelData(QString::fromStdString(lookup))) {
      continue;  // still installed (or unknown to the catalog) — keep its rows
    }
    // If this was the active model, deleting its SemanticModel row leaves no
    // active row; the runtime child process (if still holding it in memory)
    // self-cleans on the next activation. Nothing queries the runtime with the
    // stale key between now and then.
    if (semantic.PurgeModel(model.model_key_, &err)) {
      changed = true;
    }
  }
  return changed;
}

bool ProjectHandler::PersistCurrentProjectState(QString* error) {
  try {
    if (pipeline_service_) {
      pipeline_service_->Sync();
    }
    if (thumbnail_service_) {
      auto stats = thumbnail_service_->GetDiskCacheStats();
      if (stats.enabled) {
        thumbnail_service_->FlushDiskCacheMetadata();
      }
    }
    if (project_) {
      project_->GetSleeveService()->Sync();
      project_->GetImagePoolService()->SyncWithStorage();
      if (!meta_path_.empty()) {
        project_->SaveProject(meta_path_);
      }
    }
    return true;
  } catch (const std::exception& failure) {
    if (error) *error = QString::fromUtf8(failure.what());
    return false;
  } catch (...) {
    if (error) *error = QStringLiteral("Unknown project save failure.");
    return false;
  }
}

auto ProjectHandler::editor_journal_directory() const -> std::filesystem::path {
  auto root = db_path_.parent_path();
  if (root.empty()) {
    root = project_workspace_dir_;
  }
  if (root.empty()) {
    return {};
  }
  return root / "editor-journal";
}

bool ProjectHandler::PersistProjectForClose(QString* error) {
  if (!project_) {
    return true;
  }
  try {
    if (!project_entered_) {
      if (thumbnail_service_ && thumbnail_service_->GetDiskCacheStats().enabled) {
        thumbnail_service_->FlushDiskCacheMetadata();
      }
      return true;
    }
    if (pipeline_service_) {
      pipeline_service_->Sync();
      // Clean-close Mini-Git garbage collection: delete EditCommit rows that no Version head
      // reaches. An abnormal exit does not run this path.
      (void)pipeline_service_->CollectUnreachableEditCommits();
      // Then delete the AI Mask assets that no remaining commit, checkpoint, root, or journal
      // record refers to.
      (void)pipeline_service_->CollectUnreferencedMaskAssets(editor_journal_directory());
    }
    (void)PurgeUninstalledSemanticModels();
  } catch (const std::exception& e) {
    if (error != nullptr) {
      *error = QString::fromUtf8(e.what());
    }
    return false;
  }
  if (!PersistCurrentProjectState(error)) {
    return false;
  }
  return PackageCurrentProjectFiles(error);
}

void ProjectHandler::CloseProject() {
  if (!project_) {
    return;
  }
  auto retired                     = std::make_shared<RetiredProject>();
  retired->project_                = std::move(project_);
  retired->pipeline_service_       = std::move(pipeline_service_);
  retired->thumbnail_service_      = std::move(thumbnail_service_);
  retired->mask_thumbnail_service_ = std::move(mask_thumbnail_service_);
  retired->import_service_         = std::move(import_service_);
  retired->export_service_         = std::move(export_service_);
  retired->workspace_dir_          = project_workspace_dir_;
  retired->workspace_lock_         = std::move(project_workspace_lock_);
  db_path_.clear();
  meta_path_.clear();
  project_package_path_.clear();
  project_workspace_dir_.clear();
  recent_project_path_.clear();
  project_entered_ = false;
  project_overview_.reset();
  ClearProjectData();
  RetireProject(std::move(retired));
}

namespace {

auto PackageProjectFiles(const std::shared_ptr<ProjectService>& project,
                         const std::filesystem::path&           db_path,
                         const std::filesystem::path&           meta_path,
                         const std::filesystem::path& package_path, QString* errorOut,
                         bool require_current_package = false) -> bool {
  if (!project || db_path.empty() || meta_path.empty() || package_path.empty()) {
    return true;
  }

  auto package_service = project->GetProjectPackageService();
  if (!package_service) {
    if (errorOut) {
      *errorOut = QStringLiteral("Project package service is unavailable.");
    }
    return false;
  }

  std::filesystem::path snapshot_path;
  if (!package_service->BuildTempDbSnapshotPath(&snapshot_path, errorOut)) {
    return false;
  }

  const auto remove_snapshot = qScopeGuard([&snapshot_path] {
    std::error_code ec;
    std::filesystem::remove(snapshot_path, ec);
  });
  if (!package_service->CreateLiveDbSnapshot(project, snapshot_path, errorOut)) {
    return false;
  }
  return require_current_package ? package_service->SaveMaintenanceMarks(package_path, meta_path,
                                                                         snapshot_path, errorOut)
                                 : package_service->SaveProjectPackage(package_path, meta_path,
                                                                       snapshot_path, errorOut);
}

}  // namespace

bool ProjectHandler::PackageCurrentProjectFiles(QString* errorOut) const {
  bool saved = false;
  {
    std::lock_guard lock(*package_mutex_);
    saved = PackageProjectFiles(project_, db_path_, meta_path_, project_package_path_, errorOut);
  }
  if (saved) project_module_.NoteProjectSaved();
  return saved;
}

auto ProjectHandler::MakeSaveAndPackageJob(bool require_current_package) const
    -> std::function<bool(QString*)> {
  return [project = project_, db_path = db_path_, meta_path = meta_path_,
          package_path = project_package_path_, mutex = package_mutex_,
          require_current_package,
          owner = QPointer<ProjectModule>(&project_module_)](QString* errorOut) {
    std::lock_guard lock(*mutex);
    if (!project) {
      return false;
    }
    try {
      if (!meta_path.empty()) {
        project->SaveProject(meta_path);
      }
    } catch (const std::exception& error) {
      if (errorOut) *errorOut = QString::fromUtf8(error.what());
      return false;
    } catch (...) {
      if (errorOut) *errorOut = QStringLiteral("Unknown metadata save failure.");
      return false;
    }
    const bool saved = PackageProjectFiles(project, db_path, meta_path, package_path, errorOut,
                                           require_current_package);
    if (saved && owner)
      QMetaObject::invokeMethod(
          owner,
          [owner] {
            if (owner) owner->NoteProjectSaved();
          },
          Qt::QueuedConnection);
    return saved;
  };
}

auto ProjectHandler::MakeMaintenanceJob(std::shared_ptr<ProjectMaintenancePackage> operation,
                                        std::vector<MaintenanceRemoval>            removals,
                                        std::filesystem::path backup_directory) const
    -> std::function<void()> {
  return [project = project_, path = project_package_path_, mutex = package_mutex_,
          operation = std::move(operation), removals = std::move(removals),
          journal_directory = editor_journal_directory(),
          backup_directory  = std::move(backup_directory)] {
    std::lock_guard lock(*mutex);
    operation->Apply(project, path, removals, journal_directory, backup_directory);
  };
}

auto ProjectHandler::MakeMaintenanceRestoreJob(
    std::shared_ptr<ProjectMaintenancePackage> operation) const -> std::function<void()> {
  return [operation = std::move(operation), mutex = package_mutex_] {
    std::lock_guard lock(*mutex);
    operation->Restore();
  };
}

void ProjectHandler::SetProjectLoadingState(bool loading, const i18n::LocalizedText& message) {
  const i18n::LocalizedText next_message = loading ? message : i18n::LocalizedText{};
  if (project_loading_ == loading &&
      project_loading_message_text_.source_ == next_message.source_ &&
      project_loading_message_text_.args_ == next_message.args_) {
    return;
  }
  project_loading_              = loading;
  project_loading_message_text_ = next_message;
  project_module_.NotifyProjectLoadStateChanged();
}

void ProjectHandler::ClearProjectData() {
  project_module_.ClearProjectUiState();
}

}  // namespace alcedo::ui

#undef PL_TEXT
