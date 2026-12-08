//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// vulkan::geometry::EncodeCropResize with the bilinear kernel (plan phase VK3): a crop at its own
// size copies the region, a resize gives the requested size with values in the range of the
// source, the full source at its own size is a copy, and an invalid request is rejected before a
// command. Each test runs with the validation layer. Set ALCEDO_VULKAN_DEVICE (for example "Iris")
// to select the device.

#include "edit/runtime/vulkan/vulkan_geometry.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "edit/runtime/texture_format.hpp"
#include "vulkan/vulkan_api_counters.hpp"
#include "vulkan_pass_test_support.hpp"
#include "vulkan_workspace_test_support.hpp"

namespace alcedo {
namespace {

using VulkanGeometryTest = vulkan_workspace_test::VulkanWorkspaceFixture;

/// RGBA32F pixels, row by row.
struct Image {
  int                width  = 0;
  int                height = 0;
  std::vector<float> values;
};

/// A gradient in [0, 1.1) that differs in each channel.
auto Pattern(int width, int height) -> Image {
  Image image{width, height, std::vector<float>(static_cast<std::size_t>(width) * height * 4)};
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      for (int c = 0; c < 4; ++c) {
        image.values[(static_cast<std::size_t>(y) * width + x) * 4 + c] =
            static_cast<float>((x * 17 + y * 29 + c * 11) % 257) / 257.0F +
            static_cast<float>(c) * 0.03125F;
      }
    }
  }
  return image;
}

/// The values of the region @p crop of @p image.
auto Region(const Image& image, RectI crop) -> std::vector<float> {
  std::vector<float> values;
  for (int y = crop.y; y < crop.y + crop.height; ++y) {
    const auto row = image.values.begin() + (static_cast<std::ptrdiff_t>(y) * image.width) * 4;
    values.insert(values.end(), row + crop.x * 4, row + (crop.x + crop.width) * 4);
  }
  return values;
}

auto RunVulkan(const Image& source, RectI crop, int width, int height) -> std::vector<float> {
  VulkanRenderDevice device;
  auto&              backend         = device.Workspace().Device();
  auto&              command_context = device.CommandContext();
  auto               source_texture =
      backend.CreateTexture2D(static_cast<std::uint32_t>(source.width),
                              static_cast<std::uint32_t>(source.height), TextureFormat::Rgba32f);
  auto destination =
      backend.CreateTexture2D(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
                              TextureFormat::Rgba32f);
  backend.UploadTexture2D(source_texture, std::as_bytes(std::span<const float>(source.values)),
                          command_context);
  vulkan::geometry::EncodeCropResize(backend, command_context, source_texture, destination, crop);
  std::vector<float> output(static_cast<std::size_t>(width) * height * 4);
  backend.DownloadTexture2D(destination, std::as_writable_bytes(std::span<float>(output)),
                            command_context);
  return output;
}

struct ResizeCase {
  const char* name;
  int         source_width;
  int         source_height;
  RectI       crop;
  int         width;
  int         height;
};

/// Each case gives an image of the requested size with values in the range of the pattern: a
/// bilinear sample is a weighted mean of source texels.
void ExpectResizeInTheRangeOfTheSource(std::initializer_list<ResizeCase> cases) {
  for (const ResizeCase& c : cases) {
    const auto output = RunVulkan(Pattern(c.source_width, c.source_height), c.crop, c.width,
                                  c.height);
    ASSERT_EQ(output.size(), static_cast<std::size_t>(c.width) * c.height * 4) << c.name;
    vulkan_pass_test::ExpectFinite(c.name, output);
    vulkan_pass_test::ExpectInRange(c.name, output, 0.0F, 1.1F);
  }
}

TEST_F(VulkanGeometryTest, CropAtItsOwnSizeCopiesTheRegionExactly) {
  // The region of the source, texel for texel.
  const Image source = Pattern(6, 5);
  EXPECT_EQ(RunVulkan(source, {2, 1, 3, 2}, 3, 2), Region(source, {2, 1, 3, 2}));
}

TEST_F(VulkanGeometryTest, ResizeOfACropStaysInTheRangeOfTheSource) {
  ExpectResizeInTheRangeOfTheSource({
      {"CropDownsample2x", 8, 6, {1, 1, 6, 4}, 3, 2},
      {"CropDownsampleFractionalScale", 257, 191, {13, 7, 200, 150}, 37, 29},
      {"CropUpsampleOneAxis", 40, 10, {3, 2, 30, 6}, 10, 15},
  });
}

TEST_F(VulkanGeometryTest, ResizeOfTheFullSourceStaysInTheRangeOfTheSource) {
  ExpectResizeInTheRangeOfTheSource({
      {"FullSourceUpsample", 7, 5, {0, 0, 7, 5}, 13, 9},
      {"FullSourceDownsample", 11, 9, {0, 0, 11, 9}, 6, 4},
      {"FullSourceQuarter", 640, 427, {0, 0, 640, 427}, 160, 107},
  });
}

TEST_F(VulkanGeometryTest, FullSourceAtItsOwnSizeIsACopyWithNoDispatch) {
  const Image   source = Pattern(19, 11);
  const auto    before = vulkan::ReadVulkanApiCounters();
  const auto    vulkan = RunVulkan(source, {0, 0, 19, 11}, 19, 11);
  const auto    delta  = vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters());
  EXPECT_EQ(delta.dispatches, 0U);
  EXPECT_EQ(vulkan, source.values);
}

TEST_F(VulkanGeometryTest, InvalidRequestIsRejectedBeforeACommand) {
  VulkanRenderDevice device;
  auto&              backend         = device.Workspace().Device();
  auto&              command_context = device.CommandContext();
  auto               source          = backend.CreateTexture2D(1300, 130, TextureFormat::Rgba32f);
  auto               destination     = backend.CreateTexture2D(10, 2, TextureFormat::Rgba32f);
  auto               r32f            = backend.CreateTexture2D(10, 2, TextureFormat::R32f);

  struct Rejected {
    const char*                     name;
    const VulkanBackend::Texture2D* source;
    VulkanBackend::Texture2D*       destination;
    RectI                           crop;
  };
  const auto before = vulkan::ReadVulkanApiCounters();
  for (const Rejected& r : {
           Rejected{"crop outside the source", &source, &destination, {1200, 0, 101, 130}},
           Rejected{"negative crop origin", &source, &destination, {-1, 0, 10, 2}},
           Rejected{"empty crop", &source, &destination, {0, 0, 0, 130}},
           Rejected{"R32F destination", &source, &r32f, {0, 0, 1300, 130}},
           Rejected{"one texture", &destination, &destination, {0, 0, 10, 2}},
       }) {
    EXPECT_THROW(vulkan::geometry::EncodeCropResize(backend, command_context, *r.source,
                                                    *r.destination, r.crop),
                 std::invalid_argument)
        << r.name;
  }
  const auto delta = vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters());
  EXPECT_EQ(delta.dispatches, 0U);
  EXPECT_EQ(delta.pipeline_creations + delta.pipeline_cache_hits, 0U);
  EXPECT_FALSE(command_context.IsRecording());
}

}  // namespace
}  // namespace alcedo
