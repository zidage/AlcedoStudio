//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/project_handler.hpp"

#include <QMetaObject>
#include <QPointer>
#include <exception>
#include <future>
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

namespace altraw::ui {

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
                                       bool persistPrevious, ProjectRecoveryOpenRequest recovery) {
  if (!persistPrevious && recovery.mode == ProjectRecoveryOpenMode::kDetect) {
    recovery.mode = ProjectRecoveryOpenMode::kOpenSaved;
  }
  return StartProjectLoad({}, {}, ProjectOpenMode::kLoadExisting, packagePath, workspaceDir,
                          std::move(workspaceLock), packagePath, projectName, entryMode,
                          persistPrevious, std::move(recovery));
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
  if (!project_ || project_entered_ || project_module_.project_save_pending()) {
    return false;
  }
  try {
    RegisterProjectRecovery(*project_, project_package_path_);
  } catch (const std::exception& error) {
    project_module_.SetServiceMessageForCurrentProject(
        PL_TEXT("Cannot prepare project recovery: %1", QString::fromUtf8(error.what())));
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
    ProjectEntryMode entryMode, bool persistPrevious, ProjectRecoveryOpenRequest recovery) {
  if (project_loading_) {
    project_module_.SetServiceMessageForCurrentProject(PL_TEXT("A project load is already in progress."));
    return false;
  }

  const QString switch_block_reason = project_module_.ProjectSwitchBlockReason();
  if (!switch_block_reason.isEmpty()) {
    project_module_.SetServiceMessageForCurrentProject(PL_TEXT("%1", switch_block_reason));
    return false;
  }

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

  // Wait for the editor and mount worker before any departing-project capture. The loader
  // can wait on these futures without holding the writer needed by a completing mount batch.
  auto editor_checkpoint = std::make_shared<std::promise<QString>>();
  auto editor_finished = editor_checkpoint->get_future();
  project_module_.SettleEditorSession(
      [editor_checkpoint](QString error) { editor_checkpoint->set_value(std::move(error)); });
  auto mount_scan_worker_ended = project_module_.BeginStopMountScans();

  auto old_writer = package_writer_;
  auto old_workspace = project_workspace_dir_;
  const bool save_previous = persistPrevious && project_entered_;
  const bool preserve_previous       = !save_previous && project_ && project_->GetRecoveryStore();
  auto prepare_previous = MakeSavePreparation(
      save_previous ? SavePreparation::kSave : SavePreparation::kPreview);

  QPointer<ProjectModule> self(&project_module_);
  std::thread([self, request_id, editor_finished = std::move(editor_finished),
               mount_scan_worker_ended = std::move(mount_scan_worker_ended),
               old_writer = std::move(old_writer), old_workspace = std::move(old_workspace),
               prepare_previous = std::move(prepare_previous), save_previous, preserve_previous,
               persistPrevious, started_as_preview = entryMode == ProjectEntryMode::kPreview,
               dbPath = std::filesystem::path(dbPath), metaPath = std::filesystem::path(metaPath),
               packagePath, workspaceDir, workspace_lock = std::move(workspaceLock),
               recentProjectPath, openMode, accelerator_preference,
               lut_resources     = std::move(lut_resources),
               unpackProjectName = std::move(unpackProjectName),
               recovery          = std::move(recovery)]() mutable {
    struct LoadResult {
      project_pack::ProjectWorkspaceLock      workspace_lock_{};
      bool                                    success_ = false;
      QString                                 error_{};
      std::shared_ptr<ProjectService>         project_{};
      std::shared_ptr<ProjectPackageWriter>   package_writer_{};
      std::shared_ptr<PipelineMgmtService>    pipeline_{};
      std::shared_ptr<ThumbnailService>       thumbnail_{};
      std::unique_ptr<ImportServiceImpl>      import_{};
      std::shared_ptr<ExportService>          export_{};
      std::filesystem::path                   db_path_{};
      std::filesystem::path                   meta_path_{};
      std::filesystem::path                   package_path_{};
      std::filesystem::path                   workspace_dir_{};
      std::filesystem::path                   recent_project_path_{};
      std::filesystem::path                   workspace_to_cleanup_{};
      ProjectOverviewCounts                   overview_{};
      std::vector<ProjectRecoveryEntry>       recovery_choices_;
      std::shared_ptr<ProjectRecoveryStore>   copied_recovery_;
    };

    auto result = std::make_shared<LoadResult>();

    try {
      const auto editor_error = editor_finished.get();
      if (mount_scan_worker_ended.valid()) {
        mount_scan_worker_ended.wait();
      }
      if (!editor_error.isEmpty()) {
        throw std::runtime_error(editor_error.toStdString());
      }
      if (old_writer) {
        const auto save = old_writer->SaveAndWait(
            save_previous ? ProjectPackageWriter::Publication::kReplace
                          : ProjectPackageWriter::Publication::kSkip,
            std::move(prepare_previous));
        if (!save.succeeded()) {
          throw std::runtime_error(save.error.toStdString());
        }
      }

      old_writer.reset();
      result->workspace_to_cleanup_ = old_workspace;

      auto activated_package = packagePath;
      auto active_workspace         = workspaceDir;
      if (unpackProjectName) {
        auto opened = OpenProjectWithRecovery(ProjectRecoveryStore::DefaultRoot(), packagePath,
                                              workspaceDir, *unpackProjectName, recovery);
        if (!opened.choices.empty()) {
          result->recovery_choices_ = std::move(opened.choices);
          throw std::runtime_error(opened.recovery_error.toStdString());
        }
        result->project_ = std::move(opened.project);
        activated_package = std::move(opened.package);
        result->copied_recovery_ = std::move(opened.copied_from);
        if (opened.recovered_owner.held()) {
          ProjectRecoveryStore::RetireWorkspace(workspaceDir, std::move(workspace_lock));
          active_workspace        = result->project_->GetDBPath().parent_path();
          result->workspace_lock_ = std::move(opened.recovered_owner);
        }
      } else {
        result->project_ = std::make_shared<ProjectService>(dbPath, metaPath, openMode);
      }
      result->pipeline_             = std::make_shared<PipelineMgmtService>(
          result->project_->GetStorage(), accelerator_preference, lut_resources);
      qCInfo(altraw::diag::appLog, "pipeline.accelerator backend=%s source=active-editor-backend",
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
      result->package_path_  = activated_package;
      result->package_writer_ = std::make_shared<ProjectPackageWriter>(
          result->project_, result->meta_path_, result->package_path_);
      if (!started_as_preview) {
        RegisterProjectRecovery(*result->project_, activated_package);
      }
      result->workspace_dir_ = std::move(active_workspace);
      if (workspace_lock.held()) result->workspace_lock_ = std::move(workspace_lock);
      result->recent_project_path_ = result->copied_recovery_ ? activated_package : recentProjectPath;
      result->success_       = true;
    } catch (const std::exception& e) {
      result->success_ = false;
      result->error_   = QString::fromUtf8(e.what());
    } catch (...) {
      result->success_ = false;
      result->error_   = PL_TEXT("Unknown project load error.").Render();
    }

    if (!result->success_) {
      result->package_writer_.reset();
      result->import_.reset();
      result->export_.reset();
      result->thumbnail_.reset();
      result->pipeline_.reset();
      result->project_.reset();
      ProjectRecoveryStore::RetireWorkspace(workspaceDir, std::move(workspace_lock));
    }

    if (!self) {
      return;
    }

    QMetaObject::invokeMethod(
        self,
        [self, request_id, result, started_as_preview, packagePath, persistPrevious,
         preserve_previous,
         recovery_selected   = recovery.mode != ProjectRecoveryOpenMode::kDetect && persistPrevious,
         failed_project_path = recentProjectPath]() mutable {
          if (!self || request_id != self->handler().project_load_request_id()) {
            return;
          }

          auto& ph = self->handler();

          if (!result->recovery_choices_.empty()) {
            self->SetServiceMessageForCurrentProject(PL_TEXT("Choose how to open the project recovery."));
            ph.SetProjectLoadingState(false, {});
            self->OfferProjectRecovery(packagePath, ph.load_entry_mode_, persistPrevious,
                                       std::move(result->recovery_choices_), result->error_);
            return;
          }
          if (!result->success_) {
            // The message is set before the load state changes, so a reader of the load end
            // reads the failure.
            self->SetServiceMessageForCurrentProject(
                ph.project_ ? PL_TEXT("Requested project failed to open: %1", result->error_)
                            : PL_TEXT("Project open failed: %1", result->error_));
            self->SetTaskState(PL_TEXT("Project open failed."), 0, false);
            ph.SetProjectLoadingState(false, {});
            if (recovery_selected) {
              self->ReportProjectRecoveryFailure(result->error_);
            }
            // A load that PreviewProject started reports the failure on the welcome surface,
            // also when the user changed it to kEnter while it ran.
            if (started_as_preview) {
              self->HandlePreviewLoadFailed(failed_project_path, result->error_);
            }
            return;
          }

          // The replaced project's services are retired after the new project is installed.
          auto retired = std::make_shared<RetiredProject>();
          retired->preserve_recovery_      = preserve_previous;
          retired->package_writer_         = std::move(ph.package_writer_);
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
          ph.package_writer_        = std::move(result->package_writer_);
          retired->workspace_lock_   = std::move(ph.project_workspace_lock_);
          ph.project_workspace_lock_ = std::move(result->workspace_lock_);
          ph.mask_thumbnail_service_ = std::make_shared<altraw::MaskThumbnailService>();
          ph.recent_project_path_    = result->recent_project_path_.empty()
                                           ? (!ph.project_package_path_.empty()
                                                  ? ph.project_package_path_
                                                  : ph.meta_path_)
                                           : result->recent_project_path_;
          ph.project_overview_       = std::move(result->overview_);
          // The user can request entry while a provisional preview is being loaded.
          const bool enter_after_preview =
              started_as_preview && ph.load_entry_mode_ == ProjectEntryMode::kEnter;
          ph.project_entered_ =
              !started_as_preview && ph.load_entry_mode_ == ProjectEntryMode::kEnter;

          if (ph.project_) {
            (void)ph.project_->GetAiSidecarRuntimeService();
          }

          ph.ClearProjectData();
          self->CancelProjectRecovery();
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
          if (enter_after_preview) (void)ph.RequestEnterLoadedProject();

          if (!result->workspace_to_cleanup_.empty() &&
              result->workspace_to_cleanup_ != ph.project_workspace_dir_) {
            retired->workspace_dir_ = result->workspace_to_cleanup_;
          }
          ph.RetireProject(std::move(retired));
          if (auto copied = std::move(result->copied_recovery_)) {
            ph.project_retirement_thread_.Submit([copied] {
              try {
                copied->Retire();
              } catch (const std::exception& error) {
                qCWarning(altraw::diag::appLog) << error.what();
              }
            });
          }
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
    if (retired->package_writer_) {
      retired->package_writer_->Stop();
      retired->package_writer_.reset();
    }
    retired->import_service_.reset();
    retired->export_service_.reset();
    retired->thumbnail_service_.reset();
    retired->mask_thumbnail_service_.reset();
    retired->pipeline_service_.reset();
    const std::weak_ptr<Storage> storage =
        retired->project_ ? retired->project_->GetStorage() : std::shared_ptr<Storage>{};
    retired->project_.reset();
    if (!retired->preserve_recovery_ && storage.expired()) {
      ProjectRecoveryStore::RetireWorkspace(retired->workspace_dir_,
                                            std::move(retired->workspace_lock_));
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

auto ProjectHandler::MakeSavePreparation(SavePreparation preparation) const
    -> ProjectPackageWriter::Prepare {
  return [project = project_, pipeline = pipeline_service_, thumbnail = thumbnail_service_,
          journal = editor_journal_directory(), preparation] {
    if (preparation != SavePreparation::kPreview && pipeline) {
      pipeline->Sync();
      if (preparation == SavePreparation::kClose) {
        (void)pipeline->CollectUnreachableEditCommits();
        (void)pipeline->CollectUnreferencedMaskAssets(journal);
      }
    }
    if (thumbnail && thumbnail->GetDiskCacheStats().enabled) {
      thumbnail->FlushDiskCacheMetadata();
    }
    if (preparation == SavePreparation::kPreview) {
      return;
    }
    const auto library = project->GetSleeveService()->Sync();
    if (!library.success_) {
      throw std::runtime_error(library.message_);
    }
    const auto images = project->GetImagePoolService()->SyncWithStorage();
    if (!images.failed_images_.empty()) {
      throw std::runtime_error(images.failed_images_.front().message_);
    }
  };
}

void ProjectHandler::RequestSave(bool closing, ProjectPackageWriter::Completion completion) {
  const bool preview = closing && !project_entered_;
  const auto publication = preview ? ProjectPackageWriter::Publication::kSkip
                                   : ProjectPackageWriter::Publication::kReplace;
  const auto prepare = preview ? SavePreparation::kPreview
                               : (closing ? SavePreparation::kClose : SavePreparation::kSave);
  package_writer_->RequestSave(publication, MakeSavePreparation(prepare), std::move(completion));
}

bool ProjectHandler::PersistProjectForClose(QString* error) {
  if (!package_writer_) {
    return true;
  }
  if (project_entered_) {
    (void)PurgeUninstalledSemanticModels();
  }
  const auto result = package_writer_->SaveAndWait(
      project_entered_ ? ProjectPackageWriter::Publication::kReplace
                       : ProjectPackageWriter::Publication::kSkip,
      MakeSavePreparation(project_entered_ ? SavePreparation::kClose : SavePreparation::kPreview));
  if (error) {
    *error = result.error;
  }
  return result.succeeded();
}

auto ProjectHandler::TakeWorkspaceOwnerAfterFinalSave() -> project_pack::ProjectWorkspaceLock {
  if (!project_entered_ && project_ && project_->GetRecoveryStore()) return {};
  return std::move(project_workspace_lock_);
}

void ProjectHandler::CloseProject(bool discard_recovery) {
  if (!project_) {
    return;
  }
  auto retired                     = std::make_shared<RetiredProject>();
  retired->preserve_recovery_ =
      !discard_recovery && !project_entered_ && project_->GetRecoveryStore();
  retired->package_writer_         = std::move(package_writer_);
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

bool ProjectHandler::PackageCurrentProjectFiles(QString* errorOut) const {
  return project_package_path_.empty() || MakeSaveAndPackageJob()(errorOut);
}

auto ProjectHandler::MakeSaveAndPackageJob(bool require_current_package) const
    -> std::function<bool(QString*)> {
  return [writer = std::weak_ptr(package_writer_), require_current_package,
          owner = QPointer<ProjectModule>(&project_module_)](QString* errorOut) {
    const auto active = writer.lock();
    if (!active) {
      return false;
    }
    const auto result = active->SaveAndWait(
        require_current_package ? ProjectPackageWriter::Publication::kRequireCurrent
                                : ProjectPackageWriter::Publication::kReplace,
        {}, [owner, writer] {
          if (owner) {
            QMetaObject::invokeMethod(
                owner,
                [owner, writer] {
                  if (const auto current = writer.lock();
                      owner && current && current == owner->handler().package_writer_) {
                    owner->NoteProjectSaved();
                  }
                },
                Qt::QueuedConnection);
          }
        });
    if (result.package_conflict) {
      std::rethrow_exception(result.package_conflict);
    }
    if (errorOut) {
      *errorOut = result.error;
    }
    return result.succeeded();
  };
}

auto ProjectHandler::MakeMaintenanceJob(std::shared_ptr<ProjectMaintenancePackage> operation,
                                        std::vector<MaintenanceRemoval>            removals,
                                        std::filesystem::path backup_directory) const
    -> std::function<void()> {
  return [project = project_, path = project_package_path_, operation = std::move(operation),
          removals = std::move(removals), journal_directory = editor_journal_directory(),
          backup_directory = std::move(backup_directory)] {
    operation->Apply(project, path, removals, journal_directory, backup_directory);
  };
}

auto ProjectHandler::MakeMaintenanceRestoreJob(
    std::shared_ptr<ProjectMaintenancePackage> operation) const -> std::function<void()> {
  return [operation = std::move(operation)] { operation->Restore(); };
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

}  // namespace altraw::ui

#undef PL_TEXT
