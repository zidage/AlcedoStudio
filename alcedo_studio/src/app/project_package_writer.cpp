//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/project_package_writer.hpp"

#include <QTemporaryDir>
#include <exception>
#include <future>
#include <utility>

#include "app/project_package_service.hpp"
#include "ui/alcedo_main/album_backend/path_utils.hpp"

namespace alcedo {

ProjectPackageWriter::ProjectPackageWriter(std::shared_ptr<ProjectService> project,
                                           std::filesystem::path           meta_path,
                                           std::filesystem::path           package_path,
                                           std::shared_ptr<std::mutex>     publication_mutex)
    : project_(std::move(project)),
      meta_path_(std::move(meta_path)),
      package_path_(std::move(package_path)),
      publication_mutex_(std::move(publication_mutex)),
      worker_([this] { Run(); }) {}

ProjectPackageWriter::~ProjectPackageWriter() { Stop(); }

void ProjectPackageWriter::Stop() {
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
  }
  ready_.notify_one();
  if (worker_.joinable()) {
    worker_.join();
  }
}

void ProjectPackageWriter::RequestSave(Publication publication, Prepare prepare,
                                       Completion completion) {
  std::unique_lock lock(mutex_);
  if (stopping_) {
    lock.unlock();
    if (completion) {
      completion({ProjectSaveStep::kPrepare, QStringLiteral("The project has closed.")});
    }
    return;
  }
  requests_.push_back({publication, std::move(prepare), std::move(completion)});
  lock.unlock();
  ready_.notify_one();
}

auto ProjectPackageWriter::SaveAndWait(Publication publication, Prepare prepare,
                                       std::function<void()> on_saved) -> ProjectSaveResult {
  auto completion = std::make_shared<std::promise<ProjectSaveResult>>();
  auto result     = completion->get_future();
  RequestSave(publication, std::move(prepare),
              [completion, on_saved = std::move(on_saved)](ProjectSaveResult save) {
                if (save.succeeded() && on_saved) {
                  on_saved();
                }
                completion->set_value(std::move(save));
              });
  return result.get();
}

/// Take the next request before capture. Later requests will observe their own save result.
void ProjectPackageWriter::Run() {
  for (;;) {
    std::unique_lock lock(mutex_);
    ready_.wait(lock, [this] { return stopping_ || !requests_.empty(); });
    if (requests_.empty()) {
      return;
    }
    auto request = std::move(requests_.front());
    requests_.pop_front();
    lock.unlock();
    auto result = Save(request);
    if (request.completion) {
      request.completion(std::move(result));
    }
  }
}

/// Stage the database and its metadata together before replacing the portable file.
auto ProjectPackageWriter::Save(const Request& request) -> ProjectSaveResult {
  auto            step = ProjectSaveStep::kPrepare;
  std::lock_guard lock(*publication_mutex_);
  try {
    if (request.prepare) {
      request.prepare();
    }
    if (request.publication == Publication::kSkip || meta_path_.empty()) {
      return {};
    }
    if (package_path_.empty()) {
      step = ProjectSaveStep::kMetadata;
      project_->SaveProject(meta_path_);
      return {};
    }

    step                         = ProjectSaveStep::kCapture;
    const auto          packages = project_->GetProjectPackageService();
    QString             error;
    // The runtime keeps this workspace locked until the writer joins. Other sessions can sweep
    // abandoned workspaces without removing a closed snapshot that this writer is about to pack.
    const auto          pattern = project_->GetDBPath().parent_path() / "package-save-XXXXXX";
    const QTemporaryDir staging(ui::album_util::PathToQString(pattern));
    if (!staging.isValid()) {
      return {step, staging.errorString()};
    }
    const auto staged   = ui::album_util::QStringToFsPath(staging.path());
    const auto snapshot = staged / "project.db";
    const auto metadata = staged / "project.json";
    if (!packages->CreateLiveDbSnapshot(project_, snapshot, &error)) {
      return {step, error};
    }

    step = ProjectSaveStep::kMetadata;
    project_->WritePackageMetadata(metadata, snapshot);

    step = ProjectSaveStep::kPublish;
    const bool published =
        request.publication == Publication::kRequireCurrent
            ? packages->SaveMaintenanceMarks(package_path_, metadata, snapshot, &error)
            : packages->SaveProjectPackage(package_path_, metadata, snapshot, &error);
    return published ? ProjectSaveResult{} : ProjectSaveResult{step, error};
  } catch (const project_pack::PackedProjectChanged&) {
    // The existing Maintenance job reports this conflict separately from an I/O failure.
    return {step, QString(), std::current_exception()};
  } catch (const std::exception& error) {
    return {step, QString::fromUtf8(error.what())};
  } catch (...) {
    return {step, QStringLiteral("Unknown project save error.")};
  }
}

}  // namespace alcedo
