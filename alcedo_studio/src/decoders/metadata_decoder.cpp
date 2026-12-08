//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "decoders/metadata_decoder.hpp"

#include <libraw/libraw.h>

#include <filesystem>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "image/file_metadata.hpp"
#include "image/metadata_extractor.hpp"
#include "type/type.hpp"
#include "utils/logging/log.hpp"

namespace alcedo {
namespace {
/// Display values and the EXIF flag of @p image from the file content @p buffer.
void PopulateDisplayMetadata(Image& image, const std::vector<char>& buffer,
                             const std::filesystem::path& file_path) {
  const std::optional<FileMetadata> metadata =
      ReadFileMetadata(std::as_bytes(std::span(buffer.data(), buffer.size())));
  image.has_exif_             = metadata.has_value() && !metadata->exif.Empty();
  ExifDisplayMetaData display = metadata.has_value()
                                    ? MetadataExtractor::DisplayMetadataFromFileMetadata(*metadata)
                                    : ExifDisplayMetaData{};
  display.is_hdr_             = MetadataExtractor::DetectHdrDisplayMetadata(
      file_path, metadata.has_value() ? &*metadata : nullptr);
  image.SetExifDisplayMetaData(std::move(display));
}
}  // namespace

/**
 * @brief A callback used to parse the basic information of a image file
 *
 * @param buffer
 * @param file_path
 * @param result
 * @param id
 * @param promise
 */
void MetadataDecoder::Decode(std::vector<char> buffer, std::filesystem::path file_path,
                             std::shared_ptr<BufferQueue> result, image_id_t id,
                             std::shared_ptr<std::promise<image_id_t>> promise) {
  try {
    std::shared_ptr<Image> img =
        std::make_shared<Image>(id, file_path, file_path.filename().wstring(), ImageType::DEFAULT);
    PopulateDisplayMetadata(*img, buffer, file_path);

    result->push(img);
    promise->set_value(id);

    return;
  } catch (std::exception& e) {
    ALCEDO_LOG_WARN(Decode) << "MetadataDecoder: metadata of " << file_path.string()
                            << " cannot be read: " << e.what();
  }
  // If it fails to read metadata, produce a plain image with minimum metadata
  std::shared_ptr<Image> img =
      std::make_shared<Image>(id, file_path, file_path.filename().wstring(), ImageType::DEFAULT);
  result->push(img);
  promise->set_value(id);
}

void MetadataDecoder::Decode(std::vector<char> buffer, std::shared_ptr<Image> source_img,
                             std::shared_ptr<BufferQueue>              result,
                             std::shared_ptr<std::promise<image_id_t>> promise) {
  try {
    PopulateDisplayMetadata(*source_img, buffer, source_img->image_path_);
    result->push(source_img);
    promise->set_value(source_img->image_id_);

    return;
  } catch (std::exception& e) {
    ALCEDO_LOG_WARN(Decode) << "MetadataDecoder: metadata of image " << source_img->image_id_
                            << " cannot be read from its buffer: " << e.what();
  }
  // If it fails to read metadata, produce a plain image with minimum metadata
  result->push(source_img);
  promise->set_value(source_img->image_id_);
}

};  // namespace alcedo
