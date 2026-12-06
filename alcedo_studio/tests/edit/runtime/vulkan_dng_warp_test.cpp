//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// vulkan::geometry::EncodeWarpRectilinear (plan phase VK5) on a position ramp: where the bilinear
// footprint is inside the source, each channel is the ramp value at the source position of a host
// evaluation of the warp model; every value is finite. Each test runs with the validation layer.
// Set ALCEDO_VULKAN_DEVICE (for example "Iris") to select the device.

#include "edit/runtime/vulkan/vulkan_dng_warp.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "decoders/dng_default_crop.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"
#include "vulkan/vulkan_api_counters.hpp"
#include "vulkan_pass_test_support.hpp"
#include "vulkan_workspace_test_support.hpp"

namespace alcedo {
namespace {

/// Texels whose bilinear footprint is inside the source: a position difference of 1e-5 times the
/// image size (0.006 pixel at 641 pixels) on the position ramp.
constexpr double kInteriorTolerance = 1.0e-5;

using VulkanDngWarpTest = vulkan_workspace_test::VulkanWorkspaceFixture;

/**
 * @brief RGBA32F of the source position: R = (x + 0.5) / width, G = (y + 0.5) / height,
 * B = (R + G) / 2, alpha 0.75 + R / 4.
 *
 * On a plane the bilinear sample is the plane value, so a difference of R or G is a difference of
 * the source position divided by the image size (VK5 record). @ref RampValue gives the value.
 */
auto PositionRamp(std::uint32_t width, std::uint32_t height) -> std::vector<float> {
  std::vector<float> rgba(static_cast<std::size_t>(width) * height * 4);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      float*      texel = rgba.data() + (static_cast<std::size_t>(y) * width + x) * 4;
      const float r     = (static_cast<float>(x) + 0.5F) / static_cast<float>(width);
      const float g     = (static_cast<float>(y) + 0.5F) / static_cast<float>(height);
      texel[0]          = r;
      texel[1]          = g;
      texel[2]          = 0.5F * (r + g);
      texel[3]          = 0.75F + 0.25F * r;
    }
  }
  return rgba;
}

/// The value of channel @p channel of @ref PositionRamp at the source position @p position
/// (texel centers at integers).
auto RampValue(std::array<double, 2> position, int channel, std::uint32_t width,
               std::uint32_t height) -> double {
  const double r = (position[0] + 0.5) / width;
  const double g = (position[1] + 0.5) / height;
  switch (channel) {
    case 0:
      return r;
    case 1:
      return g;
    case 2:
      return 0.5 * (r + g);
    default:
      return 0.75 + 0.25 * r;
  }
}

/// Three coefficient sets: a strong radial and tangential warp that differs in each plane.
auto ThreeSetWarp() -> dng::WarpRectilinear {
  dng::WarpRectilinear warp{};
  warp.coefficient_set_count = 3;
  warp.center_x              = 0.48;
  warp.center_y              = 0.53;
  warp.coefficient_sets[0]   = {1.0, -0.08, 0.012, -0.002, 0.0015, -0.001};
  warp.coefficient_sets[1]   = {1.0, -0.06, 0.010, -0.001, 0.0010, -0.0005};
  warp.coefficient_sets[2]   = {1.0, -0.04, 0.008, -0.001, 0.0005, -0.0002};
  return warp;
}

auto WarpOnVulkan(const std::vector<float>& rgba, std::uint32_t width, std::uint32_t height,
                  const dng::WarpRectilinear& warp) -> std::vector<float> {
  VulkanRenderDevice device;
  auto&              backend     = device.Workspace().Device();
  auto&              context     = device.CommandContext();
  auto               source      = backend.CreateTexture2D(width, height, TextureFormat::Rgba32f);
  auto               destination = backend.CreateTexture2D(width, height, TextureFormat::Rgba32f);
  backend.UploadTexture2D(source, std::as_bytes(std::span<const float>(rgba)), context);
  vulkan::geometry::EncodeWarpRectilinear(backend, context, source, destination, warp);
  std::vector<float> result(rgba.size());
  backend.DownloadTexture2D(destination, std::as_writable_bytes(std::span<float>(result)), context);
  return result;
}

/// The source position of output texel (x, y) for @p plane, in double: the warp model of the DNG
/// WarpRectilinear opcode that the kernel evaluates.
auto SourcePosition(int x, int y, int plane, std::uint32_t width, std::uint32_t height,
                    const dng::WarpRectilinear& warp) -> std::array<double, 2> {
  const double x1 = std::max(static_cast<int>(width) - 1, 0);
  const double y1 = std::max(static_cast<int>(height) - 1, 0);
  const double cx = warp.center_x * x1;
  const double cy = warp.center_y * y1;
  const double m  = std::hypot(std::max(cx, x1 - cx), std::max(cy, y1 - cy));
  const auto&  c  = warp.coefficient_sets[warp.coefficient_set_count <= 1 ? 0 : plane];
  const double dx = (x - cx) / m;
  const double dy = (y - cy) / m;
  const double r2 = dx * dx + dy * dy;
  const double f  = c[0] + c[1] * r2 + c[2] * r2 * r2 + c[3] * r2 * r2 * r2;
  return {cx + m * (f * dx + c[4] * 2.0 * dx * dy + c[5] * (r2 + 2.0 * dx * dx)),
          cy + m * (f * dy + c[5] * 2.0 * dx * dy + c[4] * (r2 + 2.0 * dy * dy))};
}

/// Whether the bilinear footprint of @p position (texel centers at integers) reaches outside the
/// source, with a margin of one texel for the position difference of the kernel.
auto ReachesBorder(std::array<double, 2> position, std::uint32_t width, std::uint32_t height)
    -> bool {
  return position[0] < 1.0 || position[1] < 1.0 || position[0] > width - 2.0 ||
         position[1] > height - 2.0;
}

void ExpectWarpMatchesTheHostPositions(const std::string& label, std::uint32_t width,
                                       std::uint32_t height, const dng::WarpRectilinear& warp) {
  const auto rgba   = PositionRamp(width, height);
  const auto vulkan = WarpOnVulkan(rgba, width, height, warp);
  // The warp moves the texels: the result is not the input.
  EXPECT_NE(vulkan, rgba) << label;
  vulkan_pass_test::ExpectFinite(label, vulkan);

  std::vector<float> interior_host, interior_vulkan;
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      for (int channel = 0; channel < 4; ++channel) {
        // Each color samples at the position of its plane; alpha at the green position. Blue is
        // the mean of R and G of the source, so it is the ramp value at the blue position.
        const int  plane    = channel == 3 ? 1 : channel;
        const auto position = SourcePosition(static_cast<int>(x), static_cast<int>(y), plane,
                                             width, height, warp);
        if (ReachesBorder(position, width, height)) {
          continue;
        }
        interior_host.push_back(static_cast<float>(RampValue(position, channel, width, height)));
        interior_vulkan.push_back(vulkan[(static_cast<std::size_t>(y) * width + x) * 4 + channel]);
      }
    }
  }
  ASSERT_FALSE(interior_host.empty()) << label;
  vulkan_pass_test::ExpectEqualToReference(label + " interior", interior_host, interior_vulkan, 0,
                                           vulkan_pass_test::Uniform(kInteriorTolerance),
                                           "host source position");
}

TEST_F(VulkanDngWarpTest, OneCoefficientSetMatchesTheHostPositions) {
  dng::WarpRectilinear warp  = ThreeSetWarp();
  warp.coefficient_set_count = 1;
  ExpectWarpMatchesTheHostPositions("one set", 641, 427, warp);
}

TEST_F(VulkanDngWarpTest, ThreeCoefficientSetsMatchTheHostPositions) {
  ExpectWarpMatchesTheHostPositions("three sets", 641, 427, ThreeSetWarp());
}

TEST_F(VulkanDngWarpTest, WarpOfARealDngMatchesTheHostPositions) {
  // The OpcodeList3 WarpRectilinear of a real DNG, at the size of its sensor image.
  const auto path = std::filesystem::path(ALCEDO_CI_RAW_FIXTURE_ROOT) /
                    "tag @ryanbreitkreutz - free raws from @signatureeditsco - DSC06683.dng";
  std::ifstream file(path, std::ios::binary);
  ASSERT_TRUE(file) << "test image is missing: " << path;
  const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
  std::vector<std::byte>  bytes(chars.size());
  std::memcpy(bytes.data(), chars.data(), chars.size());
  const auto input =
      RawInputLoader::LoadEncoded(std::span<const std::byte>(bytes), DecodeRes::FULL);
  ASSERT_TRUE(input.dng_warp_rectilinear.has_value());
  ExpectWarpMatchesTheHostPositions(
      "real DNG (" + std::to_string(input.dng_warp_rectilinear->coefficient_set_count) + " sets)",
      input.host_extent.width, input.host_extent.height, *input.dng_warp_rectilinear);
}

TEST_F(VulkanDngWarpTest, InvalidRequestIsRejectedBeforeACommand) {
  VulkanRenderDevice       device;
  auto&                    backend = device.Workspace().Device();
  auto&                    context = device.CommandContext();
  auto                     image   = backend.CreateTexture2D(64, 48, TextureFormat::Rgba32f);
  auto                     other   = backend.CreateTexture2D(64, 48, TextureFormat::Rgba32f);
  auto                     smaller = backend.CreateTexture2D(64, 47, TextureFormat::Rgba32f);
  auto                     r32f    = backend.CreateTexture2D(64, 48, TextureFormat::R32f);
  VulkanBackend::Texture2D empty;
  const auto               warp    = ThreeSetWarp();
  dng::WarpRectilinear     no_sets = warp;
  no_sets.coefficient_set_count    = 0;

  struct Rejected {
    const char*           name;
    std::function<void()> encode;
  };
  const std::vector<Rejected> requests = {
      {"one texture as source and destination",
       [&] { vulkan::geometry::EncodeWarpRectilinear(backend, context, image, image, warp); }},
      {"destination of another size",
       [&] { vulkan::geometry::EncodeWarpRectilinear(backend, context, image, smaller, warp); }},
      {"R32F destination",
       [&] { vulkan::geometry::EncodeWarpRectilinear(backend, context, image, r32f, warp); }},
      {"empty source",
       [&] { vulkan::geometry::EncodeWarpRectilinear(backend, context, empty, other, warp); }},
      {"no coefficient set",
       [&] { vulkan::geometry::EncodeWarpRectilinear(backend, context, image, other, no_sets); }},
  };
  backend.ResetCounters();
  const auto before = vulkan::ReadVulkanApiCounters();
  for (const auto& request : requests) {
    EXPECT_THROW(request.encode(), std::invalid_argument) << request.name;
  }
  const auto delta = vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters());
  EXPECT_EQ(delta.dispatches, 0U);
  EXPECT_EQ(delta.pipeline_creations + delta.pipeline_cache_hits, 0U);
  EXPECT_FALSE(context.IsRecording());
}

}  // namespace
}  // namespace alcedo
