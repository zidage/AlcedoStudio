//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <functional>
#include <memory>
#include <span>
#include <type_traits>
#include <vector>

#include "image/image.hpp"
#include "sleeve/storage.hpp"
#include "storage/image_pool/image_pool_manager.hpp"
#include "type/type.hpp"

namespace alcedo {
struct ImagePoolSyncErrorResult {
  image_id_t  image_id_;
  std::string message_{""};
};

struct ImagePoolSyncStatus {
  std::vector<image_id_t>               synced_images_{};
  std::vector<ImagePoolSyncErrorResult> failed_images_{};
};


class ImagePoolService {
 private:
  std::unique_ptr<ImagePoolManager> pool_manager_;
  // This should be injected from sleeve service in future
  std::shared_ptr<Storage>   storage_;

  std::mutex                        pool_lock_;

 public:
  ImagePoolService() = delete;
  ImagePoolService(std::shared_ptr<Storage> storage_service, image_id_t start_id);

  ~ImagePoolService() = default;

  template <typename TResult>
  auto Read(image_id_t image_id, std::function<TResult(std::shared_ptr<Image>)> operation)
      -> TResult {
    std::unique_lock lock(pool_lock_);
    if (!pool_manager_) {
      throw std::runtime_error("[ERROR] ImagePoolService: Pool manager is not initialized.");
    }

    // Check if the image exists in the pool
    std::shared_ptr<Image> img = pool_manager_->GetImage(image_id);
    if (!img) {
      // Check in the storage
      auto& img_ctrl = storage_->GetImageStore();
      img            = img_ctrl.GetImageById(image_id);
      if (img) {
        pool_manager_->Insert(img);
      }
    }
    if (!img) {
      throw std::runtime_error(std::format(
          "[ERROR] ImagePoolService: Image with ID {} not found in storage.", image_id));
    }

    if constexpr (std::is_void_v<TResult>) {
      operation(img);
      return;
    } else {
      return operation(img);
    }
  }

  template <typename TResult>
  auto Write(image_id_t image_id, std::function<TResult(std::shared_ptr<Image>)> operation)
      -> std::conditional_t<std::is_void_v<TResult>, ImagePoolSyncStatus,
                            std::pair<TResult, ImagePoolSyncStatus>> {
    std::unique_lock       lock(pool_lock_);
    ImagePoolSyncStatus    status;
    std::shared_ptr<Image> img;

    // Check if the image exists in the pool
    img = pool_manager_->GetImage(image_id);
    if (!img) {
      // Check in the storage
      auto result = storage_->GetImageStore().GetImageById(image_id);
      if (!result) {
        throw std::runtime_error(std::format(
            "[ERROR] ImagePoolService: Image with ID {} not found in storage.", image_id));
      }
      img = result;
      pool_manager_->Insert(img);
    }

    // Perform the operation
    img->MarkSyncState(ImageSyncState::MODIFIED);
    if constexpr (std::is_void_v<TResult>) {
      operation(img);
      status = SyncWithStorage();
      return status;
    } else {
      TResult result = operation(img);
      status         = SyncWithStorage();
      return {result, status};
    }
  }

  template <typename TResult>
  auto Write_NoSync(image_id_t image_id, std::function<TResult(std::shared_ptr<Image>)> operation)
      -> TResult {
    std::unique_lock       lock(pool_lock_);
    std::shared_ptr<Image> img;

    // Check if the image exists in the pool
    img = pool_manager_->GetImage(image_id);
    if (!img) {
      // Check in the storage
      auto result = storage_->GetImageStore().GetImageById(image_id);
      if (!result) {
        throw std::runtime_error(std::format(
            "[ERROR] ImagePoolService: Image with ID {} not found in storage.", image_id));
      }
      img = result;
      pool_manager_->Insert(img);
    }

    // Perform the operation
    img->MarkSyncState(ImageSyncState::MODIFIED);

    if constexpr (std::is_void_v<TResult>) {
      operation(img);
      return;
    } else {
      return operation(img);
    }
  }

  auto CreateAndReturnPinnedEmpty() -> ImagePoolManager::PinnedImageHandle;
  /// Creates an UNSYNCED image, runs @p fill on it, and returns it pinned. The pool lock is held
  /// through @p fill, so SyncWithStorage on another thread never inserts a half-filled image.
  /// @p fill must not call this service.
  auto CreateAndReturnPinned(const std::function<void(Image&)>& fill)
      -> ImagePoolManager::PinnedImageHandle;

  /// True when the project has the image @p image_id: in the pool and not marked for deletion,
  /// or in storage.
  /// @throws std::runtime_error when the pool manager is not initialized.
  auto Contains(image_id_t image_id) -> bool;

  /// Marks the image @p image_id deleted in the pool, or removes its row when the pool does not
  /// hold it. A row that a file still binds stays (#1528).
  void Remove(image_id_t image_id);
  /// Remove for each id of @p image_ids, with one storage statement.
  void RemoveBatch(std::span<const image_id_t> image_ids);
  auto SyncWithStorage() -> ImagePoolSyncStatus;
  /**
   * @brief Pass the images of @p image_ids that have no stored row yet (UNSYNCED in the pool) to
   *        @p write, under the pool lock, and mark them synced when it returns (#1528).
   *
   * SleeveServiceImpl calls it with the images that the files of a sync bind, and writes them in
   * the transaction of the file rows. An id that the pool does not hold, or holds in another
   * state, is not passed.
   * @throws what @p write throws. The images then keep their state, and a later write stores
   *         them.
   */
  void WriteNewImages(std::span<const image_id_t>                                         image_ids,
                      const std::function<void(std::span<const std::shared_ptr<Image>>)>& write);
  auto GetCurrentID() -> image_id_t;
};
};  // namespace alcedo
