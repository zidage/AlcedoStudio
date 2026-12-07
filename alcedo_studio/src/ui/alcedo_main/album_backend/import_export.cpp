//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/import_export.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QMetaObject>
#include <QPointer>
#include <QSettings>
#include <QStandardPaths>
#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <utility>

#include "edit/input/ai_denoise_error.hpp"
#include "ui/alcedo_main/album_backend/error_record_service.hpp"
#include "ui/alcedo_main/album_backend/folder_controller.hpp"
#include "ui/alcedo_main/album_backend/library_behavior_preferences.hpp"
#include "ui/alcedo_main/album_backend/library_module.hpp"
#include "ui/alcedo_main/album_backend/nikon_he_recovery_controller.hpp"
#include "ui/alcedo_main/album_backend/path_utils.hpp"
#include "ui/alcedo_main/album_backend/project_module.hpp"
#include "ui/alcedo_main/album_backend/semantic_generation_controller.hpp"
#include "ui/alcedo_main/album_backend/stats_engine.hpp"
#include "ui/alcedo_main/album_backend/ui_status_sink.hpp"

namespace alcedo::ui {

using namespace album_util;

#define PL_TEXT(text, ...)                     \
  i18n::MakeLocalizedText(ALCEDO_I18N_CONTEXT, \
                          QT_TRANSLATE_NOOP(ALCEDO_I18N_CONTEXT, text) __VA_OPT__(, ) __VA_ARGS__)

namespace {

constexpr auto kFolderAllowedCategoriesKey = "import/folderAllowedCategories";
constexpr auto kExportLastFolderKey      = "export/lastFolder";

/// Export folders use '/' separators and no trailing separator, like the Pictures default from
/// QStandardPaths.
auto ExportFolderText(const std::filesystem::path& path) -> QString {
  return QDir::cleanPath(QDir::fromNativeSeparators(PathToQString(path)));
}

auto           SanitizeBitDepth(ImageFormatType format, ExportFormatOptions::BIT_DEPTH requested)
    -> ExportFormatOptions::BIT_DEPTH {
  switch (format) {
    case ImageFormatType::JPEG:
      return ExportFormatOptions::BIT_DEPTH::BIT_8;
    case ImageFormatType::PNG:
      return requested == ExportFormatOptions::BIT_DEPTH::BIT_8
                 ? ExportFormatOptions::BIT_DEPTH::BIT_8
                 : ExportFormatOptions::BIT_DEPTH::BIT_16;
    case ImageFormatType::EXR:
      return requested == ExportFormatOptions::BIT_DEPTH::BIT_32
                 ? ExportFormatOptions::BIT_DEPTH::BIT_32
                 : ExportFormatOptions::BIT_DEPTH::BIT_16;
    case ImageFormatType::TIFF:
      return requested;
    default:
      return ExportFormatOptions::BIT_DEPTH::BIT_8;
  }
}

auto ExportStatusKey(const sl_element_id_t elementId, const image_id_t imageId) -> QString {
  return QString::number(static_cast<qulonglong>(elementId)) + ":" +
         QString::number(static_cast<qulonglong>(imageId));
}

}  // namespace

auto ExportItemStatusOf(bool succeeded, bool source_missing, std::string_view message) -> QString {
  if (succeeded) {
    return QStringLiteral("succeeded");
  }
  if (source_missing) {
    return QStringLiteral("missing");
  }
  return alcedo::ParseAiDenoiseRenderError(message).has_value() ? QStringLiteral("ai_denoise")
                                                                : QStringLiteral("failed");
}

ImportExportHandler::ImportExportHandler(ProjectModule* project, LibraryModule* library,
                                         FolderController* folders, IUiStatusSink* status,
                                         QObject* parent)
    : QObject(parent),
      project_(project),
      library_(library),
      folders_(folders),
      status_(status),
      folder_scan_(new FolderImportScanModel(this)) {
  // The folder import type selection is an application setting (decision D7).
  folder_scan_->SetAllowedCategories(
      QSettings{}
          .value(QLatin1String(kFolderAllowedCategoriesKey), static_cast<int>(kAllImportCategories))
          .toInt());
  connect(folder_scan_, &FolderImportScanModel::AllowedCategoriesChanged, this, [this]() {
    QSettings{}.setValue(QLatin1String(kFolderAllowedCategoriesKey),
                         folder_scan_->AllowedCategories());
  });

  const QString pictures = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
  if (!pictures.isEmpty()) {
    default_export_folder_ = pictures;
  }
  export_status_text_ = PL_TEXT("Ready to export.");
}

ImportExportHandler::~ImportExportHandler() { JoinFinalizeThread(); }

void ImportExportHandler::BindCollaborators(StatsEngine* stats, NikonHeRecoveryController* nikon,
                                            SemanticGenerationController* semantic) {
  stats_    = stats;
  nikon_    = nikon;
  semantic_ = semantic;
}

auto ImportExportHandler::SupportedImportNameFilters() -> QStringList {
  QStringList patterns;
  for (const auto extension : kRawExtensions) {
    patterns.push_back(
        QStringLiteral("*") +
        QString::fromLatin1(extension.data(), static_cast<qsizetype>(extension.size())));
  }
  for (const auto& raster : kRasterImportExtensions) {
    patterns.push_back(QStringLiteral("*") +
                       QString::fromLatin1(raster.extension.data(),
                                           static_cast<qsizetype>(raster.extension.size())));
  }
  return patterns;
}

auto ImportExportHandler::SupportedImportPatterns() -> QString {
  return SupportedImportNameFilters().join(QLatin1Char(' '));
}

void ImportExportHandler::SetInteractionPolicy(InteractionPolicyController* interaction_policy) {
  interaction_policy_ = interaction_policy;
}

void ImportExportHandler::SetExportGpuResourceRelease(EditorGpuResourceReleaseHooks release) {
  export_gpu_resource_release_ = std::move(release);
}

void ImportExportHandler::BindMountScans(MountScanCoordinator* mount_scans) {
  mount_scans_ = mount_scans;
}

auto ImportExportHandler::RemoveMountScanPaths(std::vector<image_path_t>& paths) const
    -> std::size_t {
  if (mount_scans_ == nullptr) {
    return 0;
  }
  const auto roots = mount_scans_->MountRoots();
  if (roots.empty()) {
    return 0;
  }
  const auto before = paths.size();
  std::erase_if(paths,
                [&roots](const image_path_t& path) { return IsPathOfAMountScan(path, roots); });
  return before - paths.size();
}

auto ImportExportHandler::RegularFilePaths(const QStringList& fileUrlsOrPaths)
    -> std::vector<image_path_t> {
  std::vector<image_path_t>        paths;
  std::unordered_set<std::wstring> seen;

  for (const QString& raw : fileUrlsOrPaths) {
    const auto pathOpt = InputToPath(raw);
    if (!pathOpt.has_value()) {
      continue;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(pathOpt.value(), ec) || ec) {
      continue;
    }

    const std::wstring key = pathOpt->wstring();
    if (!seen.insert(key).second) {
      continue;
    }
    paths.push_back(pathOpt.value());
  }
  return paths;
}

bool ImportExportHandler::UserImportAllowed() {
  if (!UserStateChangeRefusal(interaction_policy_).isEmpty()) {
    status_->SetTaskState(PL_TEXT("An agent controls the session."), 0, false);
    return false;
  }
  return true;
}

bool ImportExportHandler::SetImportTargetFromFolderRow(const int folderUiId) {
  const auto path = folderUiId >= 0
                        ? folders_->FolderFsPathForUiId(static_cast<uint>(folderUiId))
                        : std::nullopt;
  const auto element_id =
      path.has_value() ? folders_->FolderElementIdForUiId(static_cast<uint>(folderUiId))
                       : std::nullopt;
  if (!path.has_value() || !element_id.has_value()) {
    status_->SetTaskState(PL_TEXT("The collection is no longer in the library."), 0, false);
    return false;
  }
  import_target_folder_id_   = element_id.value();
  import_target_folder_path_ = path.value();
  return true;
}

void ImportExportHandler::StartImport(const QStringList& fileUrlsOrPaths) {
  if (!UserImportAllowed()) {
    return;
  }
  auto paths = RegularFilePaths(fileUrlsOrPaths);
  if (paths.empty()) {
    status_->SetTaskState(PL_TEXT("No files selected."), 0, false);
    return;
  }
  // The user picked these files, so every importable category is allowed.
  StartImportResolvedPaths(std::move(paths), false, kAllImportCategories);
}

void ImportExportHandler::StartImportToFolder(const QStringList& fileUrlsOrPaths,
                                              const int          folderUiId) {
  if (!UserImportAllowed()) {
    return;
  }
  auto paths = RegularFilePaths(fileUrlsOrPaths);
  if (paths.empty()) {
    status_->SetTaskState(PL_TEXT("No files selected."), 0, false);
    return;
  }
  // The running import's finalize step and Nikon HE recovery read the target, so it stays as it
  // is until CompleteImport. Every other start sets the target before it imports.
  if (import_running_) {
    status_->SetTaskState(PL_TEXT("Import already running."), 0, true);
    return;
  }
  if (!SetImportTargetFromFolderRow(folderUiId)) {
    return;
  }
  // The user dropped these files, so every importable category is allowed.
  StartImportResolvedPaths(std::move(paths), true, kAllImportCategories);
}

bool ImportExportHandler::DropHoldsFolder(const QStringList& fileUrlsOrPaths) const {
  for (const QString& raw : fileUrlsOrPaths) {
    const auto path = InputToPath(raw);
    if (!path.has_value()) {
      continue;
    }
    std::error_code ec;
    if (std::filesystem::is_directory(path.value(), ec) && !ec) {
      return true;
    }
  }
  return false;
}

void ImportExportHandler::StartFolderImportAsUser() {
  if (!UserImportAllowed()) {
    return;
  }
  StartFolderImport();
}

void ImportExportHandler::StartFolderImportToFolderAsUser(const int folderUiId) {
  if (!UserImportAllowed()) {
    return;
  }
  if (!folder_scan_->ScanFinished()) {
    status_->SetTaskState(PL_TEXT("The folder is still being scanned."), 0, false);
    return;
  }
  if (import_running_) {
    status_->SetTaskState(PL_TEXT("Import already running."), 0, true);
    return;
  }
  if (!SetImportTargetFromFolderRow(folderUiId)) {
    return;
  }
  // The folder files keep the checked categories, which import also applies to the file
  // content; a dropped file is imported whatever its type, as in StartImport.
  ImportPathSet dropped_paths;
  auto          paths   = folder_scan_->TakeFilePaths(&dropped_paths);
  const auto    allowed = static_cast<ImportCategoryMask>(folder_scan_->AllowedCategories());
  StartImportPaths(paths, true, allowed, std::move(dropped_paths));
}

void ImportExportHandler::StartFolderImportOfFolderAsUser(const QString& folderUrlOrPath,
                                                          const int      folderUiId) {
  if (!UserImportAllowed()) {
    return;
  }
  if (import_running_) {
    status_->SetTaskState(PL_TEXT("Import already running."), 0, true);
    return;
  }
  // #1086: the destination is the project and the collection element chosen now. A row id only
  // names a row of the current tree, and a reload during the scan gives it to another row.
  const std::weak_ptr<ProjectService> project = project_->handler().project();
  const auto destination = folderUiId >= 0 && !project.expired()
                               ? folders_->FolderElementIdForUiId(static_cast<uint>(folderUiId))
                               : std::nullopt;
  if (!destination.has_value()) {
    status_->SetTaskState(PL_TEXT("The collection is no longer in the library."), 0, false);
    return;
  }
  // The types that the scan allows by default: the stored selection the dialog opens with.
  folder_scan_->Start(folderUrlOrPath);
  status_->SetTaskState(PL_TEXT("Scanning folder..."), 0, false);
  // One import per scan: another Start or a Cancel gives the scan a new serial number, and the
  // connection then ends without importing.
  const auto serial = folder_scan_->ScanSerial();
  auto       done   = std::make_shared<QMetaObject::Connection>();
  *done             = connect(
      folder_scan_, &FolderImportScanModel::ScanStateChanged, this,
      [this, serial, project, destination_id = destination.value(), done]() {
        if (folder_scan_->ScanSerial() != serial) {
          disconnect(*done);
          return;
        }
        if (!folder_scan_->ScanFinished()) {
          return;
        }
        disconnect(*done);
        // A project switch, or a reload of the same file, makes a new ProjectService; the old
        // one has then expired or differs from the open one.
        const auto open_project = project.lock();
        if (!open_project || open_project != project_->handler().project() ||
            project_->handler().project_loading()) {
          status_->SetTaskState(
              PL_TEXT("The project changed, so the folder was not imported."), 0, false);
          return;
        }
        if (!folder_scan_->FolderValid()) {
          status_->SetTaskState(PL_TEXT("The folder could not be read."), 0, false);
          return;
        }
        if (folder_scan_->AllowedFileCount() == 0) {
          status_->SetTaskState(PL_TEXT("No files found in this folder."), 0, false);
          return;
        }
        const auto row = folders_->FolderUiIdForElementId(destination_id);
        if (!row.has_value()) {
          status_->SetTaskState(PL_TEXT("The collection is no longer in the library."), 0,
                                false);
          return;
        }
        StartFolderImportToFolderAsUser(static_cast<int>(row.value()));
      });
}

void ImportExportHandler::StartFolderImport() {
  if (!folder_scan_->ScanFinished()) {
    status_->SetTaskState(PL_TEXT("The folder is still being scanned."), 0, false);
    return;
  }
  const auto allowed = static_cast<ImportCategoryMask>(folder_scan_->AllowedCategories());
  StartImportPaths(folder_scan_->TakeFilePaths(), false, allowed);
}

void ImportExportHandler::StartImportPaths(const std::vector<image_path_t>& paths,
                                           const bool                       preserveTarget,
                                           const ImportCategoryMask         allowedCategories,
                                           ImportPathSet                    anyCategoryPaths) {
  std::vector<image_path_t>        deduped_paths;
  std::unordered_set<std::wstring> seen;
  deduped_paths.reserve(paths.size());
  for (const auto& path : paths) {
    if (path.empty()) {
      continue;
    }
    const std::wstring key = path.wstring();
    if (!seen.insert(key).second) {
      continue;
    }
    deduped_paths.push_back(path);
  }
  if (deduped_paths.empty()) {
    status_->SetTaskState(PL_TEXT("No supported files selected."), 0, false);
    return;
  }
  StartImportResolvedPaths(std::move(deduped_paths), preserveTarget, allowedCategories,
                           std::move(anyCategoryPaths));
}

void ImportExportHandler::StartImportResolvedPaths(std::vector<image_path_t> paths,
                                                   const bool                preserveTarget,
                                                   const ImportCategoryMask  allowedCategories,
                                                   ImportPathSet             anyCategoryPaths) {
  if (project_->handler().project_loading()) {
    status_->SetTaskState(PL_TEXT("Project is loading. Please wait."), 0, false);
    return;
  }
  auto* isvc = project_->handler().import_service();
  if (!isvc) {
    status_->SetTaskState(PL_TEXT("Import service is unavailable."), 0, false);
    return;
  }
  // import_running_ also covers the finalize step, which runs after the job has finished.
  if (import_running_ || (current_import_job_ && !current_import_job_->IsCancelationAcked())) {
    status_->SetTaskState(PL_TEXT("Import already running."), 0, true);
    return;
  }
  // #1016, decision D10: one file has one element. The scan of a mount imports the files of its
  // directory as mounted photos, so the user import leaves them to it. The Library snackbar
  // reports the count (#1089).
  import_left_to_mounts_ = static_cast<int>(RemoveMountScanPaths(paths));
  if (import_left_to_mounts_ > 0 && paths.empty()) {
    status_->SetTaskState(
        PL_TEXT("%1 file(s) are already in a mounted folder and will not be imported this time.",
                import_left_to_mounts_),
        0, false);
    emit ImportStateChanged();
    emit importStateChanged();
    emit ImportLeftAllToMounts(import_left_to_mounts_);
    emit importLeftAllToMounts(import_left_to_mounts_);
    return;
  }

  if (!preserveTarget) {
    import_target_folder_id_   = folders_->CurrentFolderElementId().value_or(0);
    import_target_folder_path_ = folders_->CurrentFolderFsPath();
  }

  auto job            = std::make_shared<ImportJob>();
  current_import_job_ = job;

  import_running_     = true;
  import_phase_       = ImportPhaseState::Preparing;
  import_total_       = static_cast<int>(paths.size());
  import_prepared_    = 0;
  import_completed_   = 0;
  import_failed_      = 0;
  import_unsupported_ = 0;
  import_excluded_    = 0;
  import_canceled_    = 0;
  import_canceling_   = false;
  import_raw_total_     = 0;
  import_raw_completed_ = 0;
  import_raw_failed_    = 0;
  import_duplicates_     = 0;
  import_raw_duplicates_ = 0;
  import_status_text_ = PL_TEXT("Preparing %1 file(s)...", import_total_);
  import_progress_queued_->store(false);
  emit ImportStateChanged();
  emit importStateChanged();

  status_->SetTaskState(import_status_text_, 0, true);

  QPointer<ImportExportHandler> self(this);
  job->on_progress_ = [self, queued = import_progress_queued_](const ImportProgress&) {
    // At most one queued update: it reads the latest counters when it runs.
    if (queued->exchange(true)) {
      return;
    }
    QMetaObject::invokeMethod(
        self,
        [self, queued]() {
          queued->store(false);
          if (self) {
            self->ApplyImportProgress();
          }
        },
        Qt::QueuedConnection);
  };

  job->on_finished_ = [self](const ImportResult& result) {
    if (!self) return;
    QMetaObject::invokeMethod(
        self,
        [self, result]() {
          if (!self) return;
          self->FinishImport(result);
        },
        Qt::QueuedConnection);
  };

  ImportOptions options;
  options.allowed_categories_ = allowedCategories;
  options.any_category_paths_ = std::move(anyCategoryPaths);
  options.skip_duplicates     = LibraryBehaviorPreferences::LoadSkipDuplicateImports();
  // #1016: no scan batch writes the project from here to CompleteImport. The job starts when the
  // running scan has completed its batch; a cancel before that start reads no file.
  import_scan_hold_           = mount_scans_ != nullptr ? mount_scans_->Hold() : MountScanHold{};
  import_scan_hold_.WhenReady(
      [self, job, paths = std::move(paths), options = std::move(options)]() {
        if (self) {
          self->SubmitImportJob(job, paths, options);
        }
      });
}

void ImportExportHandler::SubmitImportJob(const std::shared_ptr<ImportJob>& job,
                                          const std::vector<image_path_t>&  paths,
                                          ImportOptions                     options) {
  if (current_import_job_ != job) {
    return;
  }
  try {
    auto* isvc = project_->handler().import_service();
    if (isvc == nullptr) {
      throw std::runtime_error("the import service is unavailable");
    }
    current_import_job_ = isvc->ImportToFolder(paths, import_target_folder_path_, options, job);
    // ImportToFolder sets the RAW file count before it returns; the dialog sizes its rings now.
    if (current_import_job_ && current_import_job_->progress_) {
      import_raw_total_ = static_cast<int>(current_import_job_->progress_->raw_total_);
      emit ImportStateChanged();
      emit importStateChanged();
    }
  } catch (const std::exception& e) {
    current_import_job_.reset();
    import_scan_hold_.Release();
    import_running_     = false;
    import_phase_       = ImportPhaseState::Idle;
    import_status_text_ = PL_TEXT("Import failed: %1", QString::fromUtf8(e.what()));
    emit ImportStateChanged();
    emit importStateChanged();
    status_->SetTaskState(import_status_text_, 0, false);
    ReportImportRecord(MakeErrorRecord(ErrorCategory::ImportFailed, e.what()));
  }
}

void ImportExportHandler::ReportImportRecord(const ErrorRecord& record) {
  if (error_records_ != nullptr) {
    error_records_->Report(record);
  }
}

void ImportExportHandler::ApplyImportProgress() {
  const auto job = current_import_job_;
  if (!job || !job->progress_ || import_phase_ == ImportPhaseState::Finalizing) {
    return;
  }
  const ImportProgress& progress = *job->progress_;
  // unsupported_, excluded_type_, canceled_ and raw_failed_ are subsets of failed_, and
  // raw_imported_ of metadata_done_. Each subset is incremented after its total, so it is read
  // first.
  const uint32_t        unsupported = progress.unsupported_.load();
  const uint32_t        excluded    = progress.excluded_type_.load();
  const uint32_t        canceled    = progress.canceled_.load();
  const uint32_t        raw_failed  = progress.raw_failed_.load();
  const uint32_t        raw_done    = progress.raw_imported_.load();
  const uint32_t        raw_duplicates = progress.raw_duplicates_skipped.load();
  const uint32_t        duplicates     = progress.duplicates_skipped.load();
  const uint32_t        failed      = progress.failed_.load();
  const uint32_t        imported    = progress.metadata_done_.load();
  const uint32_t        prepared    = progress.placeholders_created_.load();
  const uint32_t        total       = std::max<uint32_t>(progress.total_, 1);

  import_prepared_    = static_cast<int>(prepared);
  import_completed_   = static_cast<int>(imported);
  import_failed_      = static_cast<int>(failed);
  import_unsupported_ = static_cast<int>(unsupported);
  import_excluded_                  = static_cast<int>(excluded);
  import_canceled_                  = static_cast<int>(canceled);
  import_raw_total_                 = static_cast<int>(progress.raw_total_);
  import_raw_completed_             = static_cast<int>(raw_done);
  import_raw_failed_                = static_cast<int>(raw_failed);
  import_duplicates_                   = static_cast<int>(duplicates);
  import_raw_duplicates_               = static_cast<int>(raw_duplicates);
  import_phase_       = job->submission_closed_.load() ? ImportPhaseState::Reading
                                                       : ImportPhaseState::Preparing;
  if (!job->IsCancelled()) {
    import_status_text_ = PL_TEXT("Importing... %1/%2 (failed %3)", imported, total, failed);
  }
  emit ImportStateChanged();
  emit importStateChanged();

  const int processed_percent = static_cast<int>(((imported + failed + duplicates) * 100U) / total);
  status_->SetTaskState(import_status_text_, processed_percent, true);
  if (nikon_ && nikon_->is_reimporting()) {
    nikon_->UpdateReimportProgress(imported, total, failed);
  }
}

auto ImportExportHandler::ImportPhase() const -> QString {
  switch (import_phase_) {
    case ImportPhaseState::Preparing:
      return QStringLiteral("preparing");
    case ImportPhaseState::Reading:
      return QStringLiteral("reading");
    case ImportPhaseState::Finalizing:
      return QStringLiteral("finalizing");
    case ImportPhaseState::Idle:
      break;
  }
  return {};
}

void ImportExportHandler::CancelImport() {
  if (!current_import_job_ || import_canceling_ || import_phase_ == ImportPhaseState::Finalizing) {
    return;
  }
  current_import_job_->canceled_.store(true);
  import_canceling_   = true;
  import_status_text_ = PL_TEXT("Cancelling import...");
  emit ImportStateChanged();
  emit importStateChanged();
  status_->SetTaskState(PL_TEXT("Cancelling import..."), 0, true);
}

void ImportExportHandler::StartExport(const QString& outputDirUrlOrPath) {
  StartExportWithSplitOptionsForTargets(outputDirUrlOrPath, false, 0, 8192, "JPEG", 95, 16, 5,
                                        "NONE", 95, true, {});
}

void ImportExportHandler::StartExportWithOptions(const QString& outputDirUrlOrPath,
                                                 const QString& formatName,
                                                 const QString& hdrExportMode, bool resizeEnabled,
                                                 int maxLengthSide, int quality, int bitDepth,
                                                 int            pngCompressionLevel,
                                                 const QString& tiffCompression) {
  StartExportWithOptionsForTargets(outputDirUrlOrPath, formatName, hdrExportMode, resizeEnabled,
                                   maxLengthSide, quality, bitDepth, pngCompressionLevel,
                                   tiffCompression, {});
}

void ImportExportHandler::StartExportWithOptionsForTargets(
    const QString& outputDirUrlOrPath, const QString& formatName, const QString& hdrExportMode,
    bool resizeEnabled, int maxLengthSide, int quality, int bitDepth, int pngCompressionLevel,
    const QString& tiffCompression, const QVariantList& targetEntries) {
  (void)hdrExportMode;
  StartExportWithSplitOptionsForTargets(outputDirUrlOrPath, resizeEnabled, maxLengthSide, 8192,
                                        formatName, quality, bitDepth, pngCompressionLevel,
                                        tiffCompression, quality, true, targetEntries);
}

void ImportExportHandler::StartExportWithSplitOptionsForTargets(
    const QString& outputDirUrlOrPath, bool sdrResizeEnabled, int sdrMaxLengthSide,
    int ultraHdrMaxLengthSide, const QString& sdrFormatName, int sdrQuality, int sdrBitDepth,
    int sdrPngCompressionLevel, const QString& sdrTiffCompression, int ultraHdrQuality,
    bool ultraHdrDitherEnabled, const QVariantList& targetEntries) {
  StartExportWithRecipeOptionsForTargets(outputDirUrlOrPath, sdrResizeEnabled, sdrMaxLengthSide,
                                         ultraHdrMaxLengthSide, sdrFormatName, sdrQuality,
                                         sdrBitDepth, sdrPngCompressionLevel, sdrTiffCompression,
                                         ultraHdrQuality, ultraHdrDitherEnabled, {}, targetEntries);
}

void ImportExportHandler::StartExportWithRecipeOptionsForTargets(
    const QString& outputDirUrlOrPath, bool sdrResizeEnabled, int sdrMaxLengthSide,
    int ultraHdrMaxLengthSide, const QString& sdrFormatName, int sdrQuality, int sdrBitDepth,
    int sdrPngCompressionLevel, const QString& sdrTiffCompression, int ultraHdrQuality,
    bool ultraHdrDitherEnabled, const QVariantMap& recipeOptions,
    const QVariantList& targetEntries) {
  if (project_->handler().project_loading()) {
    SetExportFailureState(PL_TEXT("Project is loading. Please wait."));
    return;
  }

  const auto& esvc = project_->handler().export_service();
  auto        proj = project_->handler().project();
  if (!esvc || !proj) {
    SetExportFailureState(PL_TEXT("Export service is unavailable."));
    return;
  }
  if (export_inflight_) {
    SetExportFailureState(PL_TEXT("Export already running."));
    return;
  }

  ResetExportProgressState(PL_TEXT("Preparing export queue..."));

  const auto outDirOpt = InputToPath(outputDirUrlOrPath);
  if (!outDirOpt.has_value()) {
    SetExportFailureState(PL_TEXT("No export folder selected."));
    return;
  }

  std::error_code ec;
  if (!std::filesystem::exists(outDirOpt.value(), ec)) {
    std::filesystem::create_directories(outDirOpt.value(), ec);
  }
  if (ec || !std::filesystem::is_directory(outDirOpt.value(), ec) || ec) {
    SetExportFailureState(PL_TEXT("Export folder is invalid."));
    return;
  }

  const auto targets = CollectExportTargets(targetEntries);
  if (targets.empty()) {
    SetExportFailureState(PL_TEXT("No images to export."));
    return;
  }

  const ImageFormatType sdr_format = FormatFromName(sdrFormatName);
  const int clamped_sdr_max = sdrResizeEnabled ? std::clamp(sdrMaxLengthSide, 256, 16384) : 0;
  const int clamped_ultra_hdr_max =
      std::clamp(ultraHdrMaxLengthSide > 0 ? ultraHdrMaxLengthSide : 8192, 256, 8192);
  const int  clamped_sdr_quality       = std::clamp(sdrQuality, 1, 100);
  const int  clamped_ultra_hdr_quality = std::clamp(ultraHdrQuality, 1, 100);
  const auto sdr_bit_depth             = SanitizeBitDepth(sdr_format, BitDepthFromInt(sdrBitDepth));
  const int  clamped_png               = std::clamp(sdrPngCompressionLevel, 0, 9);
  const auto tiff_compress             = TiffCompressFromName(sdrTiffCompression);
  esvc->ClearAllExportTasks();
  const auto queue_result = BuildExportQueue(
      targets, outDirOpt.value(), sdrResizeEnabled, clamped_sdr_max, clamped_ultra_hdr_max,
      sdr_format, clamped_sdr_quality, sdr_bit_depth, clamped_png, tiff_compress,
      clamped_ultra_hdr_quality, ultraHdrDitherEnabled, recipeOptions);

  if (queue_result.queued_count_ == 0) {
    export_status_text_ = PL_TEXT("No export tasks were queued.");
    export_error_details_.clear();
    if (!queue_result.first_error_.isEmpty()) {
      // No queue row runs: the record goes to the error notice (#1304).
      export_error_details_ << queue_result.first_error_;
      if (error_records_ != nullptr) {
        error_records_->Report(
            MakeErrorRecord(ErrorCategory::ExportFailed, queue_result.first_error_.toStdString()));
      }
    }
    emit ExportStateChanged();
    emit exportStateChanged();
    status_->SetTaskState(PL_TEXT("No valid export tasks could be created."), 0, false);
    return;
  }

  export_item_statuses_.clear();
  export_item_errors_.clear();
  export_error_details_.clear();
  ++export_run_id_;
  for (const auto& [elementId, imageId] : queue_result.queued_targets_) {
    export_item_statuses_.insert(ExportStatusKey(elementId, imageId), QStringLiteral("queued"));
  }

  export_inflight_ = true;
  export_total_    = queue_result.queued_count_;
  export_skipped_  = queue_result.skipped_count_;
  if (queue_result.skipped_count_ > 0) {
    export_status_text_ = PL_TEXT("Exporting %1 image(s). Skipped %2 invalid item(s).",
                                  queue_result.queued_count_, queue_result.skipped_count_);
  } else {
    export_status_text_ = PL_TEXT("Exporting %1 image(s)...", queue_result.queued_count_);
  }
  emit ExportStateChanged();
  emit exportStateChanged();
  status_->SetTaskState(export_status_text_, 0, false);

  if (!export_gpu_resource_release_.release) {
    RenderQueuedExport(queue_result.skipped_count_);
    return;
  }
  // The editor keeps its GPU resources while it is open; the export allocates its own only after
  // the editor released them, so the two never hold device memory at the same time.
  export_gpu_resources_released_ = true;
  QPointer<ImportExportHandler> self(this);
  export_gpu_resource_release_.release(
      [self, queued = queue_result.queued_count_, skipped = queue_result.skipped_count_](
          bool success, std::string error) {
        if (!self) return;
        QMetaObject::invokeMethod(
            self,
            [self, queued, skipped, success, error = std::move(error)]() {
              if (!self) return;
              if (success) {
                self->RenderQueuedExport(skipped);
              } else {
                self->FailExportBeforeRender(queued, skipped, error);
              }
            },
            Qt::QueuedConnection);
      });
}

void ImportExportHandler::FailExportBeforeRender(int queuedCount, int skippedCount,
                                                 const std::string& error) {
  if (const auto& esvc = project_->handler().export_service()) {
    esvc->ClearAllExportTasks();
  }
  ExportResult failed;
  failed.failed_stage_ = "release_editor_gpu_resources";
  failed.message_      = "Releasing the editor GPU resources failed: " + error;
  // No photo of the run renders: one record for the error notice (#1304).
  if (error_records_ != nullptr) {
    error_records_->Report(ExportErrorRecord(false, failed.failed_stage_, failed.message_));
  }
  FinishExport(std::make_shared<std::vector<ExportResult>>(
                   static_cast<std::size_t>(std::max(queuedCount, 0)), failed),
               skippedCount);
}

void ImportExportHandler::RenderQueuedExport(int skippedCount) {
  const auto& esvc = project_->handler().export_service();
  if (!esvc) {
    FailExportBeforeRender(export_total_, skippedCount, "the export service is unavailable");
    return;
  }
  QPointer<ImportExportHandler> self(this);
  esvc->ExportAll(
      [self](const ExportProgress& progress) {
        if (!self) return;
        QMetaObject::invokeMethod(
            self,
            [self, progress]() {
              if (!self) return;
              bool state_changed = false;

              if (progress.sleeve_id_ != 0 && progress.image_id_ != 0 &&
                  (progress.task_started_ || progress.task_finished_)) {
                const QString status_key = ExportStatusKey(progress.sleeve_id_, progress.image_id_);
                if (progress.task_started_) {
                  self->export_item_statuses_.insert(status_key, QStringLiteral("running"));
                  state_changed = true;
                }
                if (progress.task_finished_) {
                  const QString status =
                      ExportItemStatusOf(progress.task_success_, progress.task_source_missing_,
                                         progress.task_message_);
                  self->export_item_statuses_.insert(status_key, status);
                  if (!progress.task_success_) {
                    // The record of the photo (#1304): the queue row shows it; a backend record
                    // also opens the backend error dialog.
                    const ErrorRecord record =
                        ExportErrorRecord(progress.task_source_missing_,
                                          progress.task_failed_stage_, progress.task_message_);
                    self->export_item_errors_.insert(status_key, ErrorRecordVariant(record));
                    if (self->export_error_details_.size() < 8 && !record.detail.empty()) {
                      self->export_error_details_ << QString::fromStdString(record.detail);
                    }
                    if (self->error_records_ != nullptr) {
                      self->error_records_->Report(record, FunctionErrorDisplay::ReportingPath);
                    }
                  }
                  state_changed = true;
                }
              }

              if (progress.task_finished_) {
                const int completed =
                    static_cast<int>(std::min(progress.completed_, progress.total_));
                if (completed >= self->export_completed_) {
                  self->export_total_     = static_cast<int>(std::max<size_t>(progress.total_, 1));
                  self->export_completed_ = completed;
                  self->export_succeeded_ = static_cast<int>(progress.succeeded_);
                  self->export_failed_    = static_cast<int>(progress.failed_);
                  self->export_status_text_ =
                      PL_TEXT("Exporting... processed %1/%2, written %3, failed %4.",
                              self->export_completed_, self->export_total_, self->export_succeeded_,
                              self->export_failed_);

                  const int percent = self->export_total_ > 0
                                          ? (self->export_completed_ * 100) / self->export_total_
                                          : 0;
                  if (self->status_) {
                    self->status_->SetTaskState(self->export_status_text_, percent, false);
                  }
                  state_changed = true;
                }
              }

              if (state_changed) {
                emit self->ExportStateChanged();
                emit self->exportStateChanged();
              }
            },
            Qt::QueuedConnection);
      },
      [self, skipped = skippedCount](std::shared_ptr<std::vector<ExportResult>> results) {
        if (!self) return;
        QMetaObject::invokeMethod(
            self,
            [self, results, skipped]() {
              if (!self) return;
              self->FinishExport(results, skipped);
            },
            Qt::QueuedConnection);
      });
}

void ImportExportHandler::ResetExportState() {
  if (export_inflight_) return;
  ResetExportProgressState(PL_TEXT("Ready to export."));
}

auto ImportExportHandler::LoadExportFolder() const -> QString {
  const QString stored = QSettings{}.value(QLatin1String(kExportLastFolderKey)).toString();
  const auto    path   = InputToPath(stored);
  std::error_code ec;
  if (path.has_value() && std::filesystem::is_directory(path.value(), ec) && !ec) {
    return ExportFolderText(path.value());
  }
  return default_export_folder_;
}

auto ImportExportHandler::SaveExportFolder(const QString& folderUrlOrPath) -> QString {
  const auto path = InputToPath(folderUrlOrPath);
  if (!path.has_value()) {
    return {};
  }
  const QString local = ExportFolderText(path.value());
  QSettings{}.setValue(QLatin1String(kExportLastFolderKey), local);
  return local;
}

auto ImportExportHandler::ExportFolderUrl(const QString& folderUrlOrPath) const -> QUrl {
  const auto path = InputToPath(folderUrlOrPath);
  std::error_code ec;
  if (path.has_value() && std::filesystem::is_directory(path.value(), ec) && !ec) {
    return QUrl::fromLocalFile(ExportFolderText(path.value()));
  }
  const QString fallback = LoadExportFolder();
  return fallback.isEmpty() ? QUrl{} : QUrl::fromLocalFile(fallback);
}

void ImportExportHandler::FinishImport(const ImportResult& result) {
  const auto importJob = current_import_job_;
  current_import_job_.reset();

  if (!importJob || !importJob->import_log_) {
    import_scan_hold_.Release();
    import_running_     = false;
    import_canceling_   = false;
    import_phase_       = ImportPhaseState::Idle;
    import_status_text_ = PL_TEXT("Import finished but no log snapshot is available.");
    emit ImportStateChanged();
    emit importStateChanged();
    status_->SetTaskState(import_status_text_, 0, false);
    ReportImportRecord(MakeErrorRecord(ErrorCategory::ImportFailed,
                                       "Import finished but no log snapshot is available."));
    return;
  }

  auto snapshot =
      std::make_shared<const ImportLogSnapshot>(importJob->import_log_->Snapshot());
  import_phase_       = ImportPhaseState::Finalizing;
  import_completed_   = static_cast<int>(result.imported_);
  import_failed_      = static_cast<int>(result.failed_);
  import_unsupported_ = static_cast<int>(result.unsupported_);
  import_excluded_    = static_cast<int>(result.excluded_type_);
  import_canceled_    = static_cast<int>(result.canceled_);
  import_raw_total_     = static_cast<int>(result.raw_requested_);
  import_raw_completed_ = static_cast<int>(result.raw_imported_);
  import_raw_failed_    = static_cast<int>(result.raw_failed_);
  import_duplicates_     = static_cast<int>(result.duplicates_skipped);
  import_raw_duplicates_ = static_cast<int>(result.raw_duplicates_skipped);
  import_status_text_ = PL_TEXT("Saving %1 imported photo(s) to the library...", result.imported_);
  emit ImportStateChanged();
  emit importStateChanged();
  status_->SetTaskState(import_status_text_, 0, false);

  // Removing the rejected placeholders and writing the imported Images, elements, project file
  // and package take seconds for a large folder; they run off the UI thread. import_running_
  // stays true until CompleteImport, which keeps the import overlay, the project switch block
  // and the shutdown wait in place for the whole write.
  JoinFinalizeThread();
  QPointer<ImportExportHandler> self(this);
  finalize_thread_ = std::thread([self, result, snapshot,
                                  import_service = project_->handler().import_service(),
                                  project        = project_->handler().project(),
                                  save_and_package = project_->handler().MakeSaveAndPackageJob(),
                                  dest             = import_target_folder_path_]() {
    ImportFinalizeOutcome outcome;
    try {
      if (import_service) {
        import_service->SyncImports(*snapshot, dest);
      }
      if (project) {
        project->GetSleeveService()->Sync();
        project->GetImagePoolService()->SyncWithStorage();
      }
    } catch (const std::exception& e) {
      outcome.state_saved_ = false;
      outcome.state_error_ = e.what();
    } catch (...) {
      outcome.state_saved_ = false;
    }
    if (outcome.state_saved_ && project) {
      outcome.package_saved_ = save_and_package(&outcome.package_error_);
      // The job reports a failed SaveProject without a message.
      if (!outcome.package_saved_ && outcome.package_error_.isEmpty()) {
        outcome.state_saved_ = false;
      }
    }
    QMetaObject::invokeMethod(
        self.data(),
        [self, result, snapshot, outcome]() {
          if (self) {
            self->CompleteImport(result, snapshot, outcome);
          }
        },
        Qt::QueuedConnection);
  });
}

void ImportExportHandler::CompleteImport(const ImportResult&                             result,
                                         const std::shared_ptr<const ImportLogSnapshot>& snapshot,
                                         const ImportFinalizeOutcome&                    outcome) {
  JoinFinalizeThread();
  // The import is stored and saved; the held scans start again.
  import_scan_hold_.Release();
  const bool reimporting_nikon_he        = nikon_ && nikon_->is_reimporting();
  const auto recovery_target_folder_id   = import_target_folder_id_;
  const auto recovery_target_folder_path = import_target_folder_path_;

  // The imported photos must be visible, so the Inspector filter is cleared. With no filter
  // the query does not change and the Library adds the photos in place; clearing a filter is
  // a new query and replaces the shown result.
  if (stats_ && stats_->HasActiveFilter()) {
    stats_->ClearFilters();
    library_->ReloadCurrentFolder();
  } else {
    library_->RequestLibraryContentRefresh();
  }
  if (stats_) emit stats_->StatsFilterChanged();
  folders_->RefreshImageCounts();

  import_target_folder_id_   = folders_->CurrentFolderElementId().value_or(0);
  import_target_folder_path_ = folders_->CurrentFolderFsPath();

  const uint32_t skipped     = result.unsupported_ + result.excluded_type_ + result.canceled_;
  const uint32_t errors      = result.failed_ - std::min(result.failed_, skipped);
  auto           task_text   = PL_TEXT(
      "Import complete: %1 imported, %2 duplicates skipped, %3 not selected, %4 unsupported, %5 "
      "failed",
      result.imported_, result.duplicates_skipped, result.excluded_type_, result.unsupported_,
      errors);
  if (result.canceled_ > 0) {
    task_text = PL_TEXT(
        "Import canceled: %1 imported, %2 duplicates skipped, %3 not read, %4 not selected, %5 "
        "unsupported, %6 failed",
        result.imported_, result.duplicates_skipped, result.canceled_, result.excluded_type_,
        result.unsupported_, errors);
  }
  import_running_     = false;
  import_canceling_   = false;
  import_phase_       = ImportPhaseState::Idle;
  import_completed_   = static_cast<int>(result.imported_);
  import_failed_      = static_cast<int>(result.failed_);
  import_unsupported_ = static_cast<int>(result.unsupported_);
  import_excluded_    = static_cast<int>(result.excluded_type_);
  import_canceled_    = static_cast<int>(result.canceled_);
  import_raw_total_     = static_cast<int>(result.raw_requested_);
  import_raw_completed_ = static_cast<int>(result.raw_imported_);
  import_raw_failed_    = static_cast<int>(result.raw_failed_);
  import_duplicates_     = static_cast<int>(result.duplicates_skipped);
  import_raw_duplicates_ = static_cast<int>(result.raw_duplicates_skipped);
  import_status_text_ = task_text;
  emit ImportStateChanged();
  emit importStateChanged();

  status_->SetTaskState(task_text, 100, false);
  status_->ScheduleIdleTaskStateReset(1800);

  // The errors of the import go to the error notice (#1304), after the import end message.
  if (!outcome.state_saved_) {
    ReportImportRecord(MakeErrorRecord(
        ErrorCategory::ProjectSaveFailed,
        outcome.state_error_.empty()
            ? std::string("Import finished, but saving project state failed.")
            : "Import finished, but saving project state failed: " + outcome.state_error_));
  } else if (!outcome.package_saved_) {
    ReportImportRecord(
        MakeErrorRecord(ErrorCategory::ProjectSaveFailed,
                        outcome.package_error_.isEmpty()
                            ? std::string("Import finished, but project packing failed.")
                            : outcome.package_error_.toStdString()));
  }
  if (auto files_failed = ImportFilesFailedRecord(*snapshot)) {
    ReportImportRecord(*files_failed);
  }

  // Only files whose metadata import succeeded are in the library. Failed entries were
  // deleted by SyncImports, and unsupported Nikon HE files wait for recovery.
  std::vector<SemanticGenerationItem> semantic_items;
  semantic_items.reserve(snapshot->metadata_ok_.size());
  for (const auto& created : snapshot->created_) {
    if (!created.metadata_ok_ || created.element_id_ == 0 || created.image_id_ == 0) {
      continue;
    }
    semantic_items.push_back(SemanticGenerationItem{created.element_id_, created.image_id_});
  }
  if (semantic_) semantic_->QueuePrompt(std::move(semantic_items));

  if (reimporting_nikon_he) {
    if (nikon_) {
      nikon_->HandleReimportFinished(result);
    }
    return;
  }

  if (!snapshot->unsupported_nikon_he_.empty() && nikon_) {
    nikon_->BeginRecovery(snapshot->unsupported_nikon_he_, recovery_target_folder_id,
                          recovery_target_folder_path);
  }
}

void ImportExportHandler::JoinFinalizeThread() {
  if (finalize_thread_.joinable() &&
      finalize_thread_.get_id() != std::this_thread::get_id()) {
    finalize_thread_.join();
  }
}

void ImportExportHandler::FinishExport(const std::shared_ptr<std::vector<ExportResult>>& results,
                                       int skippedCount) {
  export_inflight_ = false;
  if (std::exchange(export_gpu_resources_released_, false) &&
      export_gpu_resource_release_.resume) {
    export_gpu_resource_release_.resume();
  }

  int ok   = 0;
  int fail = 0;
  if (results) {
    for (const auto& r : *results) {
      if (r.success_) {
        ++ok;
      } else {
        ++fail;
        if (export_error_details_.isEmpty() && !r.message_.empty()) {
          // A run that failed before its photos rendered has no row record.
          export_error_details_ << QString::fromStdString(r.message_);
        }
      }
    }
  }

  const int total            = ok + fail;
  export_total_              = std::max(export_total_, total);
  export_completed_          = total;
  export_succeeded_          = ok;
  export_failed_             = fail;
  export_skipped_            = skippedCount;

  export_status_text_ =
      PL_TEXT("Export complete. Written %1/%2 image(s), failed %3.", ok, total, fail);
  if (skippedCount > 0) {
    export_status_text_ =
        PL_TEXT("Export complete. Written %1/%2 image(s), failed %3. Skipped %4 invalid item(s).",
                ok, total, fail, skippedCount);
  }
  emit ExportStateChanged();
  emit exportStateChanged();
  emit ExportFinished(ok, fail, skippedCount);
  emit exportFinished(ok, fail, skippedCount);

  status_->SetTaskState(PL_TEXT("Export complete: %1 ok, %2 failed", ok, fail), 100, false);
  status_->ScheduleIdleTaskStateReset(1800);
}

void ImportExportHandler::AddImportedEntries(const ImportLogSnapshot& snapshot) {
  (void)snapshot;
  // Deprecated path: folder content is now reloaded through AlbumBrowseService.
}

auto ImportExportHandler::CollectExportTargets(const QVariantList& targetEntries) const
    -> std::vector<ExportTarget> {
  std::vector<ExportTarget>    targets;

  std::unordered_set<uint64_t> dedupe;
  if (targetEntries.empty()) {
    const auto& source = library_->model().items();
    targets.reserve(source.size());
    dedupe.reserve(source.size() * 2 + 1);

    for (const AlbumItem& item : source) {
      if (item.element_id == 0 || item.image_id == 0) continue;
      if (!dedupe.insert(ExportTargetKey(item.element_id, item.image_id)).second) continue;
      targets.emplace_back(item.element_id, item.image_id);
    }
    return targets;
  }

  targets.reserve(static_cast<size_t>(targetEntries.size()));
  dedupe.reserve(static_cast<size_t>(targetEntries.size()) * 2 + 1);

  for (const QVariant& entry : targetEntries) {
    const auto map       = entry.toMap();
    const auto elementId = static_cast<sl_element_id_t>(map.value("elementId").toUInt());
    const auto imageId   = static_cast<image_id_t>(map.value("imageId").toUInt());
    if (elementId == 0 || imageId == 0) continue;
    if (!dedupe.insert(ExportTargetKey(elementId, imageId)).second) continue;
    targets.emplace_back(elementId, imageId);
  }
  return targets;
}

auto ImportExportHandler::BuildExportQueue(
    const std::vector<ExportTarget>& targets, const std::filesystem::path& outputDir,
    bool sdrResizeEnabled, int sdrMaxLengthSide, int ultraHdrMaxLengthSide,
    ImageFormatType sdrFormat, int sdrQuality, ExportFormatOptions::BIT_DEPTH sdrBitDepth,
    int sdrPngCompressionLevel, ExportFormatOptions::TIFF_COMPRESS sdrTiffCompression,
    int ultraHdrQuality, bool ultraHdrDitherEnabled, const QVariantMap& recipeOptions)
    -> ExportQueueBuildResult {
  ExportQueueBuildResult summary;
  auto                   proj = project_->handler().project();
  const auto&            esvc = project_->handler().export_service();
  if (!proj || !esvc) {
    summary.first_error_ = PL_TEXT("Export service is unavailable.").Render();
    return summary;
  }

  const bool include_metadata =
      recipeOptions.value(QStringLiteral("includeMetadata"), true).toBool();
  const bool embed_icc_profile =
      recipeOptions.value(QStringLiteral("embedIccProfile"), true).toBool();
  const bool include_gps = recipeOptions.value(QStringLiteral("includeGps"), true).toBool();
  const QString file_name_pattern =
      recipeOptions.value(QStringLiteral("fileNamePattern"), QStringLiteral("{source}")).toString();
  const QString resize_mode =
      recipeOptions
          .value(QStringLiteral("resizeMode"),
                 sdrResizeEnabled ? QStringLiteral("longEdge") : QStringLiteral("original"))
          .toString();
  const int    width_pixels    = recipeOptions.value(QStringLiteral("widthPixels")).toInt();
  const int    height_pixels   = recipeOptions.value(QStringLiteral("heightPixels")).toInt();
  const double physical_width  = recipeOptions.value(QStringLiteral("physicalWidth")).toDouble();
  const double physical_height = recipeOptions.value(QStringLiteral("physicalHeight")).toDouble();
  const double dpi             = recipeOptions.value(QStringLiteral("dpi")).toDouble();

  if (resize_mode != QStringLiteral("original") && resize_mode != QStringLiteral("longEdge") &&
      resize_mode != QStringLiteral("bounds") && resize_mode != QStringLiteral("physical")) {
    summary.skipped_count_ = static_cast<int>(targets.size());
    summary.first_error_   = PL_TEXT("The export size mode is not valid.").Render();
    return summary;
  }
  if (resize_mode == QStringLiteral("bounds") && (width_pixels <= 0 || height_pixels <= 0)) {
    summary.skipped_count_ = static_cast<int>(targets.size());
    summary.first_error_ = PL_TEXT("The export width and height must be more than zero.").Render();
    return summary;
  }
  if (resize_mode == QStringLiteral("physical") &&
      (!(physical_width > 0.0) || physical_width > 100000.0 || !(physical_height > 0.0) ||
       physical_height > 100000.0 || !(dpi > 0.0) || dpi > 10000.0)) {
    summary.skipped_count_ = static_cast<int>(targets.size());
    summary.first_error_ =
        PL_TEXT("The print size and resolution must be more than zero.").Render();
    return summary;
  }

  const auto parsed_name = ParseExportFileNamePattern(file_name_pattern.toStdWString());
  if (!parsed_name.success_) {
    summary.skipped_count_ = static_cast<int>(targets.size());
    summary.first_error_   = QString::fromStdString(parsed_name.message_);
    return summary;
  }

  std::unordered_set<std::wstring> planned_export_paths;
  planned_export_paths.reserve(targets.size() * 2 + 1);

  for (size_t target_index = 0; target_index < targets.size(); ++target_index) {
    const auto [elementId, imageId] = targets[target_index];
    try {
      // A photo that left the project still joins the run, as a task that reports it missing.
      if (!proj->GetImagePoolService()->Contains(imageId)) {
        esvc->EnqueueMissingPhotoTask(elementId, imageId);
        ++summary.queued_count_;
        summary.queued_targets_.emplace_back(elementId, imageId);
        continue;
      }
      const auto source_info =
          proj->GetImagePoolService()
              ->Read<std::tuple<std::filesystem::path, std::wstring, bool,
                                std::optional<ExifDisplayMetaData>>>(
                  imageId, [](const std::shared_ptr<Image>& image) {
                    if (!image) {
                      return std::tuple<std::filesystem::path, std::wstring, bool,
                                        std::optional<ExifDisplayMetaData>>{};
                    }
                    std::wstring image_name = image->image_name_;
                    if (image_name.empty() && !image->image_path_.empty()) {
                      image_name = image->image_path_.filename().wstring();
                    }
                    std::optional<ExifDisplayMetaData> metadata;
                    bool                               is_hdr = image->exif_display_.is_hdr_;
                    if (image->has_exif_display_.load()) {
                      metadata = image->exif_display_;
                    }
                    if (!image->has_exif_display_.load() && image->has_exif_json_.load()) {
                      metadata.emplace();
                      metadata->FromJson(image->exif_json_);
                      is_hdr = metadata->is_hdr_;
                    }
                    return std::make_tuple(image->image_path_, std::move(image_name), is_hdr,
                                           std::move(metadata));
                  });
      const auto& srcPath = std::get<0>(source_info);
      if (srcPath.empty()) {
        ++summary.skipped_count_;
        if (summary.first_error_.isEmpty()) {
          summary.first_error_ = PL_TEXT("Image source path is empty.").Render();
        }
        continue;
      }

      std::filesystem::path name_source_path;
      if (!std::get<1>(source_info).empty()) {
        name_source_path = std::filesystem::path(std::get<1>(source_info)).filename();
      }
      if (name_source_path.empty()) {
        name_source_path = srcPath.filename();
      }
      if (name_source_path.empty()) {
        name_source_path = std::filesystem::path(L"image");
      }

      const bool            is_hdr_export = std::get<2>(source_info);

      const ImageFormatType task_format   = is_hdr_export ? ImageFormatType::JPEG : sdrFormat;
      ExportFileNameContext name_context;
      name_context.source_stem_ = name_source_path.stem().wstring();
      name_context.sequence_    = target_index + 1;
      if (const auto& metadata = std::get<3>(source_info); metadata.has_value()) {
        name_context.capture_date_time_ =
            QString::fromUtf8(metadata->date_time_str_).toStdWString();
        name_context.camera_make_         = QString::fromUtf8(metadata->make_).toStdWString();
        name_context.camera_model_        = QString::fromUtf8(metadata->model_).toStdWString();
        name_context.lens_model_          = QString::fromUtf8(metadata->lens_).toStdWString();
        name_context.iso_                 = metadata->iso_;
        name_context.aperture_            = metadata->aperture_;
        name_context.shutter_numerator_   = metadata->shutter_speed_.first;
        name_context.shutter_denominator_ = metadata->shutter_speed_.second;
        name_context.focal_length_mm_     = metadata->focal_;
        name_context.rating_              = ExifDisplayMetaData::NormalizeRating(metadata->rating_);
      }
      const auto resolved_name =
          ExportService::ResolveFileName(parsed_name.name_template_, name_context, task_format);
      if (!resolved_name.success_) {
        throw std::runtime_error(resolved_name.message_);
      }
      auto       export_path = outputDir / resolved_name.file_name_;
      const auto path_exists = [](const std::filesystem::path& p) {
        std::error_code ec;
        return std::filesystem::exists(p, ec);
      };
      if (planned_export_paths.contains(export_path.wstring()) || path_exists(export_path)) {
        const std::wstring stem       = export_path.stem().wstring();
        const std::wstring ext        = export_path.extension().wstring();
        int                suffix_idx = 1;
        while (true) {
          const auto candidate =
              outputDir / (stem + L" (" + std::to_wstring(suffix_idx) + L")" + ext);
          if (!planned_export_paths.contains(candidate.wstring()) && !path_exists(candidate)) {
            export_path = candidate;
            break;
          }
          ++suffix_idx;
        }
      }
      planned_export_paths.insert(export_path.wstring());

      ExportTask task;
      task.sleeve_id_                = elementId;
      task.image_id_                 = imageId;
      task.options_.format_          = task_format;
      task.options_.resize_enabled_  = sdrResizeEnabled;
      task.options_.max_length_side_ = sdrResizeEnabled ? sdrMaxLengthSide : 0;
      task.options_.quality_         = is_hdr_export ? ultraHdrQuality : sdrQuality;
      task.options_.bit_depth_ =
          is_hdr_export ? ExportFormatOptions::BIT_DEPTH::BIT_8 : sdrBitDepth;
      task.options_.compression_level_        = sdrPngCompressionLevel;
      task.options_.tiff_compress_            = sdrTiffCompression;
      task.options_.hdr_export_mode_          = ExportFormatOptions::HDR_EXPORT_MODE::ULTRA_HDR;
      task.options_.ultra_hdr_quality_        = ultraHdrQuality;
      task.options_.ultra_hdr_dither_enabled_ = ultraHdrDitherEnabled;
      task.options_.export_path_              = std::move(export_path);
      task.recipe_                            = ExportRecipe::FromLegacyOptions(task.options_);
      task.recipe_->metadata_.mode_ =
          include_metadata ? ExportMetadataMode::STANDARD : ExportMetadataMode::NONE;
      task.recipe_->metadata_.include_location_ = include_gps;
      task.recipe_->icc_ =
          embed_icc_profile ? ExportIccPolicy::EMBED_OUTPUT_PROFILE : ExportIccPolicy::OMIT;
      task.recipe_->file_name_ = parsed_name.name_template_;
      if (resize_mode == QStringLiteral("bounds")) {
        task.recipe_->resize_.mode_          = ExportResizeMode::BOUNDING_BOX_PIXELS;
        task.recipe_->resize_.width_pixels_  = width_pixels;
        task.recipe_->resize_.height_pixels_ = height_pixels;
      } else if (resize_mode == QStringLiteral("physical")) {
        task.recipe_->resize_.mode_            = ExportResizeMode::PHYSICAL_SIZE;
        task.recipe_->resize_.physical_width_  = physical_width;
        task.recipe_->resize_.physical_height_ = physical_height;
        task.recipe_->resize_.dpi_             = dpi;
        const QString unit = recipeOptions.value(QStringLiteral("physicalUnit")).toString();
        task.recipe_->resize_.physical_unit_ =
            unit == QStringLiteral("in")
                ? ExportPhysicalUnit::INCHES
                : (unit == QStringLiteral("cm") ? ExportPhysicalUnit::CENTIMETERS
                                                : ExportPhysicalUnit::MILLIMETERS);
      } else if (resize_mode == QStringLiteral("longEdge")) {
        task.recipe_->resize_.mode_             = ExportResizeMode::LONG_EDGE_PIXELS;
        task.recipe_->resize_.long_edge_pixels_ = sdrMaxLengthSide;
      } else {
        task.recipe_->resize_.mode_ = ExportResizeMode::ORIGINAL_PIXELS;
      }
      if (is_hdr_export) task.recipe_->resize_.maximum_edge_pixels_ = ultraHdrMaxLengthSide;

      // Captures the committed snapshot of the image and reads the output color from its DRT.
      esvc->EnqueueExportTask(task);
      ++summary.queued_count_;
      summary.queued_targets_.emplace_back(elementId, imageId);
    } catch (const std::exception& e) {
      ++summary.skipped_count_;
      if (summary.first_error_.isEmpty()) {
        summary.first_error_ = QString::fromUtf8(e.what());
      }
    } catch (...) {
      ++summary.skipped_count_;
      if (summary.first_error_.isEmpty()) {
        summary.first_error_ = PL_TEXT("Unknown error while preparing export task.").Render();
      }
    }
  }
  return summary;
}

void ImportExportHandler::ResetExportProgressState(const i18n::LocalizedText& status) {
  export_status_text_ = status;
  export_error_details_.clear();
  export_item_statuses_.clear();
  export_item_errors_.clear();
  export_total_     = 0;
  export_completed_ = 0;
  export_succeeded_ = 0;
  export_failed_    = 0;
  export_skipped_   = 0;
  emit ExportStateChanged();
  emit exportStateChanged();
}

void ImportExportHandler::SetExportFailureState(const i18n::LocalizedText& message) {
  export_status_text_ = message;
  export_error_details_.clear();
  export_item_statuses_.clear();
  export_item_errors_.clear();
  emit ExportStateChanged();
  emit exportStateChanged();
  status_->SetTaskState(message, 0, false);
}

bool ImportExportHandler::CanUseHdrExportForTargets(const QVariantList& targetEntries) const {
  const auto targets = CollectExportTargets(targetEntries);
  if (targets.empty() || !library_) {
    return false;
  }
  for (const auto& [elementId, imageId] : targets) {
    if (const auto* item = library_->FindAlbumItem(elementId);
        item != nullptr && (imageId == 0 || item->image_id == imageId) && item->is_hdr) {
      return true;
    }
  }
  return false;
}

}  // namespace alcedo::ui

#undef PL_TEXT
