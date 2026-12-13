//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "image/image.hpp"
#include "storage/store/store_types.hpp"
#include "storage/image_pool/image_pool_manager.hpp"
#include "storage/mapper/image/image_mapper.hpp"
#include "type/type.hpp"

namespace alcedo {
class ImageStore {
 private:
  ConnectionGuard guard_;
  ImageMapper    image_mapper_;

 public:
  ImageStore(ConnectionGuard&& guard);
  void CaptureImagePool(const std::shared_ptr<ImagePoolManager> image_pool);
  void AddImage(const std::shared_ptr<Image> image);
  // Bulk-insert a batch of images in a single transaction. Callers that persist more
  // than one image (e.g. import sync) should prefer this over the per-row AddImage,
  // since one transaction for N rows is dramatically cheaper in DuckDB than N.
  void AddImages(std::span<const std::shared_ptr<Image>> images);
  /// RemoveImagesByIds for one image.
  void RemoveImageById(const image_id_t remove_id);
  /// Delete the Image rows of @p remove_ids that no FileImage row binds (#1528). The row of an
  /// image that a file still binds stays. Runs one DELETE under the connection lock; throws when
  /// DuckDB rejects the statement.
  void RemoveImagesByIds(std::span<const image_id_t> remove_ids);
  /// Delete every Image row that no FileImage row references. Such a row belongs to no
  /// library file, so nothing can display or edit it. Runs one DELETE under the connection
  /// lock; throws when DuckDB rejects the statement.
  void RemoveImagesWithoutFileBinding();
  /// Insert the rows of @p images with multi-row statements. The caller owns the connection, the
  /// database lock, and the transaction.
  static void InsertImagesInTransaction(duckdb_connection&                      connection,
                                        std::span<const std::shared_ptr<Image>> images);
  /// Remove only the nominated Images whose last file binding is gone, in one DELETE. The
  /// caller owns the connection, database lock, and transaction.
  static void RemoveUnreferencedImagesInTransaction(duckdb_connection&          connection,
                                                    std::span<const image_id_t> ids);
  /**
   * @brief Remove each Image that the files @p file_ids bind and that no other file binds, in
   *        one DELETE (#1528).
   *
   * Call it before the FileImage rows of @p file_ids are removed, in the same transaction: a
   * file removal then never leaves an Image row without a binding. The caller owns the
   * connection, database lock, and transaction.
   */
  static void RemoveImagesOfRemovedFilesInTransaction(duckdb_connection&               connection,
                                                      std::span<const sl_element_id_t> file_ids);
  void RemoveImageByType(const ImageType type);

  void UpdateImage(const std::shared_ptr<Image> image);
  /// Set the stored rating and its search column under one storage lock. Throws for an
  /// invalid rating or a missing image.
  void SetRating(image_id_t id, int rating);
  // Bulk-update a batch of images in a single transaction, keyed by image id.
  void UpdateImages(std::span<const std::pair<image_id_t, std::shared_ptr<Image>>> updates);
  
  auto GetImageById(const image_id_t id) -> std::shared_ptr<Image>;
  auto GetImageByType(const ImageType type) -> std::vector<std::shared_ptr<Image>>;
  auto GetImageByName(const std::wstring& name) -> std::vector<std::shared_ptr<Image>>;
  auto GetImageByPath(const std::filesystem::path path) -> std::vector<std::shared_ptr<Image>>;
};
};  // namespace alcedo
