//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "app/export_service.hpp"
#include "app/import_service.hpp"
#include "type/supported_file_type.hpp"
#include "ui/alcedo_main/album_backend/album_types.hpp"
#include "ui/alcedo_main/album_backend/editor_gpu_resource_release.hpp"
#include "ui/alcedo_main/album_backend/error_record_service.hpp"
#include "ui/alcedo_main/album_backend/folder_import_scan_model.hpp"
#include "ui/alcedo_main/album_backend/interaction_policy_controller.hpp"
#include "ui/alcedo_main/album_backend/mount_scan_coordinator.hpp"
#include "ui/alcedo_main/album_backend/nikon_he_recovery_types.hpp"
#include "ui/alcedo_main/i18n.hpp"

namespace alcedo::ui {

class FolderController;
class LibraryModule;
class NikonHeRecoveryController;
class ProjectModule;
class SemanticGenerationController;
class StatsEngine;
class IUiStatusSink;

/**
 * @brief The exportItemStatuses value of a finished export task: `succeeded`; `missing` when its
 *        photo or source file is gone (#1018); `ai_denoise` when @p message holds an AI Denoise
 *        render error (ParseAiDenoiseRenderError, integration plan DN8); `failed` otherwise.
 */
[[nodiscard]] auto ExportItemStatusOf(bool succeeded, bool source_missing, std::string_view message)
    -> QString;

/// Handles file import and image export workflows.
class ImportExportHandler final : public QObject {
  Q_OBJECT
  Q_PROPERTY(QString defaultExportFolder READ DefaultExportFolder CONSTANT)
  /// Every import extension as space-separated `*.ext` patterns, for the file dialog filter.
  Q_PROPERTY(QString supportedImportPatterns READ SupportedImportPatterns CONSTANT)
  Q_PROPERTY(FolderImportScanModel* folderScan READ FolderScan CONSTANT)
  Q_PROPERTY(bool importRunning READ ImportRunning NOTIFY ImportStateChanged)
  /// "preparing" while the import service registers the files, "reading" while metadata is read,
  /// "finalizing" while the result is written to the project; empty when no import runs.
  Q_PROPERTY(QString importPhase READ ImportPhase NOTIFY ImportStateChanged)
  Q_PROPERTY(int importTotal READ ImportTotal NOTIFY ImportStateChanged)
  Q_PROPERTY(int importPrepared READ ImportPrepared NOTIFY ImportStateChanged)
  Q_PROPERTY(int importCompleted READ ImportCompleted NOTIFY ImportStateChanged)
  Q_PROPERTY(int importFailed READ ImportFailed NOTIFY ImportStateChanged)
  Q_PROPERTY(int importDuplicates READ ImportDuplicates NOTIFY ImportStateChanged)
  /// Subset of importFailed: files that are not a supported RAW or raster image.
  Q_PROPERTY(int importUnsupported READ ImportUnsupported NOTIFY ImportStateChanged)
  /// Subset of importFailed: supported files whose type was not selected for the import.
  Q_PROPERTY(int importExcluded READ ImportExcluded NOTIFY ImportStateChanged)
  /// True from CancelImport until the import ends: files already being read finish and the
  /// photos imported so far are saved, while queued files are skipped.
  Q_PROPERTY(bool importCanceling READ ImportCanceling NOTIFY ImportStateChanged)
  /// Subset of importFailed: files left unread because the import was canceled.
  Q_PROPERTY(int importCanceled READ ImportCanceled NOTIFY ImportStateChanged)
  /// The files of the last user import that are already in a mounted folder (#1016, decision
  /// D10): the import leaves them to the scan of that folder. Set each time an import starts,
  /// also when it leaves every file and so does not run.
  Q_PROPERTY(int importLeftToMounts READ ImportLeftToMounts NOTIFY ImportStateChanged)
  /// Subsets of importTotal, importCompleted and importFailed: files with a RAW extension. The
  /// import dialog draws one ring for these files and one for the other files.
  Q_PROPERTY(int importRawTotal READ ImportRawTotal NOTIFY ImportStateChanged)
  Q_PROPERTY(int importRawCompleted READ ImportRawCompleted NOTIFY ImportStateChanged)
  Q_PROPERTY(int importRawFailed READ ImportRawFailed NOTIFY ImportStateChanged)
  Q_PROPERTY(int importRawDuplicates READ ImportRawDuplicates NOTIFY ImportStateChanged)
  Q_PROPERTY(QString importStatus READ ImportStatus NOTIFY ImportStateChanged)
  Q_PROPERTY(bool exportInFlight READ ExportInFlight NOTIFY ExportStateChanged)
  Q_PROPERTY(QString exportStatus READ ExportStatus NOTIFY ExportStateChanged)
  Q_PROPERTY(QVariantMap exportItemStatuses READ ExportItemStatuses NOTIFY ExportStateChanged)
  /// The error record of each photo of the last run that failed, keyed like exportItemStatuses
  /// (ErrorRecordVariant of ExportErrorRecord, #1304). The queue row shows it.
  Q_PROPERTY(QVariantMap exportItemErrors READ ExportItemErrors NOTIFY ExportStateChanged)
  Q_PROPERTY(int exportTotal READ ExportTotal NOTIFY ExportStateChanged)
  Q_PROPERTY(int exportCompleted READ ExportCompleted NOTIFY ExportStateChanged)
  Q_PROPERTY(int exportSucceeded READ ExportSucceeded NOTIFY ExportStateChanged)
  Q_PROPERTY(int exportFailed READ ExportFailed NOTIFY ExportStateChanged)
  Q_PROPERTY(int exportSkipped READ ExportSkipped NOTIFY ExportStateChanged)

 public:
  ImportExportHandler(ProjectModule* project, LibraryModule* library, FolderController* folders,
                      IUiStatusSink* status, QObject* parent = nullptr);
  ~ImportExportHandler() override;

  void                    BindCollaborators(StatsEngine* stats, NikonHeRecoveryController* nikon,
                                            SemanticGenerationController* semantic);

  /// The policy whose agent control refuses the user imports (StartImport, StartImportToFolder,
  /// StartFolderImportAsUser, StartFolderImportToFolderAsUser). Null refuses nothing.
  void                    SetInteractionPolicy(InteractionPolicyController* interaction_policy);
  /// The editor GPU resources each export releases before it renders. Empty releases nothing.
  /// Editor GPU release of the export holder. `release` runs after the export queue is built and
  /// before the export renders; `resume` runs once when that export ends: completed, every image
  /// failed, or the release failed.
  void                    SetExportGpuResourceRelease(EditorGpuResourceReleaseHooks release);
  /**
   * @brief The mount scans of the project (#1016). Each user import holds them from its start to
   *        the end of its finalize step and starts its job when no scan worker writes the
   *        project. A file that the scan of a mount lists (IsPathOfAMountScan) is left to that
   *        scan. Null holds nothing.
   */
  void                    BindMountScans(MountScanCoordinator* mount_scans);

  /// The user import of the Import Images dialog into the current folder: the regular files of
  /// @p fileUrlsOrPaths, every import category allowed. Refused while an automation agent holds
  /// control.
  Q_INVOKABLE void        StartImport(const QStringList& fileUrlsOrPaths);
  /// The files-only Library drop (issue #757): StartImport into the folder row @p folderUiId
  /// (0 = the root collection) instead of the current folder.
  Q_INVOKABLE void        StartImportToFolder(const QStringList& fileUrlsOrPaths, int folderUiId);
  /// True when at least one entry of a drop is a folder; such a drop opens the folder import
  /// dialog (folderScan.StartSources) instead of StartImportToFolder.
  Q_INVOKABLE bool        DropHoldsFolder(const QStringList& fileUrlsOrPaths) const;
  /// Import the files of the finished folder scan (folderScan) into the current folder. Shared
  /// operation of the UI and the automation commands.
  Q_INVOKABLE void        StartFolderImport();
  /// The user folder import of the folder import dialog: StartFolderImport, refused while an
  /// automation agent holds control.
  Q_INVOKABLE void        StartFolderImportAsUser();
  /// The confirm action of a Library drop that holds a folder: StartFolderImportAsUser into the
  /// folder row @p folderUiId (0 = the root collection).
  Q_INVOKABLE void        StartFolderImportToFolderAsUser(int folderUiId);
  /// Import Folder with a remembered choice (#1078): scan @p folderUrlOrPath with the stored type
  /// selection of folderScan, then StartFolderImportToFolderAsUser into the folder row
  /// @p folderUiId, without the dialog. A later Start or Cancel of folderScan drops the pending
  /// import. The import stays bound to the open project and to the collection element of the
  /// row at the call (#1086): a tree reload finds that collection again, and a project switch or
  /// a delete of that collection drops the pending import.
  Q_INVOKABLE void StartFolderImportOfFolderAsUser(const QString& folderUrlOrPath, int folderUiId);
  Q_INVOKABLE void        CancelImport();
  Q_INVOKABLE void        StartExport(const QString& outputDirUrlOrPath);
  Q_INVOKABLE void        StartExportWithOptions(const QString& outputDirUrlOrPath,
                                                 const QString& formatName, const QString& hdrExportMode,
                                                 bool resizeEnabled, int maxLengthSide, int quality,
                                                 int bitDepth, int pngCompressionLevel,
                                                 const QString& tiffCompression);
  Q_INVOKABLE void        StartExportWithOptionsForTargets(
             const QString& outputDirUrlOrPath, const QString& formatName, const QString& hdrExportMode,
             bool resizeEnabled, int maxLengthSide, int quality, int bitDepth, int pngCompressionLevel,
             const QString& tiffCompression, const QVariantList& targetEntries);
  Q_INVOKABLE void StartExportWithSplitOptionsForTargets(
      const QString& outputDirUrlOrPath, bool sdrResizeEnabled, int sdrMaxLengthSide,
      int ultraHdrMaxLengthSide, const QString& sdrFormatName, int sdrQuality, int sdrBitDepth,
      int sdrPngCompressionLevel, const QString& sdrTiffCompression, int ultraHdrQuality,
      bool ultraHdrDitherEnabled, const QVariantList& targetEntries);
  Q_INVOKABLE void StartExportWithRecipeOptionsForTargets(
      const QString& outputDirUrlOrPath, bool sdrResizeEnabled, int sdrMaxLengthSide,
      int ultraHdrMaxLengthSide, const QString& sdrFormatName, int sdrQuality, int sdrBitDepth,
      int sdrPngCompressionLevel, const QString& sdrTiffCompression, int ultraHdrQuality,
      bool ultraHdrDitherEnabled, const QVariantMap& recipeOptions,
      const QVariantList& targetEntries);
  Q_INVOKABLE void         ResetExportState();
  Q_INVOKABLE bool         CanUseHdrExportForTargets(const QVariantList& targetEntries) const;
  /// Remembered export folder as a local path. Falls back to defaultExportFolder when nothing is
  /// stored or the stored folder no longer exists.
  Q_INVOKABLE QString      LoadExportFolder() const;
  /// Stores the export folder (URL or local path) and returns it as a local path. Returns an empty
  /// string and stores nothing when the input is empty.
  Q_INVOKABLE QString      SaveExportFolder(const QString& folderUrlOrPath);
  /// File URL of the folder for the folder dialog. Uses the remembered folder when the input is
  /// empty or does not exist.
  Q_INVOKABLE QUrl         ExportFolderUrl(const QString& folderUrlOrPath) const;

  /// `*.ext` patterns of every import category: the RAW extensions (kRawExtensions), then the
  /// raster extensions (kRasterImportExtensions). A file dialog filter ignores case on Windows
  /// and macOS.
  [[nodiscard]] static auto SupportedImportNameFilters() -> QStringList;
  [[nodiscard]] static auto SupportedImportPatterns() -> QString;

  /// Import @p paths (duplicates removed). @p anyCategoryPaths are accepted in every category
  /// whatever @p allowedCategories says (ImportOptions::any_category_paths_).
  void StartImportPaths(const std::vector<image_path_t>& paths, bool preserveTarget = false,
                        ImportCategoryMask allowedCategories = kAllImportCategories,
                        ImportPathSet      anyCategoryPaths  = {});
  void FinishImport(const ImportResult& result);
  void FinishExport(const std::shared_ptr<std::vector<ExportResult>>& results, int skippedCount);
  void AddImportedEntries(const ImportLogSnapshot& snapshot);

  [[nodiscard]] auto CollectExportTargets(const QVariantList& targetEntries) const
      -> std::vector<ExportTarget>;
  auto               BuildExportQueue(const std::vector<ExportTarget>& targets,
                                      const std::filesystem::path& outputDir, bool sdrResizeEnabled,
                                      int sdrMaxLengthSide, int ultraHdrMaxLengthSide, ImageFormatType sdrFormat,
                                      int sdrQuality, ExportFormatOptions::BIT_DEPTH sdrBitDepth,
                                      int                                sdrPngCompressionLevel,
                                      ExportFormatOptions::TIFF_COMPRESS sdrTiffCompression, int ultraHdrQuality,
                                      bool               ultraHdrDitherEnabled,
                                      const QVariantMap& recipeOptions = QVariantMap{}) -> ExportQueueBuildResult;

  [[nodiscard]] bool export_inflight() const { return export_inflight_; }
  [[nodiscard]] auto FolderScan() const -> FolderImportScanModel* { return folder_scan_; }
  [[nodiscard]] bool ImportRunning() const { return import_running_; }
  [[nodiscard]] auto ImportPhase() const -> QString;
  [[nodiscard]] int  ImportPrepared() const { return import_prepared_; }
  [[nodiscard]] int  ImportUnsupported() const { return import_unsupported_; }
  [[nodiscard]] int  ImportExcluded() const { return import_excluded_; }
  [[nodiscard]] bool ImportCanceling() const { return import_canceling_; }
  [[nodiscard]] int  ImportCanceled() const { return import_canceled_; }
  [[nodiscard]] int  ImportLeftToMounts() const { return import_left_to_mounts_; }
  [[nodiscard]] int  ImportRawTotal() const { return import_raw_total_; }
  [[nodiscard]] int  ImportRawCompleted() const { return import_raw_completed_; }
  [[nodiscard]] int  ImportRawFailed() const { return import_raw_failed_; }
  [[nodiscard]] int  ImportDuplicates() const { return import_duplicates_; }
  [[nodiscard]] int  ImportRawDuplicates() const { return import_raw_duplicates_; }
  [[nodiscard]] bool import_running() const { return import_running_; }
  [[nodiscard]] int  ImportTotal() const { return import_total_; }
  [[nodiscard]] int  import_total() const { return import_total_; }
  [[nodiscard]] int  ImportCompleted() const { return import_completed_; }
  [[nodiscard]] int  import_completed() const { return import_completed_; }
  [[nodiscard]] int  ImportFailed() const { return import_failed_; }
  [[nodiscard]] int  import_failed() const { return import_failed_; }
  [[nodiscard]] auto ImportStatus() const -> QString { return import_status_text_.Render(); }
  [[nodiscard]] auto import_status() const -> QString { return import_status_text_.Render(); }
  [[nodiscard]] auto current_import_job() const -> const std::shared_ptr<ImportJob>& {
    return current_import_job_;
  }
  [[nodiscard]] auto DefaultExportFolder() const -> QString { return default_export_folder_; }
  [[nodiscard]] auto default_export_folder() const -> const QString& {
    return default_export_folder_;
  }
  [[nodiscard]] bool ExportInFlight() const { return export_inflight_; }
  [[nodiscard]] auto ExportStatus() const -> QString { return export_status_text_.Render(); }
  [[nodiscard]] auto export_status() const -> QString { return export_status_text_.Render(); }
  /// The details of the error records of the last run, at most 8, one on each line. For
  /// automation (`export.status`, the export task message); the UI shows the records.
  [[nodiscard]] auto ExportErrorSummary() const -> QString {
    return export_error_details_.join(QLatin1Char('\n'));
  }
  /// The service that receives the error record of each failed photo (#1304); null in tests.
  void SetErrorRecordService(ErrorRecordService* records) { error_records_ = records; }
  /// The state of each photo of the last export run, keyed "elementId:imageId": queued, running,
  /// succeeded, failed, missing (the photo is not in the project or its source file does not
  /// exist), or ai_denoise (its render failed with an AI Denoise error); the other photos of the
  /// run export as usual.
  [[nodiscard]] auto ExportItemStatuses() const -> QVariantMap { return export_item_statuses_; }
  [[nodiscard]] auto export_item_statuses() const -> QVariantMap { return export_item_statuses_; }
  [[nodiscard]] auto ExportItemErrors() const -> QVariantMap { return export_item_errors_; }
  /// The number of the export run that ExportItemStatuses describes: 0 before the first run,
  /// then a new number each time a run fills ExportItemStatuses with its queued photos.
  [[nodiscard]] auto ExportRunId() const -> quint64 { return export_run_id_; }
  [[nodiscard]] int  ExportTotal() const { return export_total_; }
  [[nodiscard]] int  export_total() const { return export_total_; }
  [[nodiscard]] int  ExportCompleted() const { return export_completed_; }
  [[nodiscard]] int  export_completed() const { return export_completed_; }
  [[nodiscard]] int  ExportSucceeded() const { return export_succeeded_; }
  [[nodiscard]] int  export_succeeded() const { return export_succeeded_; }
  [[nodiscard]] int  ExportFailed() const { return export_failed_; }
  [[nodiscard]] int  export_failed() const { return export_failed_; }
  [[nodiscard]] int  ExportSkipped() const { return export_skipped_; }
  [[nodiscard]] int  export_skipped() const { return export_skipped_; }
  [[nodiscard]] auto import_target_folder_id() const -> sl_element_id_t {
    return import_target_folder_id_;
  }
  [[nodiscard]] auto import_target_folder_path() const -> const std::filesystem::path& {
    return import_target_folder_path_;
  }

  void SetImportTarget(sl_element_id_t folderId, const std::filesystem::path& folderPath) {
    import_target_folder_id_   = folderId;
    import_target_folder_path_ = folderPath;
  }
  void ClearImportTarget() {
    import_target_folder_id_ = 0;
    import_target_folder_path_.clear();
  }

 signals:
  void ImportStateChanged();
  void importStateChanged();
  void ExportStateChanged();
  void exportStateChanged();
  /// Emitted once when an export run ends (exportInFlight becomes false), after the final
  /// counts and the error summary are published. An export that does not start emits nothing.
  void ExportFinished(int succeeded, int failed, int skipped);
  // QML Connections maps a handler onFoo to the signal foo, so a signal that starts with an
  // uppercase letter needs a lowercase twin for QML.
  void exportFinished(int succeeded, int failed, int skipped);
  /// Emitted when a user import starts and every one of its @p fileCount files is already in a
  /// mounted folder: no import runs, so no import state change reports the result.
  void ImportLeftAllToMounts(int fileCount);
  void importLeftAllToMounts(int fileCount);

 private:
  enum class ImportPhaseState { Idle, Preparing, Reading, Finalizing };

  /// Result of writing a finished import to the project on finalize_thread_.
  struct ImportFinalizeOutcome {
    bool        state_saved_   = true;
    bool        package_saved_ = true;
    QString     package_error_{};
    /// The error text of a failed state save; empty when the save gave no text.
    std::string state_error_{};
  };

  /// Reports @p record to the error notice (#1304): the import has no task entry. After the
  /// import state change, so the notice replaces the import end message.
  void              ReportImportRecord(const ErrorRecord& record);

  void              StartImportResolvedPaths(std::vector<image_path_t> paths, bool preserveTarget,
                                             ImportCategoryMask allowedCategories,
                                             ImportPathSet      anyCategoryPaths = {});
  /// Start the job @p job of the import that StartImportResolvedPaths prepared; runs when no
  /// mount scan worker writes the project (#1016).
  void              SubmitImportJob(const std::shared_ptr<ImportJob>& job,
                                    const std::vector<image_path_t>& paths, ImportOptions options);
  /// Take out of @p paths each file that the scan of a mount lists; returns their count.
  auto              RemoveMountScanPaths(std::vector<image_path_t>& paths) const -> std::size_t;
  /// The regular files of @p fileUrlsOrPaths in input order, duplicates removed: the file filter
  /// of StartImport and StartImportToFolder.
  [[nodiscard]] static auto RegularFilePaths(const QStringList& fileUrlsOrPaths)
      -> std::vector<image_path_t>;
  /// Set import_target_folder_id_ and import_target_folder_path_ to the folder row
  /// @p folderUiId. Returns false (with a status message) when no folder row has that id.
  [[nodiscard]] bool SetImportTargetFromFolderRow(int folderUiId);
  /// True when the user may start an import now; otherwise reports the agent refusal.
  [[nodiscard]] bool UserImportAllowed();
  /// Publish the live counters of current_import_job_ (read through ImportJob::progress_).
  void              ApplyImportProgress();
  void              CompleteImport(const ImportResult& result,
                                   const std::shared_ptr<const ImportLogSnapshot>& snapshot,
                                   const ImportFinalizeOutcome&                    outcome);
  void              JoinFinalizeThread();
  void              ResetExportProgressState(const i18n::LocalizedText& status);
  void              SetExportFailureState(const i18n::LocalizedText& message);
  /// Render the queued export tasks; the editor GPU resources are released at this point.
  void              RenderQueuedExport(int skippedCount);
  /// End an export whose GPU resource release failed: every queued image fails with @p error.
  void              FailExportBeforeRender(int queuedCount, int skippedCount,
                                           const std::string& error);

  ProjectModule*    project_              = nullptr;
  LibraryModule*    library_              = nullptr;
  FolderController* folders_              = nullptr;
  IUiStatusSink*    status_               = nullptr;
  InteractionPolicyController* interaction_policy_ = nullptr;
  EditorGpuResourceReleaseHooks export_gpu_resource_release_;
  /// The running export released the editor GPU resources; FinishExport returns them.
  bool                          export_gpu_resources_released_ = false;
  StatsEngine*                  stats_    = nullptr;
  NikonHeRecoveryController*    nikon_    = nullptr;
  SemanticGenerationController* semantic_ = nullptr;
  MountScanCoordinator*              mount_scans_                   = nullptr;
  /// Held from the start of a user import to its CompleteImport (#1016).
  MountScanHold                      import_scan_hold_;

  FolderImportScanModel*        folder_scan_ = nullptr;
  std::shared_ptr<ImportJob>    current_import_job_{};
  /// True while a queued ApplyImportProgress has not run yet. Worker progress reports queue at
  /// most one UI update; that update reads the latest counters, so a folder import that rejects
  /// thousands of files does not flood the event loop with one queued call per file.
  std::shared_ptr<std::atomic<bool>> import_progress_queued_ =
      std::make_shared<std::atomic<bool>>(false);
  /// Writes a finished import to the project (SyncImports, storage sync, save and package) off
  /// the UI thread. Joined before the next finalize and in the destructor.
  std::thread                   finalize_thread_{};
  bool                          import_running_     = false;
  ImportPhaseState              import_phase_       = ImportPhaseState::Idle;
  int                           import_total_       = 0;
  int                           import_prepared_    = 0;
  int                           import_completed_   = 0;
  int                           import_failed_      = 0;
  int                           import_unsupported_ = 0;
  int                           import_excluded_    = 0;
  int                           import_canceled_    = 0;
  int                           import_left_to_mounts_ = 0;
  int                           import_raw_total_     = 0;
  int                           import_raw_completed_ = 0;
  int                           import_raw_failed_    = 0;
  int                           import_duplicates_     = 0;
  int                           import_raw_duplicates_ = 0;
  bool                          import_canceling_   = false;
  i18n::LocalizedText           import_status_text_{};
  bool                          export_inflight_ = false;
  QString                       default_export_folder_{};
  i18n::LocalizedText           export_status_text_{};
  QStringList                   export_error_details_{};
  QVariantMap                   export_item_statuses_{};
  QVariantMap                   export_item_errors_{};
  QPointer<ErrorRecordService>  error_records_;
  quint64                       export_run_id_           = 0;
  int                           export_total_           = 0;
  int                           export_completed_        = 0;
  int                           export_succeeded_        = 0;
  int                           export_failed_           = 0;
  int                           export_skipped_          = 0;

  sl_element_id_t               import_target_folder_id_ = 0;
  std::filesystem::path         import_target_folder_path_{};
};

}  // namespace alcedo::ui
