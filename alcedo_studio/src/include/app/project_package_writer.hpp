//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QString>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

#include "app/project_service.hpp"

namespace alcedo {

enum class ProjectSaveStep { kComplete, kPrepare, kCapture, kMetadata, kPublish };

struct ProjectSaveResult {
  ProjectSaveStep    step = ProjectSaveStep::kComplete;
  QString            error;
  std::exception_ptr package_conflict;
  [[nodiscard]] auto succeeded() const -> bool { return step == ProjectSaveStep::kComplete; }
};

/// Serial publisher for one live project. The runtime owner retires it before releasing the
/// workspace. All requests are immediate and complete in submission order.
class ProjectPackageWriter {
 public:
  enum class Publication { kReplace, kRequireCurrent, kSkip };
  using Prepare    = std::function<void()>;
  using Completion = std::function<void(ProjectSaveResult)>;

  ProjectPackageWriter(std::shared_ptr<ProjectService> project, std::filesystem::path meta_path,
                       std::filesystem::path       package_path,
                       std::shared_ptr<std::mutex> publication_mutex);
  ~ProjectPackageWriter();
  ProjectPackageWriter(const ProjectPackageWriter&)                                  = delete;
  auto               operator=(const ProjectPackageWriter&) -> ProjectPackageWriter& = delete;

  /// Stop admission, drain accepted saves, and join. Only the runtime owner calls this.
  void               Stop();

  /// Runs @p prepare and capture on the writer thread. Completion runs there too, except
  /// that a retired writer reports rejection on the calling thread. A prepare
  /// exception stops the save and is returned with the failed step.
  void               RequestSave(Publication publication, Prepare prepare, Completion completion);
  /// Waits for the same worker from an existing immediate caller. Never call on the writer.
  /// Calls @p on_saved on the writer before the next request starts.
  [[nodiscard]] auto SaveAndWait(Publication publication, Prepare prepare = {},
                                 std::function<void()> on_saved = {}) -> ProjectSaveResult;

 private:
  struct Request {
    Publication publication;
    Prepare     prepare;
    Completion  completion;
  };

  void                                  Run();
  auto                                  Save(const Request& request) -> ProjectSaveResult;

  const std::shared_ptr<ProjectService> project_;
  const std::filesystem::path           meta_path_;
  const std::filesystem::path           package_path_;
  const std::shared_ptr<std::mutex>     publication_mutex_;
  std::mutex                            mutex_;
  std::condition_variable               ready_;
  std::deque<Request>                   requests_;
  std::atomic<bool>                     stopping_{false};
  std::thread                           worker_;
};

}  // namespace alcedo
