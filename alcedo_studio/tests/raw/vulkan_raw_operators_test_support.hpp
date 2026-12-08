//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// Support of VulkanRawOperatorsTest: the real RAW inputs of the test run, the results of the
// demosaic stages, and Vulkan buffers and textures for the Vulkan encode functions.

#pragma once

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "edit/input/raw_input_loader.hpp"
#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "edit/runtime/vulkan/vulkan_buffer_view.hpp"

namespace alcedo::vulkan_raw_test {

// ---- Real RAW inputs ------------------------------------------------------------------------

/// A Bayer RAW (Nikon NEF), an X-Trans RAW (Fujifilm RAF), and a linear DNG (RGB input) of the
/// test images.
inline constexpr const char* kBayerRaw  = "raw/airplane/_DSC1704.NEF";
inline constexpr const char* kXTransRaw = "raw/xtrans_edge/DSCF0019.RAF";
inline constexpr const char* kLinearDng = "raw/linear_dng/mfzoty.dng";

/**
 * @brief The full-size `PreparedRawInput` of @p relative under `TEST_IMG_PATH`, decoded one time
 * for the test run. Null when the file is absent.
 */
inline auto LoadRaw(const std::string& relative) -> std::shared_ptr<const PreparedRawInput> {
  static std::map<std::string, std::shared_ptr<const PreparedRawInput>> cache;
  if (const auto it = cache.find(relative); it != cache.end()) {
    return it->second;
  }
  const auto    path = std::filesystem::path(TEST_IMG_PATH) / relative;
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return nullptr;
  }
  const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
  std::vector<std::byte>  bytes(chars.size());
  std::memcpy(bytes.data(), chars.data(), chars.size());
  auto input = std::make_shared<const PreparedRawInput>(
      RawInputLoader::LoadEncoded(std::span<const std::byte>(bytes), DecodeRes::FULL));
  cache[relative] = input;
  return input;
}

/// The crop of the pack stage: the demosaic output crop of @p input, else the full extent.
inline auto CropOrFull(const PreparedRawInput& input) -> RectI {
  if (input.demosaic_output_crop.width > 0 && input.demosaic_output_crop.height > 0) {
    return input.demosaic_output_crop;
  }
  return {0, 0, static_cast<std::int32_t>(input.host_extent.width),
          static_cast<std::int32_t>(input.host_extent.height)};
}

template <class T>
auto AsBytes(const std::vector<T>& values) -> std::span<const std::byte> {
  return std::as_bytes(std::span<const T>(values));
}

// ---- Stage results ----------------------------------------------------------------------

/// The R, G, B planes of a demosaic, one after the other.
struct Planes {
  std::vector<float> r;
  std::vector<float> g;
  std::vector<float> b;
};

/// The green plane and the RGBA result of the X-Trans demosaic.
struct XTransResult {
  std::vector<float> green;
  std::vector<float> rgba;
};

/// The extent of a crop of @p crop after the orientation @p flip of LibRaw.
inline auto OrientedExtent(RectI crop, int flip) -> std::array<std::uint32_t, 2> {
  const auto w = static_cast<std::uint32_t>(crop.width);
  const auto h = static_cast<std::uint32_t>(crop.height);
  return (flip == 5 || flip == 6) ? std::array{h, w} : std::array{w, h};
}

// ---- Vulkan ---------------------------------------------------------------------------------

/// A device buffer of @p bytes with @p bytes of host data recorded as an upload (no wait).
inline auto UploadVulkanBuffer(VulkanBackend& backend, VulkanCommandContext& command_context,
                               std::span<const std::byte> bytes, std::size_t front_bytes = 0)
    -> VulkanBackend::Buffer {
  auto buffer = backend.CreateBuffer(front_bytes + bytes.size());
  backend.UploadBufferRange(buffer, static_cast<std::uint32_t>(front_bytes), bytes,
                            command_context);
  return buffer;
}

/// @p count floats of @p buffer at @p offset_bytes: submits the recording and waits.
inline auto DownloadVulkanFloats(VulkanBackend& backend, VulkanCommandContext& command_context,
                                 const VulkanBackend::Buffer& buffer, std::size_t count,
                                 std::uint32_t offset_bytes = 0) -> std::vector<float> {
  std::vector<float> values(count);
  backend.DownloadBufferRange(buffer, offset_bytes,
                              std::as_writable_bytes(std::span<float>(values)), command_context);
  return values;
}

inline auto DownloadVulkanTexture(VulkanBackend& backend, VulkanCommandContext& command_context,
                                  const VulkanBackend::Texture2D& texture) -> std::vector<float> {
  std::vector<float> values(static_cast<std::size_t>(texture.Width()) * texture.Height() * 4);
  backend.DownloadTexture2D(texture, std::as_writable_bytes(std::span<float>(values)),
                            command_context);
  return values;
}

inline auto ViewOf(VulkanBackend::Buffer& buffer, std::uint32_t offset_bytes = 0)
    -> VulkanBufferView {
  return {&buffer, offset_bytes};
}

}  // namespace alcedo::vulkan_raw_test
