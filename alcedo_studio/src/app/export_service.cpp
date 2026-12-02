//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "app/export_service.hpp"

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#include <Windows.h>
#else
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#endif

#include "edit/runtime/drt_display.hpp"
#include "image/image.hpp"
#include "image/image_buffer.hpp"
#include "io/image/image_loader.hpp"
#include "io/image/image_writer.hpp"
#include "sleeve/sleeve_filesystem.hpp"
#include "type/type.hpp"

#include "app/pipeline_service.hpp"

namespace alcedo {
namespace {

auto HasExportMetadata(const ExifDisplayMetaData& metadata) -> bool {
  return !metadata.make_.empty() || !metadata.model_.empty() || !metadata.lens_.empty() ||
         !metadata.lens_make_.empty() || !metadata.date_time_str_.empty() ||
         metadata.aperture_ > 0.0f || metadata.focal_ > 0.0f || metadata.focal_35mm_ > 0.0f ||
         metadata.focus_distance_m_ > 0.0f || metadata.iso_ > 0 ||
         (metadata.shutter_speed_.first > 0 && metadata.shutter_speed_.second > 0) ||
         ExifDisplayMetaData::NormalizeRating(metadata.rating_) > 0;
}

auto ResolveImageExportMetadata(const std::shared_ptr<Image>& image)
    -> std::optional<ExifDisplayMetaData> {
  if (!image) {
    return std::nullopt;
  }
  ExifDisplayMetaData metadata;
  if (image->has_exif_display_.load()) {
    metadata = image->exif_display_;
  } else if (image->has_exif_json_.load()) {
    metadata.FromJson(image->exif_json_);
  } else {
    return std::nullopt;
  }
  metadata.rating_ = ExifDisplayMetaData::NormalizeRating(metadata.rating_);
  return HasExportMetadata(metadata) ? std::optional<ExifDisplayMetaData>(std::move(metadata))
                                     : std::nullopt;
}

auto PathToUtf8(const std::filesystem::path& path) -> std::string {
  const std::u8string text = path.u8string();
  return {reinterpret_cast<const char*>(text.data()), text.size()};
}

auto TemporaryExportPath(const std::filesystem::path& final_path, image_id_t image_id)
    -> std::filesystem::path {
  static std::atomic_uint64_t next_temporary_id{0};
  const auto temporary_id = next_temporary_id.fetch_add(1, std::memory_order_relaxed);
  const auto name = final_path.stem().wstring() + L".alcedo-export-" + std::to_wstring(image_id) +
                    L"-" + std::to_wstring(temporary_id) + L".tmp" +
                    final_path.extension().wstring();
  return final_path.parent_path() / name;
}

}  // namespace

auto ExportErrorRecord(bool source_missing, std::string_view failed_stage, std::string_view message)
    -> ErrorRecord {
  if (source_missing) {
    return MakeErrorRecord(ErrorCategory::SourceFileMissing, std::string(message));
  }
  ErrorRecord record = ErrorRecordFromMessage(message);
  if (record.category != ErrorCategory::Unclassified) {
    return record;
  }
  const bool writes_output = failed_stage == "prepare-output" || failed_stage == "encode" ||
                             failed_stage == "verify" || failed_stage == "commit";
  return MakeErrorRecord(
      writes_output ? ErrorCategory::FileWriteFailed : ErrorCategory::ExportFailed,
      std::string(message));
}

void CommitExportFile(const std::filesystem::path& temporary_path,
                      const std::filesystem::path& final_path,
                      ExportCollisionPolicy        collision_policy) {
  constexpr const char* kAlreadyExists = "ExportService: output file already exists";
#if defined(_WIN32)
  // Without MOVEFILE_REPLACE_EXISTING the move fails when final_path exists, in one step.
  DWORD flags = MOVEFILE_WRITE_THROUGH;
  if (collision_policy == ExportCollisionPolicy::REPLACE) flags |= MOVEFILE_REPLACE_EXISTING;
  if (!MoveFileExW(temporary_path.c_str(), final_path.c_str(), flags)) {
    const DWORD error = GetLastError();
    if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS) {
      throw std::runtime_error(kAlreadyExists);
    }
    throw std::system_error(static_cast<int>(error), std::system_category(),
                            "ExportService: cannot commit output file");
  }
#else
  if (collision_policy == ExportCollisionPolicy::REPLACE) {
    std::error_code rename_error;
    std::filesystem::rename(temporary_path, final_path, rename_error);
    if (rename_error) {
      throw std::runtime_error("ExportService: cannot commit output file: " +
                               rename_error.message());
    }
    return;
  }

  // FAIL: the kernel refuses the rename when final_path exists, so a file created by another
  // process after any earlier check is never replaced. std::filesystem::rename replaces silently.
#if defined(__APPLE__)
  const int commit_result =
      renameatx_np(AT_FDCWD, temporary_path.c_str(), AT_FDCWD, final_path.c_str(), RENAME_EXCL);
#elif defined(__linux__) && defined(RENAME_NOREPLACE)
  const int commit_result =
      renameat2(AT_FDCWD, temporary_path.c_str(), AT_FDCWD, final_path.c_str(), RENAME_NOREPLACE);
#else
  // link() fails with EEXIST when final_path exists; the temporary name is removed afterwards.
  const int commit_result = link(temporary_path.c_str(), final_path.c_str());
  if (commit_result == 0 && unlink(temporary_path.c_str()) != 0) {
    throw std::runtime_error(std::string("ExportService: cannot remove temporary output file: ") +
                             std::strerror(errno));
  }
#endif
  if (commit_result != 0) {
    const int error = errno;
    if (error == EEXIST) throw std::runtime_error(kAlreadyExists);
    throw std::runtime_error(std::string("ExportService: cannot commit output file: ") +
                             std::strerror(error));
  }
#endif
}

ExportService::ExportService(std::shared_ptr<SleeveServiceImpl>   sleeve_service,
                             std::shared_ptr<ImagePoolService>    image_pool_service,
                             std::shared_ptr<PipelineMgmtService> pipeline_service)
    : sleeve_service_(std::move(sleeve_service)),
      image_pool_service_(std::move(image_pool_service)),
      pipeline_service_(std::move(pipeline_service)),
      executors_(kExportExecutorCount,
                 pipeline_service_ ? pipeline_service_->GetBatchAcceleratorBackendPreference()
                                   : AcceleratorBackendPreference::TestDefault,
                 pipeline_service_ ? pipeline_service_->LutResources() : nullptr,
                 pipeline_service_ ? pipeline_service_->MaskAssets() : nullptr),
      render_scheduler_(executors_.Size()) {}

void ExportService::EnqueueExportTask(const ExportTask& task) {
  if (!task.recipe_.has_value()) {
    throw std::runtime_error("ExportService: export recipe must be complete before scheduling");
  }
  if (!pipeline_service_) {
    throw std::runtime_error("ExportService: pipeline service is unavailable");
  }
  auto         snapshot = pipeline_service_->AcquireCommittedSnapshot(task.sleeve_id_);
  QueuedExport queued{.task_ = task, .snapshot_ = snapshot};
  auto&        recipe = *queued.task_.recipe_;
  if (!recipe.output_color_.has_value()) {
    const auto* drt = snapshot->Document().Drt();
    if (drt == nullptr) {
      throw std::runtime_error("ExportService: committed document of element " +
                               std::to_string(task.sleeve_id_) + " has no DRT node");
    }
    recipe.output_color_ = ExportColorProfileFromDrt(drt->Params().Params());
  }
  RequireResolvedExportOutputColor(recipe);
  std::lock_guard<std::mutex> lock(queue_mutex_);
  export_queue_.push_back(std::move(queued));
}

void ExportService::EnqueueMissingPhotoTask(sl_element_id_t sleeve_id, image_id_t image_id) {
  QueuedExport queued;
  queued.task_.sleeve_id_ = sleeve_id;
  queued.task_.image_id_  = image_id;
  queued.source_missing_  = true;
  std::lock_guard<std::mutex> lock(queue_mutex_);
  export_queue_.push_back(std::move(queued));
}

auto ExportService::RunExportRenderTask(const QueuedExport& queued) -> ExportResult {
  const auto&  task = queued.task_;
  ExportResult result;
  const auto   missing_photo = [&result, &task]() {
    result.source_missing_ = true;
    result.failed_stage_   = "load-source";
    result.message_        = "ExportService: the photo " + std::to_string(task.sleeve_id_) +
                      " is no longer in the project";
    return result;
  };
  if (queued.source_missing_) {
    return missing_photo();
  }
  if (!task.recipe_.has_value()) {
    result.message_      = "ExportService: export recipe is required";
    result.failed_stage_ = "prepare-recipe";
    return result;
  }
  ExportRecipe recipe = *task.recipe_;
  try {
    RequireResolvedExportOutputColor(recipe);
  } catch (const std::exception& error) {
    result.message_      = error.what();
    result.failed_stage_ = "prepare-recipe";
    return result;
  }
  auto         final_path = recipe.codec_.export_path_;
  std::filesystem::path temporary_path;
  result.output_path_ = final_path;
  std::error_code cleanup_error;

  std::string stage = "prepare-name";
  try {
    if (final_path.empty() || final_path.filename().empty()) {
      throw std::runtime_error("ExportService: output path must contain a file name");
    }
    if (task.file_name_context_.has_value()) {
      auto name_context = *task.file_name_context_;
      if (name_context.source_stem_.empty()) {
        name_context.source_stem_ = final_path.stem().wstring();
      }
      const auto resolved_name =
          ResolveExportFileName(recipe.file_name_, name_context, recipe.codec_.format_);
      if (!resolved_name.success_) {
        throw std::runtime_error("ExportService: " + resolved_name.message_);
      }
      final_path          = final_path.parent_path() / resolved_name.file_name_;
      result.output_path_ = final_path;
    }
    temporary_path = TemporaryExportPath(final_path, task.image_id_);
    std::filesystem::remove(temporary_path, cleanup_error);

    stage = "load-source";
    // The photo can leave the project between the enqueue and the render.
    if (!image_pool_service_->Contains(task.image_id_)) {
      return missing_photo();
    }
    auto source_img = image_pool_service_->Read<std::shared_ptr<Image>>(
        task.image_id_, [](const std::shared_ptr<Image>& img) { return img; });
    if (!source_img) {
      throw std::runtime_error("[ERROR] ExportService: Failed to load image for id " +
                               std::to_string(task.image_id_));
    }
    auto            img_src_path = source_img->image_path_;
    // Only a source file that does not exist is missing; any other status error is left to the
    // decoder, which reports it as an ordinary failure.
    std::error_code source_error;
    if (std::filesystem::status(img_src_path, source_error).type() ==
        std::filesystem::file_type::not_found) {
      result.source_missing_ = true;
      result.failed_stage_   = std::move(stage);
      result.message_ =
          "ExportService: the source file " + PathToUtf8(img_src_path) + " does not exist";
      return result;
    }
    const auto export_metadata = ResolveImageExportMetadata(source_img);

    stage                      = "render";
    // Create a pipeline task for export
    PipelineTask render_task;
    // To avoid reading too many images into memory at once, we let the pipeline load the image
    // So we create a dummy Image object with only the path set
    render_task.input_desc_           = std::make_shared<Image>(img_src_path, ImageType::DEFAULT);
    render_task.snapshot_             = queued.snapshot_;
    // The render takes this service's executor for the whole task and returns it when the task
    // ends on any path.
    auto executor_index                     = std::make_shared<std::optional<std::size_t>>();
    render_task.prepare_                    = [this, executor_index](PipelineTask& prepared) {
      auto [index, executor]      = executors_.Take();
      *executor_index             = index;
      prepared.pipeline_executor_ = std::move(executor);
      return true;
    };
    render_task.on_complete_ = [this, executor_index](bool, std::string) {
      if (executor_index->has_value()) {
        executors_.Return(**executor_index);
      }
    };
    render_task.options_.is_blocking_ = true;
    render_task.options_.is_callback_ = false;

    // Use full res export, even though the task requires resizing,
    // to benefit from the super sampling
    render_task.options_.render_desc_.render_type_ = RenderType::FULL_RES_EXPORT;
    render_task.options_.export_output_color_      = recipe.output_color_;
    // Set export options in the pipeline executor
    auto render_promise = std::make_shared<std::promise<std::shared_ptr<ImageBuffer>>>();
    render_task.result_ = render_promise;
    auto render_future  = render_promise->get_future();
    // Schedule the render task
    render_scheduler_.ScheduleTask(std::move(render_task));

    std::shared_ptr<ImageBuffer> rendered_image;
    try {
      // Wait for the render to complete
      rendered_image = render_future.get();
    } catch (...) {
      throw;
    }

    stage = "prepare-output";
    const auto  effective_profile = recipe.icc_ == ExportIccPolicy::OMIT
                                       ? std::optional<ExportColorProfileConfig>{}
                                       : recipe.output_color_;
    const bool  wrote_ultra_hdr =
        ImageWriter::ShouldWriteUltraHdr(recipe.codec_, recipe.output_color_);
    stage                      = "encode";
    recipe.codec_.export_path_ = temporary_path;
    ImageWriter::WriteImageToPath(img_src_path, rendered_image, recipe, recipe.output_color_,
                                  export_metadata);

    stage = "verify";
    std::error_code file_error;
    if (!std::filesystem::is_regular_file(temporary_path, file_error) || file_error ||
        std::filesystem::file_size(temporary_path, file_error) == 0 || file_error) {
      throw std::runtime_error("ExportService: encoded temporary file is missing or empty");
    }

    stage = "commit";
    CommitExportFile(temporary_path, final_path, recipe.collision_);
    result.success_                        = true;
    result.wrote_ultra_hdr_                = wrote_ultra_hdr;
    result.used_embedded_profile_fallback_ = false;
    result.metadata_written_ =
        recipe.metadata_.mode_ == ExportMetadataMode::STANDARD && export_metadata.has_value();
    result.icc_embedded_ =
        recipe.icc_ == ExportIccPolicy::EMBED_OUTPUT_PROFILE && effective_profile.has_value();
    result.resolution_tags_written_ = recipe.resize_.dpi_ > 0.0;
    return result;
  } catch (const std::exception& error) {
    if (!temporary_path.empty()) std::filesystem::remove(temporary_path, cleanup_error);
    result.success_      = false;
    result.failed_stage_ = std::move(stage);
    result.message_      = error.what();
    return result;
  } catch (...) {
    if (!temporary_path.empty()) std::filesystem::remove(temporary_path, cleanup_error);
    result.success_      = false;
    result.failed_stage_ = std::move(stage);
    result.message_      = "Unknown export error";
    return result;
  }
}

void ExportService::ExportAll(
    std::function<void(std::shared_ptr<std::vector<ExportResult>>)> callback) {
  ExportAll({}, std::move(callback));
}

void ExportService::ExportAll(
    std::function<void(const ExportProgress&)>                      progress_callback,
    std::function<void(std::shared_ptr<std::vector<ExportResult>>)> callback) {
  auto                      results = std::make_shared<std::vector<ExportResult>>();
  std::vector<QueuedExport> tasks;

  {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    tasks.reserve(export_queue_.size());
    while (!export_queue_.empty()) {
      tasks.push_back(export_queue_.front());
      export_queue_.pop_front();
    }
  }

  const size_t queue_size = tasks.size();
  if (queue_size == 0) {
    try {
      callback(results);
    } catch (...) {
    }
    return;
  }

  results->resize(queue_size);

  auto completed = std::make_shared<std::atomic_size_t>(0);
  auto succeeded = std::make_shared<std::atomic_size_t>(0);
  auto failed    = std::make_shared<std::atomic_size_t>(0);
  for (size_t task_index = 0; task_index < tasks.size(); ++task_index) {
    auto queued = std::move(tasks[task_index]);
    // Export in thread pool
    export_thread_pool_.Submit([this, queued = std::move(queued), results, progress_callback,
                                callback, completed, succeeded, failed, queue_size, task_index]() {
      const auto& task = queued.task_;
      if (progress_callback) {
        try {
          progress_callback(ExportProgress{
              .total_        = queue_size,
              .completed_    = completed->load(std::memory_order_acquire),
              .succeeded_    = succeeded->load(std::memory_order_acquire),
              .failed_       = failed->load(std::memory_order_acquire),
              .sleeve_id_    = task.sleeve_id_,
              .image_id_     = task.image_id_,
              .task_started_ = true,
          });
        } catch (...) {
        }
      }

      ExportResult result;
      // Do export, this call will block until done
      try {
        result = RunExportRenderTask(queued);
      } catch (const std::exception& e) {
        result.success_ = false;
        result.message_ = e.what();
      } catch (...) {
        result.success_ = false;
        result.message_ = "Unknown export error";
      }

      const bool export_ok      = result.success_;
      const bool source_missing = result.source_missing_;
      std::string failure_message = export_ok ? std::string{} : result.message_;
      std::string failed_stage    = export_ok ? std::string{} : result.failed_stage_;

      // Store result
      {
        std::lock_guard<std::mutex> res_lock(result_mutex_);
        (*results)[task_index] = std::move(result);
      }

      if (export_ok) {
        succeeded->fetch_add(1, std::memory_order_acq_rel);
      } else {
        failed->fetch_add(1, std::memory_order_acq_rel);
      }

      // If all done, call the callback
      const size_t finished = completed->fetch_add(1, std::memory_order_acq_rel) + 1;
      if (progress_callback) {
        try {
          progress_callback(ExportProgress{
              .total_               = queue_size,
              .completed_           = finished,
              .succeeded_           = succeeded->load(std::memory_order_acquire),
              .failed_              = failed->load(std::memory_order_acquire),
              .sleeve_id_           = task.sleeve_id_,
              .image_id_            = task.image_id_,
              .task_finished_       = true,
              .task_success_        = export_ok,
              .task_source_missing_ = source_missing,
              .task_failed_stage_   = std::move(failed_stage),
              .task_message_        = std::move(failure_message),
          });
        } catch (...) {
        }
      }
      if (finished == queue_size) {
        // The Vulkan exports of the queue kept their device memory for the next export (#1283).
        executors_.ReleaseBindings();
        try {
          callback(results);
        } catch (...) {
        }
      }
    });
  }
};
};  // namespace alcedo
