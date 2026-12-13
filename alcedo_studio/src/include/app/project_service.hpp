//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "app/ai_sidecar_runtime_service.hpp"
#include "app/album_browse_service.hpp"
#include "app/mount_service.hpp"
#include "app/photo_stack_service.hpp"
#include "app/project_recovery_store.hpp"
#include "app/sleeve_filter_service.hpp"
#include "app/sleeve_service.hpp"
#include "image_pool_service.hpp"
#include "sleeve/photo_stack.hpp"
#include "sleeve/storage.hpp"
#include "type/type.hpp"

namespace alcedo {
class ProjectPackageService;
enum class ProjectOpenMode {
  kLoadOrCreate = 0,
  kLoadExisting,
  kCreateNew,
};

class ProjectService {
 public:
  ProjectService(const std::filesystem::path& db_path, const std::filesystem::path& meta_path,
                 ProjectOpenMode open_mode = ProjectOpenMode::kLoadOrCreate);
  ~ProjectService();

  void SaveProject(const std::filesystem::path& meta_path);
  /// Write portable metadata for a private database copy without changing live project paths.
  void WritePackageMetadata(const std::filesystem::path& metadata_path,
                            const std::filesystem::path& snapshot_path);
  /// Update only the data summary of staged package metadata through its existing owner.
  /// Keeps project identity and counters. Throws on invalid JSON or a failed checked write.
  static void RefreshPackageDataSummary(const std::filesystem::path& meta_path, Storage& storage);
  void LoadProject(const std::filesystem::path& meta_path);
  /// The loader binds recovery before it shares this project with the runtime owners.
  void SetRecoveryStore(std::shared_ptr<ProjectRecoveryStore> store) {
    recovery_store_ = std::move(store);
  }
  [[nodiscard]] auto GetRecoveryStore() const -> const std::shared_ptr<ProjectRecoveryStore>& {
    return recovery_store_;
  }
  /// Verify the journal identity or supply it for an empty or older base without a stored UUID.
  void UseRecoveryIdentity(const std::string& uuid);
  /// Replay a committed rating through the image store before publishing this runtime.
  void ReplayRecoveryRating(ProjectRatingRecoveryRecord record);

  auto GetStorage() const -> std::shared_ptr<Storage> { return storage_; }

  auto GetSleeveService() const -> std::shared_ptr<SleeveServiceImpl> { return sleeve_service_; }
  auto GetImagePoolService() const -> std::shared_ptr<ImagePoolService> {
    return pool_service_;
  }
  auto GetSleeveFilterService() const -> std::shared_ptr<SleeveFilterService> {
    return filter_service_;
  }
  auto GetAlbumBrowseService() const -> std::shared_ptr<AlbumBrowseService> {
    return browse_service_;
  }
  /// Shared project command service. Outstanding callers keep the underlying storage alive.
  auto GetPhotoStackService() const -> std::shared_ptr<PhotoStackService> {
    return photo_stack_service_;
  }
  auto GetProjectPackageService() const -> std::shared_ptr<ProjectPackageService> {
    return package_service_;
  }
  /// The photo stacks that the last open of this project found damaged, in stack ID order
  /// (#1535). Library reads show their members as ordinary photos. Empty for a new project.
  auto DamagedPhotoStacksAtOpen() const -> const std::vector<DamagedPhotoStack>& {
    return damaged_photo_stacks_;
  }
  /// The mounted folders of this project (Mounted Folder Plan, MF4).
  auto GetMountService() const -> std::shared_ptr<MountService> { return mount_service_; }
  auto GetAiSidecarRuntimeService() const -> std::shared_ptr<AiSidecarRuntimeService>;

  /// QSettings key of "Keep AI model loaded": seconds the AI sidecar keeps running after its
  /// last use. 0 stops it at once, -1 keeps it until the project closes.
  static constexpr const char* kAiSidecarIdleStopSecondsKey     = "ai/sidecarIdleStopSeconds";
  static constexpr int         kDefaultAiSidecarIdleStopSeconds = 30;
  /// @p seconds when it is one of the setting values (0, 30, 60, 300, 900, -1), else the default.
  [[nodiscard]] static auto    NormalizedAiSidecarIdleStopSeconds(int seconds) -> int;
  /// Applies the "Keep AI model loaded" value @p seconds (normalized as above) to the runtime
  /// service of this project, at once. Call on the UI thread. Does not write the setting.
  void                         SetAiSidecarIdleStopSeconds(int seconds);
  /// Stop and release the AI sidecar runtime of this project. The runtime stops on its owner
  /// (UI) thread, so a caller that destroys the project on another thread calls this on the UI
  /// thread first; the destructor then has no UI-thread work left.
  void StopAiSidecarRuntime();

  auto GetDBPath() const -> const std::filesystem::path& { return db_path_; }
  auto GetMetaPath() const -> const std::filesystem::path& { return meta_path_; }
  auto GetProjectUUID() const -> const std::string& { return project_uuid_; }

 private:
  void                                  RecreateSleeveService(sl_element_id_t start_id);
  void                                  RegisterSemanticSearchProvider();

  std::filesystem::path                 db_path_;
  std::filesystem::path                 meta_path_;
  std::string                           project_uuid_;
  bool                                  project_uuid_from_metadata_ = false;
  std::shared_ptr<Storage>       storage_;
  std::shared_ptr<SleeveServiceImpl>    sleeve_service_;
  // TODO: Add ImagePoolService and store its start_id into the metadata
  std::shared_ptr<ImagePoolService>      pool_service_;
  std::shared_ptr<SleeveFilterService>   filter_service_;
  std::shared_ptr<AlbumBrowseService>    browse_service_;
  std::shared_ptr<PhotoStackService>               photo_stack_service_;
  std::shared_ptr<ProjectPackageService> package_service_;
  std::shared_ptr<ProjectRecoveryStore> recovery_store_;
  std::shared_ptr<MountService>                    mount_service_;
  std::vector<DamagedPhotoStack>                   damaged_photo_stacks_;
  // A rating batch saves from a worker thread while the UI thread can also save.
  std::mutex                             save_project_mutex_;
  mutable std::mutex                     ai_sidecar_runtime_mutex_;
  mutable std::shared_ptr<AiSidecarRuntimeService> ai_sidecar_runtime_service_;
};
};  // namespace alcedo
