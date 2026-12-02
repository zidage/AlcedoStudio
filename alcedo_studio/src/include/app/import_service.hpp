//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "app/mount_file_importer.hpp"
#include "app/ordinary_import_sources.hpp"
#include "app/raw_import_look_source.hpp"
#include "app/sleeve_service.hpp"
#include "concurrency/thread_pool.hpp"
#include "image_pool_service.hpp"
#include "storage/image_pool/image_pool_manager.hpp"
#include "type/supported_file_type.hpp"
#include "type/type.hpp"
#include "utils/diagnostics/error_record.hpp"
#include "utils/import/import_error_code.hpp"
#include "utils/import/import_log.hpp"

namespace alcedo {
class Image;
class PipelineMgmtService;

enum class ImportSortMode : uint8_t {
  NONE      = 0,
  FILE_NAME = 1,  // DEFAULT
  FULL_PATH = 2
};

struct ImportOptions {
  ImportSortMode sort_mode_                        = ImportSortMode::FILE_NAME;

  bool           persist_placeholders_immediately_ = false;

  // If set, record the sequence for deterministic import order.
  bool           write_import_sequence_            = true;

  /// Content categories that import accepts. A file of another category is counted as
  /// excluded_type_. Folder import passes the dialog selection; the file picker allows all.
  ImportCategoryMask allowed_categories_               = kAllImportCategories;
  /// Paths (native form) that import accepts in every category, whatever allowed_categories_
  /// says: the dropped files of a Library drop that also holds folders (issue #757).
  ImportPathSet      any_category_paths_{};

  /// Ordinary imports skip an existing entry for the same source by default.
  bool               skip_duplicates = true;
};

struct ImportProgress {
  uint32_t              total_                = 0;

  // Phase A (fast): created SleeveFile nodes + bindings (image_id -> SleeveFile)
  std::atomic<uint32_t> placeholders_created_ = 0;

  // Phase B (slow): metadata extracted + ImagePool updated + DB updated (as applicable)
  std::atomic<uint32_t> metadata_done_        = 0;

  std::atomic<uint32_t> failed_               = 0;

  /// Subset of failed_: files whose content is not a supported RAW or raster image (CMYK
  /// included). These are expected in a folder import (sidecars, videos) and are reported as
  /// skipped, not as errors.
  std::atomic<uint32_t> unsupported_          = 0;

  /// Subset of failed_: supported files whose content category is not allowed.
  std::atomic<uint32_t> excluded_type_        = 0;

  /// Subset of failed_: files left unread because the job was canceled, both files the
  /// placeholder loop did not reach and queued metadata tasks that had not started.
  std::atomic<uint32_t> canceled_             = 0;

  /// Files whose extension names the RAW category, set before the job starts. The import dialog
  /// shows RAW files and the other files as separate progress rings, and only the extension is
  /// known before a file is read. The other files are total_ - raw_total_.
  uint32_t              raw_total_            = 0;

  /// Subset of metadata_done_: imported files with a RAW extension.
  std::atomic<uint32_t> raw_imported_         = 0;

  /// Subset of failed_: failed files with a RAW extension.
  std::atomic<uint32_t> raw_failed_           = 0;

  /// Files skipped because the source already has an import entry.
  std::atomic<uint32_t> duplicates_skipped     = 0;
  /// Subset of duplicates_skipped with a RAW extension.
  std::atomic<uint32_t> raw_duplicates_skipped = 0;
};

struct ImportError {
  ImportErrorCode code_ = ImportErrorCode::UNKNOWN;
  image_path_t    path_{};
  std::string     message_{};
};

/// The most files that the detail of ImportFilesFailedRecord names; the rest are counted.
inline constexpr std::size_t kImportFilesFailedDetailLimit = 20;

/**
 * @brief The record of the files of an import that cannot be read (#1304), or std::nullopt.
 *
 * The files are the entries of @p snapshot `metadata_failed_` that are errors: an unsupported or
 * not selected file type, a file left unread by Cancel, and a Nikon HE RAW file (its recovery
 * runs after the import) are not. The record is `import_files_failed`; its detail names the
 * count, then each file with its error text, at most kImportFilesFailedDetailLimit lines.
 */
[[nodiscard]] auto           ImportFilesFailedRecord(const ImportLogSnapshot& snapshot)
    -> std::optional<ErrorRecord>;

struct ImportResult {
  uint32_t requested_ = 0;
  uint32_t imported_  = 0;
  uint32_t failed_    = 0;
  /// Subset of failed_: files that are not a supported RAW or raster image.
  uint32_t unsupported_   = 0;
  /// Subset of failed_: supported files whose content category is not allowed.
  uint32_t excluded_type_ = 0;
  /// Subset of failed_: files left unread because the job was canceled.
  uint32_t canceled_      = 0;
  /// Subset of requested_: files with a RAW extension.
  uint32_t raw_requested_ = 0;
  /// Subset of imported_: files with a RAW extension.
  uint32_t raw_imported_  = 0;
  /// Subset of failed_: files with a RAW extension.
  uint32_t raw_failed_    = 0;
  uint32_t duplicates_skipped     = 0;
  uint32_t raw_duplicates_skipped = 0;
};

class ImportJob {
 public:
  using ProgressCallback = std::function<void(const ImportProgress&)>;
  using FinishedCallback = std::function<void(const ImportResult&)>;

  /// Set by the caller to cancel the job. The placeholder loop stops submitting files, and a
  /// queued metadata task that has not started marks its file CANCELED without reading it.
  /// Tasks already reading finish, and their roots are written.
  std::atomic<bool>          canceled_{false};
  std::atomic<bool>          cancelation_acked_{false};
  std::atomic<bool>          submission_closed_{false};
  std::atomic<uint32_t>      metadata_tasks_submitted_{0};
  std::atomic<uint32_t>      metadata_tasks_finished_{0};

  ProgressCallback           on_progress_{};
  FinishedCallback           on_finished_{};

  std::shared_ptr<ImportLog> import_log_ = nullptr;

  /// Live counters of this job, set by ImportToFolder. A caller that coalesces on_progress_
  /// reports reads the latest counts here instead of keeping its own copy.
  std::shared_ptr<ImportProgress> progress_ = nullptr;

  ~ImportJob()                           = default;

  auto IsCancelled() const -> bool { return canceled_.load(); }
  auto IsCancelationAcked() const -> bool { return cancelation_acked_.load(); }
};

class ImportService {
 public:
  virtual ~ImportService() = default;

  virtual auto ImportToFolder(const std::vector<image_path_t>& paths, const image_path_t& dest,
                              const ImportOptions&       options = {},
                              std::shared_ptr<ImportJob> job     = nullptr)
      -> std::shared_ptr<ImportJob>                                                         = 0;

  /// Persist a finished import. Each `metadata_failed_` entry loses its library element and
  /// its placeholder Image, so a failed import writes no Element, FileImage, or Image row;
  /// then the image pool, sleeve file system, and recorded sources are written to storage.
  /// Throws when an image removal or storage write fails.
  virtual void SyncImports(const ImportLogSnapshot& log_snapshot, const image_path_t& dest) = 0;
};

class ImportServiceImpl final : public ImportService, public MountFileImporter {
 public:
  ImportServiceImpl() = delete;
  /// Import with the product Default RAW import look (@ref ProductDefaultRawImportLookSource).
  /// @throws std::invalid_argument when @p pipeline_service is null: every imported image gets
  ///         its history root at import, and only the pipeline service can create it.
  ImportServiceImpl(std::shared_ptr<SleeveServiceImpl>   fs_service,
                    std::shared_ptr<ImagePoolService>    image_pool_service,
                    std::shared_ptr<PipelineMgmtService> pipeline_service)
      : ImportServiceImpl(std::move(fs_service), std::move(image_pool_service),
                          std::move(pipeline_service),
                          std::make_shared<const ProductDefaultRawImportLookSource>()) {}
  /// @param raw_import_look_source Source of the look of each RAW history root, read once at the
  ///        start of each import.
  /// @throws std::invalid_argument when @p pipeline_service or @p raw_import_look_source is null.
  ImportServiceImpl(std::shared_ptr<SleeveServiceImpl>          fs_service,
                    std::shared_ptr<ImagePoolService>           image_pool_service,
                    std::shared_ptr<PipelineMgmtService>        pipeline_service,
                    std::shared_ptr<const RawImportLookSource> raw_import_look_source)
      : fs_service_(std::move(fs_service)),
        image_pool_service_(std::move(image_pool_service)),
        pipeline_service_(std::move(pipeline_service)),
        raw_import_look_source_(std::move(raw_import_look_source)) {
    if (!pipeline_service_) {
      throw std::invalid_argument("ImportServiceImpl: pipeline service is required");
    }
    if (!raw_import_look_source_) {
      throw std::invalid_argument("ImportServiceImpl: RAW import look source is required");
    }
  }

  ~ImportServiceImpl() = default;

  std::shared_ptr<SleeveServiceImpl>    fs_service_;

  std::shared_ptr<ImagePoolService> image_pool_service_ = nullptr;

  /// Assembles and saves full operator params (including image-local RAW/lens/CCT) and creates
  /// the image's history root after metadata extraction succeeds.
  std::shared_ptr<PipelineMgmtService> pipeline_service_ = nullptr;

 private:
  /// Look of the RAW history roots (#918): settings in the application, the product Default in
  /// tests and tools. ImportToFolder reads it once per import, on the caller's thread.
  std::shared_ptr<const RawImportLookSource> raw_import_look_source_ = nullptr;

 public:
  /// Metadata workers: open RAW headers, read the HDR probe bytes and encode history roots.
  /// The work is short file reads plus CPU, so it scales with the logical core count.
  ThreadPool thread_pool_{std::max<size_t>(8, std::thread::hardware_concurrency())};

  /// Runs the placeholder loop of each import (sleeve element + pinned Image per file, then one
  /// metadata task on thread_pool_), so ImportToFolder returns without walking the file list on
  /// the caller's (UI) thread. Declared after thread_pool_: it is destroyed first, and its
  /// destructor finishes a running loop while thread_pool_ still accepts the loop's tasks.
  ThreadPool submission_thread_{1};

  /// Start an import and return @p job (or a new job) without waiting for the placeholders: the
  /// placeholder loop runs on submission_thread_, metadata extraction on thread_pool_.
  /// job->on_progress_ reports the placeholder count while the loop runs, and job->on_finished_
  /// fires once every file is imported or failed.
  /// @throws SleeveOperationError with kMountedFolderStructureIsReadOnly when @p dest is a mounted
  ///         folder, before any source file is read and with no job started.
  auto ImportToFolder(const std::vector<image_path_t>& paths, const image_path_t& dest,
                      const ImportOptions& options = {}, std::shared_ptr<ImportJob> job = nullptr)
      -> std::shared_ptr<ImportJob> override;

  void SyncImports(const ImportLogSnapshot& log_snapshot, const image_path_t& dest) override;

  /// The import of ImportToFolder for the new files of a mount scan: each file gets the mount id
  /// and the home folder of its request. Waits for the import, then runs SyncImports.
  auto ImportMountedFiles(std::span<const MountFileImportRequest> requests)
      -> std::vector<MountFileImportOutcome> override;

 private:
  /// Creates the library element of the file @p index of an import, with the name @p file_name,
  /// inside the lock of the sleeve service. Throws or returns empty when placement fails.
  using FilePlacement = std::function<std::shared_ptr<SleeveElement>(
      FileSystem& fs, std::size_t index, const file_name_t& file_name)>;

  void StartImport(const std::vector<image_path_t>& paths, FilePlacement placement,
                   ImportOptions options, const std::shared_ptr<ImportJob>& job,
                   std::shared_ptr<OrdinaryImportSources> sources = nullptr);

  void CreatePlaceholdersAndSubmit(const std::vector<image_path_t>&              paths,
                                   const FilePlacement&                          placement,
                                   const std::shared_ptr<ImportJob>&             job,
                                   const std::shared_ptr<ImportLog>&             import_log,
                                   const std::shared_ptr<ImportProgress>&        progress,
                                   const ImportOptions&                          options,
                                   const std::shared_ptr<OrdinaryImportSources>& sources,
                                   const std::shared_ptr<const RawImportLook>&   raw_import_look);
};
};  // namespace alcedo
