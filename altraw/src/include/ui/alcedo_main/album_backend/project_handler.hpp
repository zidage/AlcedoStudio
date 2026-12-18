//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QVariantList>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "app/export_service.hpp"
#include "app/import_service.hpp"
#include "app/mask_thumbnail_service.hpp"
#include "app/pipeline_service.hpp"
#include "app/project_maintenance_package.hpp"
#include "app/project_package_backend.hpp"
#include "app/project_package_writer.hpp"
#include "app/project_recovery_open.hpp"
#include "app/project_service.hpp"
#include "app/thumbnail_service.hpp"
#include "concurrency/thread_pool.hpp"
#include "storage/store/sleeve/element_store.hpp"
#include "ui/alcedo_main/i18n.hpp"

namespace altraw::ui {

class ProjectModule;

/// How the user reaches the project of one load request.
/// - kPreview: the welcome surface stays visible and shows the project overview. The user has
///   not entered the project, so the project has no user changes.
/// - kEnter: the welcome surface closes and the Library shows the project.
enum class ProjectEntryMode : uint8_t { kPreview, kEnter };

/// Owns all back-end services and manages lifetime of a single project.
class ProjectHandler {
 public:
  explicit ProjectHandler(ProjectModule& project_module);

  bool InitializeServices(const std::filesystem::path&       dbPath,
                          const std::filesystem::path&       metaPath,
                          ProjectOpenMode                    openMode,
                          const std::filesystem::path&       packagePath,
                          const std::filesystem::path&       workspaceDir,
                          project_pack::ProjectWorkspaceLock workspaceLock,
                          const std::filesystem::path&       recentProjectPath,
                          ProjectEntryMode                   entryMode);
  // Opens the packed project at @p packagePath: the loader thread unpacks it into
  // @p workspaceDir (created by the caller) and then starts the services as
  // InitializeServices does for an existing project.
  //
  // Both take the owner lock of @p workspaceDir. The handler keeps it while the project uses
  // the workspace and releases it before the workspace is removed. When the call returns false,
  // the lock is already released, so the caller can remove the workspace.
  // With @p persistPrevious false, the old workspace is replaced without saving it, but only
  // after the replacement has loaded successfully.
  bool               OpenPackedProject(const std::filesystem::path&       packagePath,
                                       const std::filesystem::path&       workspaceDir,
                                       project_pack::ProjectWorkspaceLock workspaceLock,
                                       const QString& projectName, ProjectEntryMode entryMode,
                                       bool persistPrevious = true,
                                       ProjectRecoveryOpenRequest recovery = {});
  /// Enters the previewed project. UI thread only.
  /// - Loaded, unentered project and no running load: sets the entered state and registers the
  ///   recent entry.
  /// - Running kPreview load: changes the load to kEnter; the completion enters the project.
  /// Returns false and changes nothing in every other state.
  bool RequestEnterLoadedProject();
  bool PersistCurrentProjectState(QString* error = nullptr);
  /// Queue an explicit or final save on the writer. Completion runs on the writer thread.
  /// A final save for an unentered project only flushes its thumbnail cache.
  void RequestSave(bool closing, ProjectPackageWriter::Completion completion);
  /// Final save for teardown paths that have already stopped the editor and mount scans.
  bool PersistProjectForClose(QString* error);
  /// Closes the loaded project without saving it: clears the project UI state and the project
  /// paths, and retires the services and the unpacked workspace. Call PersistProjectForClose
  /// first to keep the changes. Does nothing when no project is loaded. UI thread only.
  void CloseProject(bool discard_recovery = false);
  /// Transfer ownership to shutdown, which retires the workspace after closing the database.
  auto               TakeWorkspaceOwnerAfterFinalSave() -> project_pack::ProjectWorkspaceLock;
  bool PackageCurrentProjectFiles(QString* errorOut = nullptr) const;
  /// Existing immediate callers can await the runtime writer from their own worker or UI
  /// entry point. Maintenance can require that the package checksum still matches.
  [[nodiscard]] auto MakeSaveAndPackageJob(bool require_current_package = false) const
      -> std::function<bool(QString*)>;
  /// Capture only owner references and explicit removals for one maintenance package job.
  /// The worker shares package write exclusion with all normal saves. No history cleanup.
  auto MakeMaintenanceJob(std::shared_ptr<ProjectMaintenancePackage> operation,
                          std::vector<MaintenanceRemoval>            removals,
                          std::filesystem::path backup_directory) const -> std::function<void()>;
  /// Restoration shares the same write exclusion and requires the installed digest.
  auto MakeMaintenanceRestoreJob(std::shared_ptr<ProjectMaintenancePackage> operation) const
      -> std::function<void()>;
  void SetProjectLoadingState(bool loading, const i18n::LocalizedText& message);
  void ClearProjectData();

  // Drops DuckDB embeddings/labels/prototypes and the SemanticModel registry row
  // for every registered model whose profile is no longer installed locally.
  // Keeps rows for still-installed models (so switching back stays free) and for
  // profiles absent from the catalog (install state indeterminate). Returns true
  // if any rows were purged.
  bool PurgeUninstalledSemanticModels();

  [[nodiscard]] auto project() const -> const std::shared_ptr<ProjectService>& { return project_; }
  [[nodiscard]] auto pipeline_service() const -> const std::shared_ptr<PipelineMgmtService>& {
    return pipeline_service_;
  }
  [[nodiscard]] auto thumbnail_service() const -> const std::shared_ptr<ThumbnailService>& {
    return thumbnail_service_;
  }
  [[nodiscard]] auto mask_thumbnail_service() const
      -> const std::shared_ptr<MaskThumbnailService>& {
    return mask_thumbnail_service_;
  }
  [[nodiscard]] auto import_service() const -> ImportServiceImpl* { return import_service_.get(); }
  [[nodiscard]] auto export_service() const -> const std::shared_ptr<ExportService>& {
    return export_service_;
  }

  [[nodiscard]] auto db_path() const -> const std::filesystem::path& { return db_path_; }
  [[nodiscard]] auto meta_path() const -> const std::filesystem::path& { return meta_path_; }
  [[nodiscard]] auto package_path() const -> const std::filesystem::path& {
    return project_package_path_;
  }
  [[nodiscard]] auto workspace_dir() const -> const std::filesystem::path& {
    return project_workspace_dir_;
  }
  /// Directory of the editor Mini-Git journals (`image-<id>.mini-git.wal`): `editor-journal`
  /// beside the runtime database, else in the workspace directory. Empty without either path.
  [[nodiscard]] auto editor_journal_directory() const -> std::filesystem::path;
  [[nodiscard]] bool project_loading() const { return project_loading_; }
  [[nodiscard]] auto project_loading_message() const -> QString {
    return project_loading_message_text_.Render();
  }
  [[nodiscard]] auto project_load_request_id() const -> uint64_t {
    return project_load_request_id_;
  }
  /// True when the user entered the loaded project. False for a preview and with no project.
  [[nodiscard]] bool project_entered() const { return project_entered_; }
  /// Entry mode of the running load, or of the last load when no load runs.
  [[nodiscard]] auto load_entry_mode() const -> ProjectEntryMode { return load_entry_mode_; }
  /// Overview counts of the loaded project, read on the loader thread at load time. The value
  /// stays valid while the project is not entered because no user edit can run in that state.
  [[nodiscard]] auto project_overview() const -> const std::optional<ProjectOverviewCounts>& {
    return project_overview_;
  }
  /// Path that the recent-project list uses for the loaded project.
  [[nodiscard]] auto recent_project_path() const -> const std::filesystem::path& {
    return recent_project_path_;
  }

 private:
  enum class SavePreparation { kSave, kClose, kPreview };
  /// Capture owner references and settle their writes before the writer copies the database.
  auto MakeSavePreparation(SavePreparation preparation) const -> ProjectPackageWriter::Prepare;

  /// Services of a project that a load replaced, and its unpacked workspace to remove.
  struct RetiredProject {
    project_pack::ProjectWorkspaceLock    workspace_lock_{};
    bool                                  preserve_recovery_ = false;
    std::shared_ptr<ProjectPackageWriter> package_writer_{};
    std::shared_ptr<ProjectService>       project_{};
    std::shared_ptr<PipelineMgmtService>  pipeline_service_{};
    std::shared_ptr<ThumbnailService>     thumbnail_service_{};
    std::shared_ptr<MaskThumbnailService> mask_thumbnail_service_{};
    std::unique_ptr<ImportServiceImpl>    import_service_{};
    std::shared_ptr<ExportService>        export_service_{};
    std::filesystem::path                 workspace_dir_{};
  };

  /// Stop @p retired's AI sidecar on this (UI) thread, then destroy its services and remove its
  /// workspace on project_retirement_thread_.
  void RetireProject(std::shared_ptr<RetiredProject> retired);

  // Shared by InitializeServices and OpenPackedProject. With @p unpackProjectName, the loader
  // thread first unpacks @p packagePath into @p workspaceDir and opens the unpacked files
  // instead of @p dbPath and @p metaPath.
  bool StartProjectLoad(const std::filesystem::path& dbPath, const std::filesystem::path& metaPath,
                        ProjectOpenMode openMode, const std::filesystem::path& packagePath,
                        const std::filesystem::path&       workspaceDir,
                        project_pack::ProjectWorkspaceLock workspaceLock,
                        const std::filesystem::path&       recentProjectPath,
                        std::optional<QString> unpackProjectName, ProjectEntryMode entryMode,
                        bool persistPrevious, ProjectRecoveryOpenRequest recovery = {});

  ProjectModule& project_module_;

  // Keep ownership through destruction of the services that use the working database.
  project_pack::ProjectWorkspaceLock      project_workspace_lock_{};

  std::shared_ptr<ProjectService>         project_{};
  std::shared_ptr<PipelineMgmtService>    pipeline_service_{};
  std::shared_ptr<ThumbnailService>       thumbnail_service_{};
  std::shared_ptr<MaskThumbnailService>   mask_thumbnail_service_{};
  std::unique_ptr<ImportServiceImpl>      import_service_{};
  std::shared_ptr<ExportService>          export_service_{};

  std::filesystem::path db_path_{};
  std::filesystem::path meta_path_{};
  std::filesystem::path project_package_path_{};
  std::filesystem::path project_workspace_dir_{};
  std::filesystem::path recent_project_path_{};
  std::shared_ptr<ProjectPackageWriter> package_writer_{};
  // Maintenance restore can run after the writer and its project were retired.

  bool                project_loading_ = false;
  i18n::LocalizedText project_loading_message_text_{};
  uint64_t            project_load_request_id_ = 0;
  // Written on the UI thread only: at load start, at load completion, and in
  // RequestEnterLoadedProject.
  bool                                 project_entered_ = false;
  ProjectEntryMode                     load_entry_mode_ = ProjectEntryMode::kEnter;
  std::optional<ProjectOverviewCounts> project_overview_{};

  /// Destroys the services of a project replaced by a load (closing its database and stopping
  /// its workers) and then removes its unpacked workspace, off the UI thread: both scale with
  /// the project size and ran on the UI thread after every Welcome preview switch. The AI
  /// sidecar is stopped on the UI thread before the handoff, so a retirement never waits for
  /// the UI thread and the destructor can drain this pool from it. Declared last: destroyed
  /// first.
  ThreadPool project_retirement_thread_{1};
};

}  // namespace altraw::ui
