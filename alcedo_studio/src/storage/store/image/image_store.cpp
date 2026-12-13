//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "storage/store/image/image_store.hpp"

#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "concurrency/thread_pool.hpp"
#include "image/image.hpp"
#include "storage/mapper/duckorm/duckdb_expr.hpp"
#include "storage/mapper/duckorm/duckdb_orm.hpp"
#include "storage/mapper/image/image_mapper.hpp"
#include "utils/queue/queue.hpp"

namespace alcedo {
/**
 * @brief Construct a new Image Controller:: Image Controller object
 *
 * @param guard
 */
ImageStore::ImageStore(ConnectionGuard&& guard)
    : guard_(std::move(guard)), image_mapper_(guard_.conn_) {}

/**
 * @brief Capture the image pool and insert the parameters into the database.
 *
 * @param image_pool
 */
void ImageStore::CaptureImagePool(std::shared_ptr<ImagePoolManager> image_pool) {
  ThreadPool                                 thread_pool{8};
  auto&                                      pool = image_pool->GetPool();
  ConcurrentBlockingQueue<ImageMapperParams> converted_params{348};
  for (auto& pool_val : pool) {
    auto img = pool_val.second;
    thread_pool.Submit(
        [img, &converted_params]() { converted_params.push_r(ImageMapper::ToParams(img)); });
  }

  auto db_lock = guard_.Lock();
  for (size_t i = 0; i < pool.size(); ++i) {
    auto result = converted_params.pop_r();
    image_mapper_.InsertParams(result);
  }
}

/**
 * @brief Add an image to the database.
 *
 * @param image
 */
void ImageStore::AddImage(std::shared_ptr<Image> image) {
  auto db_lock = guard_.Lock();
  image_mapper_.Insert(image);
}

void ImageStore::AddImages(std::span<const std::shared_ptr<Image>> images) {
  if (images.empty()) {
    return;
  }
  auto                 db_lock = guard_.Lock();
  duckorm::Transaction transaction(guard_.conn_);
  image_mapper_.InsertBatch(images);
  transaction.commit();
}

/**
 * @brief Remove an image by its ID.
 *
 * @param remove_id
 */
void ImageStore::RemoveImageById(image_id_t remove_id) {
  RemoveImagesByIds(std::span(&remove_id, 1));
}

void ImageStore::RemoveImagesByIds(std::span<const image_id_t> remove_ids) {
  auto db_lock = guard_.Lock();
  RemoveUnreferencedImagesInTransaction(guard_.conn_, remove_ids);
}

void ImageStore::RemoveImagesWithoutFileBinding() {
  auto db_lock = guard_.Lock();
  image_mapper_.RemoveWhere(
      duckorm::expr::raw("NOT EXISTS (SELECT 1 FROM FileImage fi WHERE fi.image_id = Image.id)"));
}

void ImageStore::InsertImagesInTransaction(duckdb_connection&                      connection,
                                           std::span<const std::shared_ptr<Image>> images) {
  if (images.empty()) {
    return;
  }
  ImageMapper(connection).InsertBatch(images);
}

void ImageStore::RemoveUnreferencedImagesInTransaction(duckdb_connection&          connection,
                                                       std::span<const image_id_t> ids) {
  if (ids.empty()) {
    return;
  }
  auto where = duckorm::expr::in_list(duckorm::expr::col("id"), ids);
  where.append(duckorm::expr::raw(
      " AND NOT EXISTS (SELECT 1 FROM FileImage fi WHERE fi.image_id = Image.id)"));
  ImageMapper(connection).RemoveWhere(where);
}

void ImageStore::RemoveImagesOfRemovedFilesInTransaction(
    duckdb_connection& connection, std::span<const sl_element_id_t> file_ids) {
  if (file_ids.empty()) {
    return;
  }
  auto where = duckorm::expr::raw("id IN (SELECT image_id FROM FileImage WHERE ");
  where.append(duckorm::expr::in_list(duckorm::expr::raw("file_id"), file_ids));
  where.append(duckorm::expr::raw(
      ") AND NOT EXISTS (SELECT 1 FROM FileImage fi WHERE fi.image_id = Image.id AND NOT ("));
  where.append(duckorm::expr::in_list(duckorm::expr::raw("fi.file_id"), file_ids));
  where.append(duckorm::expr::raw("))"));
  ImageMapper(connection).RemoveWhere(where);
}

/**
 * @brief Remove an image by its type.
 *
 * @param type
 */
void ImageStore::RemoveImageByType(ImageType type) {
  auto db_lock = guard_.Lock();
  image_mapper_.RemoveWhere(
      duckorm::expr::column_eq("type", static_cast<std::int64_t>(static_cast<uint32_t>(type))));
}

void ImageStore::UpdateImage(const std::shared_ptr<Image> image) {
  auto db_lock = guard_.Lock();
  image_mapper_.Update(image, image->image_id_);
}

void ImageStore::SetRating(image_id_t id, int rating) {
  if (rating < 0 || rating > 5) {
    throw std::invalid_argument("Invalid image rating");
  }
  auto lock = guard_.Lock();
  auto images = image_mapper_.GetImageById(id);
  if (images.empty()) {
    throw std::runtime_error("A project recovery rating refers to a missing image");
  }
  images.front()->exif_display_.rating_ = rating;
  image_mapper_.Update(images.front(), id);
}

void ImageStore::UpdateImages(
    std::span<const std::pair<image_id_t, std::shared_ptr<Image>>> updates) {
  if (updates.empty()) {
    return;
  }
  auto                 db_lock = guard_.Lock();
  duckorm::Transaction transaction(guard_.conn_);
  image_mapper_.UpdateBatch(updates);
  transaction.commit();
}

/**
 * @brief Get an image by its ID.
 *
 * @param id
 * @return std::shared_ptr<Image>
 */
auto ImageStore::GetImageById(image_id_t id) -> std::shared_ptr<Image> {
  auto db_lock = guard_.Lock();
  auto result  = image_mapper_.GetImageById(id);
  // Assume the id is unique
  if (result.empty()) {
    return nullptr;
  }
  auto img = result[0];
  img->MarkSyncState(ImageSyncState::SYNCED);
  return img;
}

/**
 * @brief Get images by their type.
 *
 * @param type
 * @return std::vector<std::shared_ptr<Image>>
 */
auto ImageStore::GetImageByType(ImageType type) -> std::vector<std::shared_ptr<Image>> {
  auto db_lock = guard_.Lock();
  return image_mapper_.GetImageByType(type);
}

/**
 * @brief Get images by their name.
 *
 * @param name
 * @return std::vector<std::shared_ptr<Image>>
 */
auto ImageStore::GetImageByName(const std::wstring& name)
    -> std::vector<std::shared_ptr<Image>> {
  auto db_lock = guard_.Lock();
  return image_mapper_.GetImageByName(name);
}

/**
 * @brief Get images by their path.
 *
 * @param path
 * @return std::vector<std::shared_ptr<Image>>
 */
auto ImageStore::GetImageByPath(const std::filesystem::path path)
    -> std::vector<std::shared_ptr<Image>> {
  auto db_lock = guard_.Lock();
  return image_mapper_.GetImageByPath(path);
}
};  // namespace alcedo
