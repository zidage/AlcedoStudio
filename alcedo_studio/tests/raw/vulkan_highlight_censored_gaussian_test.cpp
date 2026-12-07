//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The Vulkan highlight reconstruction by a local censored Gaussian estimate (#1275):
// - against the host form of its equations (highlight_censored_gaussian_host.hpp) on the clipped
//   highlights of a real Bayer RAW (LMMSE planes) and of a real X-Trans RAW (RGBA);
// - the rules of the method on synthetic planes with one chroma: one or two censored channels
//   get the chroma back, three censored channels get half of the local chroma at the smallest
//   level at or above every observed value;
// - texels without a censored channel keep their value, a censored channel never falls;
// - the recording rules and the checks of a request.
// Each test runs with the validation layer.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "../edit/runtime/vulkan_workspace_test_support.hpp"
#include "decoders/processor/operators/gpu/vulkan_highlight_reconstruct.hpp"
#include "decoders/processor/operators/gpu/vulkan_lmmse_demosaic.hpp"
#include "decoders/processor/operators/gpu/vulkan_raw_encode.hpp"
#include "decoders/processor/operators/highlight_censored_gaussian.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"
#include "highlight_censored_gaussian_host.hpp"
#include "vulkan/vulkan_api_counters.hpp"

namespace alcedo {
namespace {

namespace hcg                                   = highlight_censored_gaussian;
namespace host                                  = highlight_censored_gaussian_host;

/// A Bayer RAW (Nikon NEF) and an X-Trans RAW (Fujifilm RAF) with large clipped areas.
constexpr const char*        kClippedBayerRaw   = "raw/street/_DSC0155.NEF";
constexpr const char*        kClippedXTransRaw  = "raw/xtrans_edge/DSCF0019.RAF";
/// The region of a real RAW that the host comparison uses (the host form is slow in a debug
/// build): the window of this size with the most censored texels.
constexpr std::uint32_t      kWindowWidth       = 384;
constexpr std::uint32_t      kWindowHeight      = 256;
/// The censored texels that the window must have: the test covers the estimate, not only the
/// copy of unclipped texels.
constexpr std::size_t        kMinCensoredTexels = 2000;
/// The kernel and the host form differ by float rounding (log, exp, and the order of a fused
/// multiply-add), relative to the larger value or 1.
constexpr double             kHostTolerance     = 1.0e-4;
constexpr std::array<int, 4> kFlips             = {0, 3, 5, 6};

class VulkanHighlightCensoredGaussianTest : public vulkan_workspace_test::VulkanWorkspaceFixture {
 protected:
  static auto RequireRaw(const char* relative) -> std::shared_ptr<const PreparedRawInput> {
    static std::map<std::string, std::shared_ptr<const PreparedRawInput>> cache;
    if (const auto it = cache.find(relative); it != cache.end()) {
      return it->second;
    }
    const auto    path = std::filesystem::path(TEST_IMG_PATH) / relative;
    std::ifstream file(path, std::ios::binary);
    EXPECT_TRUE(file.good()) << "test image is missing: " << relative;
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
};

// ---- Inputs and helpers -------------------------------------------------------------------------

auto DownloadFloats(VulkanBackend& backend, VulkanCommandContext& context,
                    const VulkanBackend::Buffer& buffer, std::size_t count) -> std::vector<float> {
  std::vector<float> values(count);
  backend.DownloadBufferRange(buffer, 0, std::as_writable_bytes(std::span<float>(values)), context);
  return values;
}

auto DownloadTexture(VulkanBackend& backend, VulkanCommandContext& context,
                     const VulkanBackend::Texture2D& texture) -> std::vector<float> {
  std::vector<float> values(static_cast<std::size_t>(texture.Width()) * texture.Height() * 4);
  backend.DownloadTexture2D(texture, std::as_writable_bytes(std::span<float>(values)), context);
  return values;
}

auto UploadFloats(VulkanBackend& backend, VulkanCommandContext& context,
                  const std::vector<float>& values) -> VulkanBackend::Buffer {
  auto buffer = backend.CreateBuffer(values.size() * sizeof(float));
  backend.UploadBufferRange(buffer, 0, std::as_bytes(std::span<const float>(values)), context);
  return buffer;
}

/// The source of one reconstruction on the host: three planes, or RGBA in `r` with `rgba` set.
struct HostSource {
  std::vector<float> r;
  std::vector<float> g;
  std::vector<float> b;
  bool               rgba   = false;
  std::uint32_t      width  = 0;
  std::uint32_t      height = 0;

  [[nodiscard]] auto At(std::uint32_t x, std::uint32_t y) const -> host::Rgb {
    const std::size_t index = static_cast<std::size_t>(y) * width + x;
    if (rgba) {
      return {r[index * 4], r[index * 4 + 1], r[index * 4 + 2]};
    }
    return {r[index], g[index], b[index]};
  }
  [[nodiscard]] auto Alpha(std::uint32_t x, std::uint32_t y) const -> float {
    return rgba ? r[(static_cast<std::size_t>(y) * width + x) * 4 + 3] : 1.0F;
  }
  [[nodiscard]] auto Crop(RectI crop) const -> host::HostImage {
    host::HostImage image;
    image.width  = static_cast<std::uint32_t>(crop.width);
    image.height = static_cast<std::uint32_t>(crop.height);
    for (int y = 0; y < crop.height; ++y) {
      for (int x = 0; x < crop.width; ++x) {
        image.texels.push_back(
            At(static_cast<std::uint32_t>(crop.x + x), static_cast<std::uint32_t>(crop.y + y)));
      }
    }
    return image;
  }
};

/// The LMMSE planes of the Develop pass with highlight reconstruction (no clamp to 1).
auto LmmsePlanesOf(const PreparedRawInput& raw) -> HostSource {
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  auto&              context = device.CommandContext();
  const auto         width   = raw.host_extent.width;
  const auto         height  = raw.host_extent.height;
  const float        limit   = vulkan::raw::LmmseSampleLimit(raw.linearization, false);
  auto               cfa     = backend.CreateBuffer(vulkan::raw::LmmseCfaCodeBytes(width, height));
  auto               parameters = backend.CreateBuffer(vulkan::raw::kToLinearRefParameterBytes);
  auto difference = backend.CreateBuffer(vulkan::raw::LmmseDifferenceBytes(width, height));
  backend.UploadBufferRange(cfa, 0, raw.pixels.Span(), context);
  vulkan::raw::EncodeLmmseCfaCode(backend, context, {&cfa, 0}, {&parameters, 0}, width, height,
                                  raw.linearization, raw.cfa_pattern, limit);
  vulkan::raw::EncodeLmmseDifference(backend, context, {&cfa, 0}, {&difference, 0},
                                     raw.cfa_pattern.bayer_pattern, width, height);
  const std::size_t count = static_cast<std::size_t>(width) * height;
  auto              r     = backend.CreateBuffer(count * sizeof(float));
  auto              g     = backend.CreateBuffer(count * sizeof(float));
  auto              b     = backend.CreateBuffer(count * sizeof(float));
  vulkan::raw::EncodeLmmsePlanes(backend, context, {&cfa, 0}, {&difference, 0}, {&r, 0}, {&g, 0},
                                 {&b, 0}, raw.cfa_pattern.bayer_pattern, width, height, limit);
  HostSource source;
  source.r      = DownloadFloats(backend, context, r, count);
  source.g      = DownloadFloats(backend, context, g, count);
  source.b      = DownloadFloats(backend, context, b, count);
  source.width  = width;
  source.height = height;
  return source;
}

/// The X-Trans RGBA of the Develop pass with highlight reconstruction (no clamp to 1).
auto XTransRgbaOf(const PreparedRawInput& raw) -> HostSource {
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  auto&              context = device.CommandContext();
  const auto         width   = raw.host_extent.width;
  const auto         height  = raw.host_extent.height;
  const std::size_t  count   = static_cast<std::size_t>(width) * height;
  auto               upload  = backend.CreateBuffer(raw.pixels.ByteCount());
  auto               linear  = backend.CreateBuffer(count * sizeof(float));
  auto               green   = backend.CreateBuffer(count * sizeof(float));
  auto               rgba    = backend.CreateBuffer(count * 4 * sizeof(float));
  auto linear_parameters     = backend.CreateBuffer(vulkan::raw::kToLinearRefParameterBytes);
  auto xtrans_parameters     = backend.CreateBuffer(vulkan::raw::kXTransParameterBytes);
  backend.UploadBufferRange(upload, 0, raw.pixels.Span(), context);
  vulkan::raw::EncodeToLinearRef(backend, context, {&upload, 0}, {&linear, 0},
                                 {&linear_parameters, 0}, width, height, raw.linearization,
                                 raw.cfa_pattern);
  vulkan::raw::EncodeXTrans(backend, context, {&linear, 0}, {&green, 0}, {&rgba, 0},
                            {&xtrans_parameters, 0}, raw.cfa_pattern.xtrans_pattern, width, height,
                            3);
  HostSource source;
  source.r      = DownloadFloats(backend, context, rgba, count * 4);
  source.rgba   = true;
  source.width  = width;
  source.height = height;
  return source;
}

auto ToRgb(std::span<const float, 4> cam_mul) -> host::Rgb {
  const auto clip = hcg::ClipLevels(cam_mul);
  return {clip[0], clip[1], clip[2]};
}

auto CensoredTexels(const host::HostImage& image, const host::Rgb& clip) -> std::size_t {
  std::size_t count = 0;
  for (const auto& texel : image.texels) {
    count += host::AnyCensored(host::Sanitize(texel), clip) ? 1 : 0;
  }
  return count;
}

/// The window of kWindowWidth x kWindowHeight (on a grid of 32 texels) with the most censored
/// texels that also has at most two thirds of its texels censored.
auto BusiestWindow(const HostSource& source, const host::Rgb& clip) -> RectI {
  const std::uint32_t w = source.width;
  const std::uint32_t h = source.height;
  std::vector<double> integral(static_cast<std::size_t>(w + 1) * (h + 1), 0.0);
  for (std::uint32_t y = 0; y < h; ++y) {
    double row = 0.0;
    for (std::uint32_t x = 0; x < w; ++x) {
      row += host::AnyCensored(host::Sanitize(source.At(x, y)), clip) ? 1.0 : 0.0;
      integral[static_cast<std::size_t>(y + 1) * (w + 1) + x + 1] =
          integral[static_cast<std::size_t>(y) * (w + 1) + x + 1] + row;
    }
  }
  const auto at = [&](std::uint32_t x, std::uint32_t y) {
    return integral[static_cast<std::size_t>(y) * (w + 1) + x];
  };
  const double limit = 2.0 / 3.0 * kWindowWidth * kWindowHeight;
  double       best  = -1.0;
  RectI        window{0, 0, static_cast<int>(kWindowWidth), static_cast<int>(kWindowHeight)};
  for (std::uint32_t y = 0; y + kWindowHeight <= h; y += 32) {
    for (std::uint32_t x = 0; x + kWindowWidth <= w; x += 32) {
      const double count = at(x + kWindowWidth, y + kWindowHeight) - at(x, y + kWindowHeight) -
                           at(x + kWindowWidth, y) + at(x, y);
      if (count <= limit && count > best) {
        best   = count;
        window = {static_cast<int>(x), static_cast<int>(y), static_cast<int>(kWindowWidth),
                  static_cast<int>(kWindowHeight)};
      }
    }
  }
  return window;
}

auto OrientedExtent(RectI crop, int flip) -> std::array<std::uint32_t, 2> {
  const auto w = static_cast<std::uint32_t>(crop.width);
  const auto h = static_cast<std::uint32_t>(crop.height);
  return (flip == 5 || flip == 6) ? std::array{h, w} : std::array{w, h};
}

/// The reconstruction of @p crop of @p source on Vulkan, packed with the orientation @p flip.
auto ReconstructOnVulkan(const HostSource& source, std::span<const float, 4> cam_mul, RectI crop,
                         int flip) -> std::vector<float> {
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  auto&              context = device.CommandContext();
  const auto         extent  = OrientedExtent(crop, flip);
  auto destination = backend.CreateTexture2D(extent[0], extent[1], TextureFormat::Rgba32f);
  auto scratch     = backend.CreateBuffer(vulkan::raw::HighlightScratchBytes(
      static_cast<std::uint32_t>(crop.width), static_cast<std::uint32_t>(crop.height)));
  if (source.rgba) {
    auto rgba = UploadFloats(backend, context, source.r);
    vulkan::raw::EncodeHighlightRgbaAndPack(backend, context, {&rgba, 0}, destination,
                                            {&scratch, 0}, cam_mul, crop, source.width,
                                            source.height, flip);
    return DownloadTexture(backend, context, destination);
  }
  auto r = UploadFloats(backend, context, source.r);
  auto g = UploadFloats(backend, context, source.g);
  auto b = UploadFloats(backend, context, source.b);
  vulkan::raw::EncodeHighlightPlanesAndPack(backend, context, {&r, 0}, {&g, 0}, {&b, 0},
                                            destination, {&scratch, 0}, cam_mul, crop, source.width,
                                            source.height, flip);
  return DownloadTexture(backend, context, destination);
}

/// The inverse white balance of the pack kernels.
auto InverseScale(std::span<const float, 4> cam_mul) -> host::Rgb {
  constexpr float kMinGain = 1e-6F;
  const float     g        = std::max(cam_mul[1], kMinGain);
  return {g / std::max(cam_mul[0], kMinGain), 1.0F, g / std::max(cam_mul[2], kMinGain)};
}

/// The host result of @p crop of @p source in the layout of the packed image without a turn.
auto ReconstructOnHost(const HostSource& source, std::span<const float, 4> cam_mul, RectI crop)
    -> std::vector<float> {
  const auto         image  = source.Crop(crop);
  const auto         result = host::Reconstruct(image, ToRgb(cam_mul));
  const auto         scale  = InverseScale(cam_mul);
  std::vector<float> rgba(result.size() * 4);
  for (std::size_t i = 0; i < result.size(); ++i) {
    const auto x = static_cast<std::uint32_t>(crop.x) + static_cast<std::uint32_t>(i % crop.width);
    const auto y = static_cast<std::uint32_t>(crop.y) + static_cast<std::uint32_t>(i / crop.width);
    for (int c = 0; c < 3; ++c) {
      rgba[i * 4 + c] = result[i][c] * scale[c];
    }
    rgba[i * 4 + 3] = source.Alpha(x, y);
  }
  return rgba;
}

void ExpectWithinHostTolerance(const std::string& label, const std::vector<float>& expected,
                               const std::vector<float>& actual) {
  ASSERT_EQ(expected.size(), actual.size()) << label;
  double      largest = 0.0;
  std::size_t above   = 0;
  for (std::size_t i = 0; i < expected.size(); ++i) {
    const double difference = std::abs(static_cast<double>(expected[i]) - actual[i]) /
                              std::max(1.0, std::max(std::abs(static_cast<double>(expected[i])),
                                                     std::abs(static_cast<double>(actual[i]))));
    largest = std::max(largest, difference);
    above += difference > kHostTolerance ? 1 : 0;
  }
  std::printf("[%s] largest relative difference %.3g\n", label.c_str(), largest);
  EXPECT_EQ(above, 0U) << label << ": " << above << " values differ by more than " << kHostTolerance
                       << " (largest " << largest << ")";
}

/// The texel of an image of @p crop size turned by @p flip that holds crop texel (x, y).
auto OrientedIndex(std::uint32_t x, std::uint32_t y, RectI crop, int flip) -> std::size_t {
  const auto    w      = static_cast<std::uint32_t>(crop.width);
  const auto    h      = static_cast<std::uint32_t>(crop.height);
  const auto    extent = OrientedExtent(crop, flip);
  std::uint32_t dx = x, dy = y;
  if (flip == 3) {
    dx = w - 1 - x;
    dy = h - 1 - y;
  } else if (flip == 5) {
    dx = y;
    dy = w - 1 - x;
  } else if (flip == 6) {
    dx = h - 1 - y;
    dy = x;
  }
  return static_cast<std::size_t>(dy) * extent[0] + dx;
}

// ---- Host form ----------------------------------------------------------------------------------

TEST_F(VulkanHighlightCensoredGaussianTest, PlanesOfAClippedBayerRawMatchTheHostForm) {
  const auto raw = RequireRaw(kClippedBayerRaw);
  ASSERT_NE(raw, nullptr);
  ASSERT_EQ(raw->cfa_pattern.kind, RawCfaKind::Bayer2x2);
  const auto  cam      = std::span<const float, 4>(raw->linearization.cam_mul);
  const auto  source   = LmmsePlanesOf(*raw);
  const RectI window   = BusiestWindow(source, ToRgb(cam));
  const auto  censored = CensoredTexels(source.Crop(window), ToRgb(cam));
  std::printf("[Bayer] window (%d, %d): %zu censored texels\n", window.x, window.y, censored);
  ASSERT_GE(censored, kMinCensoredTexels);

  const auto expected = ReconstructOnHost(source, cam, window);
  const auto upright  = ReconstructOnVulkan(source, cam, window, 0);
  ExpectWithinHostTolerance("Bayer planes", expected, upright);
  // The orientation moves the texels and changes no value.
  for (const int flip : kFlips) {
    const auto turned = ReconstructOnVulkan(source, cam, window, flip);
    for (std::uint32_t y = 0; y < static_cast<std::uint32_t>(window.height); ++y) {
      for (std::uint32_t x = 0; x < static_cast<std::uint32_t>(window.width); ++x) {
        const std::size_t from = (static_cast<std::size_t>(y) * window.width + x) * 4;
        const std::size_t to   = OrientedIndex(x, y, window, flip) * 4;
        for (int c = 0; c < 4; ++c) {
          ASSERT_EQ(turned[to + c], upright[from + c])
              << "flip " << flip << " texel (" << x << ", " << y << ") channel " << c;
        }
      }
    }
  }
}

TEST_F(VulkanHighlightCensoredGaussianTest, RgbaOfAClippedXTransRawMatchesTheHostForm) {
  const auto raw = RequireRaw(kClippedXTransRaw);
  ASSERT_NE(raw, nullptr);
  ASSERT_EQ(raw->cfa_pattern.kind, RawCfaKind::XTrans6x6);
  const auto  cam      = std::span<const float, 4>(raw->linearization.cam_mul);
  const auto  source   = XTransRgbaOf(*raw);
  const RectI window   = BusiestWindow(source, ToRgb(cam));
  const auto  censored = CensoredTexels(source.Crop(window), ToRgb(cam));
  std::printf("[X-Trans] window (%d, %d): %zu censored texels\n", window.x, window.y, censored);
  ASSERT_GE(censored, kMinCensoredTexels);
  ExpectWithinHostTolerance("X-Trans RGBA", ReconstructOnHost(source, cam, window),
                            ReconstructOnVulkan(source, cam, window, 0));
}

// ---- Rules of the method ------------------------------------------------------------------------

/// Planes of 192 x 128 texels with one chroma (R = 1.4 G, B = 0.6 G) and a brightness bump that
/// reaches 6 times the clip level of green, clipped at the clip level of each channel.
struct OneChromaScene {
  static constexpr std::uint32_t kWidth     = 192;
  static constexpr std::uint32_t kHeight    = 128;
  static constexpr host::Rgb     kChroma    = {1.4F, 1.0F, 0.6F};
  static constexpr float         kCamMul[4] = {2.0F, 1.0F, 1.5F, 1.0F};

  HostSource                     clipped;
  std::vector<float>             brightness;

  OneChromaScene() {
    const auto clip = hcg::ClipLevels(std::span<const float, 4>(kCamMul));
    clipped.width   = kWidth;
    clipped.height  = kHeight;
    for (std::uint32_t y = 0; y < kHeight; ++y) {
      for (std::uint32_t x = 0; x < kWidth; ++x) {
        const float dx      = (static_cast<float>(x) - 96.0F) / 40.0F;
        const float dy      = (static_cast<float>(y) - 64.0F) / 30.0F;
        // A texture of 10 % keeps the local covariance of the statistics away from zero.
        const float texture = 1.0F + 0.1F * std::sin(0.7F * static_cast<float>(x)) *
                                         std::cos(0.5F * static_cast<float>(y));
        const float level = (0.08F + 6.0F * std::exp(-(dx * dx + dy * dy))) * texture;
        brightness.push_back(level);
        clipped.r.push_back(std::min(level * kChroma[0], clip[0]));
        clipped.g.push_back(std::min(level * kChroma[1], clip[1]));
        clipped.b.push_back(std::min(level * kChroma[2], clip[2]));
      }
    }
  }
};

TEST_F(VulkanHighlightCensoredGaussianTest, OneOrTwoCensoredChannelsGetTheLocalChromaBack) {
  const OneChromaScene       scene;
  const auto                 cam   = std::span<const float, 4>(OneChromaScene::kCamMul);
  const auto                 clip  = hcg::ClipLevels(cam);
  const auto                 scale = InverseScale(cam);
  const RectI                crop{0, 0, OneChromaScene::kWidth, OneChromaScene::kHeight};
  const auto                 result = ReconstructOnVulkan(scene.clipped, cam, crop, 0);

  std::array<std::size_t, 4> checked{};
  for (std::size_t i = 0; i < scene.brightness.size(); ++i) {
    // The number of channels above their clip level, without the soft ramp of a channel (from
    // the censoring start to 5 % above the clip level).
    int  above   = 0;
    bool in_ramp = false;
    for (int c = 0; c < 3; ++c) {
      const float truth = scene.brightness[i] * OneChromaScene::kChroma[c];
      above += truth > clip[c] ? 1 : 0;
      in_ramp = in_ramp || (truth > hcg::kCensorStart * clip[c] && truth < 1.05F * clip[c]);
    }
    if (in_ramp || above == 0 || above == 3) {
      continue;
    }
    ++checked[above];
    for (int c = 0; c < 3; ++c) {
      const float truth = scene.brightness[i] * OneChromaScene::kChroma[c];
      const float value = result[i * 4 + c] / scale[c];
      ASSERT_NEAR(std::log(value / truth), 0.0, 0.01)
          << above << " censored channels, texel " << i << " channel " << c;
    }
  }
  std::printf("[one chroma] texels checked: %zu with one, %zu with two censored channels\n",
              checked[1], checked[2]);
  EXPECT_GT(checked[1], 500U);
  EXPECT_GT(checked[2], 500U);
}

TEST_F(VulkanHighlightCensoredGaussianTest, ThreeCensoredChannelsKeepHalfOfTheLocalChroma) {
  const OneChromaScene scene;
  const auto           cam   = std::span<const float, 4>(OneChromaScene::kCamMul);
  const auto           clip  = hcg::ClipLevels(cam);
  const auto           scale = InverseScale(cam);
  const RectI          crop{0, 0, OneChromaScene::kWidth, OneChromaScene::kHeight};
  const auto           result = ReconstructOnVulkan(scene.clipped, cam, crop, 0);

  // The log chroma of the scene, its half, and the level where each channel is at or above its
  // clip level (the observed value of every channel of these texels).
  host::Rgb            log_chroma{};
  for (int c = 0; c < 3; ++c) {
    log_chroma[c] = std::log(OneChromaScene::kChroma[c]);
  }
  const float centre = (log_chroma[0] + log_chroma[1] + log_chroma[2]) / 3.0F;
  host::Rgb   expected_log{};
  float       level = -1e30F;
  for (int c = 0; c < 3; ++c) {
    level =
        std::max(level, std::log(clip[c]) - hcg::kAllCensoredChromaKeep * (log_chroma[c] - centre));
  }
  for (int c = 0; c < 3; ++c) {
    expected_log[c] = level + hcg::kAllCensoredChromaKeep * (log_chroma[c] - centre);
  }
  std::size_t checked = 0;
  for (std::size_t i = 0; i < scene.brightness.size(); ++i) {
    bool deep = true;
    for (int c = 0; c < 3; ++c) {
      deep = deep && scene.brightness[i] * OneChromaScene::kChroma[c] > 1.2F * clip[c];
    }
    if (!deep) {
      continue;
    }
    ++checked;
    for (int c = 0; c < 3; ++c) {
      const float value = result[i * 4 + c] / scale[c];
      ASSERT_GE(value, clip[c] * (1.0F - 1e-5F)) << "texel " << i << " channel " << c;
      ASSERT_NEAR(std::log(value), expected_log[c], 0.01) << "texel " << i << " channel " << c;
    }
  }
  std::printf("[one chroma] texels with three censored channels checked: %zu\n", checked);
  EXPECT_GT(checked, 300U);
}

/// Planes of 192 x 128 texels with a brightness bump and a chroma that depends on the brightness:
/// (0.6, 1, 1.4) below a brightness of 0.7 and neutral above 0.95. Green clips first and blue
/// second, so the texels with no censored channel have another chroma than the ring of texels
/// where only green is censored.
struct RingChromaScene {
  static constexpr std::uint32_t kWidth     = 192;
  static constexpr std::uint32_t kHeight    = 128;
  static constexpr host::Rgb     kSurround  = {0.6F, 1.0F, 1.4F};
  static constexpr float         kCamMul[4] = {2.0F, 1.0F, 1.5F, 1.0F};

  HostSource                     clipped;
  std::vector<host::Rgb>         truth;

  RingChromaScene() {
    const auto clip = hcg::ClipLevels(std::span<const float, 4>(kCamMul));
    clipped.width   = kWidth;
    clipped.height  = kHeight;
    for (std::uint32_t y = 0; y < kHeight; ++y) {
      for (std::uint32_t x = 0; x < kWidth; ++x) {
        const float dx      = (static_cast<float>(x) - 96.0F) / 40.0F;
        const float dy      = (static_cast<float>(y) - 64.0F) / 30.0F;
        const float texture = 1.0F + 0.1F * std::sin(0.7F * static_cast<float>(x)) *
                                         std::cos(0.5F * static_cast<float>(y));
        const float level   = (0.3F + 2.0F * std::exp(-(dx * dx + dy * dy))) * texture;
        const float t       = std::clamp((level - 0.7F) / (0.95F - 0.7F), 0.0F, 1.0F);
        const float neutral = t * t * (3.0F - 2.0F * t);
        host::Rgb   value{};
        for (int c = 0; c < 3; ++c) {
          value[c] = level * (kSurround[c] + neutral * (1.0F - kSurround[c]));
        }
        truth.push_back(value);
        clipped.r.push_back(std::min(value[0], clip[0]));
        clipped.g.push_back(std::min(value[1], clip[1]));
        clipped.b.push_back(std::min(value[2], clip[2]));
      }
    }
  }
};

TEST_F(VulkanHighlightCensoredGaussianTest, TwoCensoredChannelsTakeTheRatioOfTheRingAroundThem) {
  const RingChromaScene scene;
  const auto            cam   = std::span<const float, 4>(RingChromaScene::kCamMul);
  const auto            clip  = hcg::ClipLevels(cam);
  const auto            scale = InverseScale(cam);
  const RectI           crop{0, 0, RingChromaScene::kWidth, RingChromaScene::kHeight};
  const auto            result  = ReconstructOnVulkan(scene.clipped, cam, crop, 0);

  // The texels with green and blue above the clip level and red below it, without the soft ramp
  // of a channel. Blue comes from red alone there: with the ratio of the ring (neutral) the
  // result is the truth; with the ratio of the texels with no censored channel it is 0.5 too high.
  std::size_t           checked = 0;
  double                largest = 0.0;
  for (std::size_t i = 0; i < scene.truth.size(); ++i) {
    const auto& truth   = scene.truth[i];
    bool        in_ramp = false;
    for (int c = 0; c < 3; ++c) {
      in_ramp = in_ramp || (truth[c] > hcg::kCensorStart * clip[c] && truth[c] < 1.05F * clip[c]);
    }
    if (in_ramp || truth[0] > clip[0] || truth[1] <= clip[1] || truth[2] <= clip[2]) {
      continue;
    }
    ++checked;
    for (int c = 0; c < 3; ++c) {
      const double error = std::abs(std::log(result[i * 4 + c] / scale[c] / truth[c]));
      largest            = std::max(largest, error);
      ASSERT_LT(error, 0.05) << "texel " << i << " channel " << c;
    }
  }
  std::printf("[ring chroma] %zu texels with green and blue censored, largest log error %.3g\n",
              checked, largest);
  EXPECT_GT(checked, 500U);
}

TEST_F(VulkanHighlightCensoredGaussianTest,
       UncensoredTexelsKeepTheirValueAndCensoredOnesDoNotFall) {
  const auto raw = RequireRaw(kClippedBayerRaw);
  ASSERT_NE(raw, nullptr);
  const auto  cam    = std::span<const float, 4>(raw->linearization.cam_mul);
  const auto  clip   = ToRgb(cam);
  const auto  scale  = InverseScale(cam);
  const auto  source = LmmsePlanesOf(*raw);
  const RectI crop{0, 0, static_cast<int>(source.width), static_cast<int>(source.height)};
  const auto  result     = ReconstructOnVulkan(source, cam, crop, 0);

  std::size_t uncensored = 0, uncensored_changed = 0, censored = 0, fallen = 0;
  for (std::uint32_t y = 0; y < source.height; ++y) {
    for (std::uint32_t x = 0; x < source.width; ++x) {
      const auto        value = host::Sanitize(source.At(x, y));
      const std::size_t i     = (static_cast<std::size_t>(y) * source.width + x) * 4;
      if (!host::AnyCensored(value, clip)) {
        ++uncensored;
        for (int c = 0; c < 3; ++c) {
          uncensored_changed += result[i + c] != value[c] * scale[c] ? 1 : 0;
        }
        continue;
      }
      ++censored;
      for (int c = 0; c < 3; ++c) {
        fallen += result[i + c] < value[c] * scale[c] ? 1 : 0;
      }
    }
  }
  std::printf("[Bayer] %zu censored texels\n", censored);
  EXPECT_GT(uncensored, static_cast<std::size_t>(source.width) * source.height / 2);
  EXPECT_EQ(uncensored_changed, 0U);
  EXPECT_GE(censored, std::size_t{100000});
  EXPECT_EQ(fallen, 0U);
}

// ---- Recording and requests ---------------------------------------------------------------------

TEST_F(VulkanHighlightCensoredGaussianTest,
       ReconstructionRecordsIntoOneRecordingWithoutASubmission) {
  const OneChromaScene scene;
  const auto           cam = std::span<const float, 4>(OneChromaScene::kCamMul);
  const RectI          crop{8, 4, OneChromaScene::kWidth - 16, OneChromaScene::kHeight - 8};
  VulkanRenderDevice   device;
  auto&                backend = device.Workspace().Device();
  auto&                context = device.CommandContext();
  auto                 r       = UploadFloats(backend, context, scene.clipped.r);
  auto                 g       = UploadFloats(backend, context, scene.clipped.g);
  auto                 b       = UploadFloats(backend, context, scene.clipped.b);
  auto                 destination =
      backend.CreateTexture2D(static_cast<std::uint32_t>(crop.height),
                              static_cast<std::uint32_t>(crop.width), TextureFormat::Rgba32f);
  auto scratch = backend.CreateBuffer(vulkan::raw::HighlightScratchBytes(
      static_cast<std::uint32_t>(crop.width), static_cast<std::uint32_t>(crop.height)));
  backend.Submit(context);
  backend.Wait(context);

  backend.ResetCounters();
  const auto before = vulkan::ReadVulkanApiCounters();
  vulkan::raw::EncodeHighlightPlanesAndPack(backend, context, {&r, 0}, {&g, 0}, {&b, 0},
                                            destination, {&scratch, 0}, cam, crop,
                                            OneChromaScene::kWidth, OneChromaScene::kHeight, 6);
  const auto delta  = vulkan::VulkanApiCounterDelta(before, vulkan::ReadVulkanApiCounters());
  const auto levels = hcg::PyramidLevels(static_cast<std::uint32_t>(crop.width),
                                         static_cast<std::uint32_t>(crop.height));
  // The statistics, a reduction for each level after the first, a combination for each level,
  // and the reconstruction.
  EXPECT_EQ(delta.dispatches, 2 * levels.size() + 1);
  EXPECT_EQ(delta.submits, 0U);
  EXPECT_EQ(delta.waits, 0U);
  EXPECT_EQ(backend.SubmitCount(), 0U);
  EXPECT_EQ(backend.HostToDeviceCopyCount(), 0U);
  EXPECT_TRUE(context.IsRecording());
  const auto pixels = DownloadTexture(backend, context, destination);
  EXPECT_FALSE(context.IsRecording());
  for (std::size_t i = 0; i < pixels.size(); i += 4) {
    ASSERT_EQ(pixels[i + 3], 1.0F) << "texel " << i / 4;
  }
}

TEST_F(VulkanHighlightCensoredGaussianTest, InvalidRequestIsRejectedBeforeACommand) {
  VulkanRenderDevice      device;
  auto&                   backend = device.Workspace().Device();
  auto&                   context = device.CommandContext();
  constexpr std::uint32_t kWidth = 64, kHeight = 32;
  const std::size_t       texels        = std::size_t{kWidth} * kHeight;
  const std::size_t       scratch_bytes = vulkan::raw::HighlightScratchBytes(kWidth, kHeight);
  auto                    rgba          = backend.CreateBuffer(texels * 16 + 64);
  auto                    plane         = backend.CreateBuffer(texels * 4);
  auto                    scratch       = backend.CreateBuffer(scratch_bytes);
  auto                    small_scratch = backend.CreateBuffer(scratch_bytes - 4);
  auto        texture    = backend.CreateTexture2D(kWidth, kHeight, TextureFormat::Rgba32f);
  const float cam_mul[4] = {2.0F, 1.0F, 1.5F, 1.0F};
  const RectI full_crop{0, 0, kWidth, kHeight};

  struct Rejected {
    const char*           name;
    std::function<void()> encode;
  };
  const auto planes = [&](VulkanBufferView r, VulkanBufferView scratch_view, RectI crop, int flip) {
    vulkan::raw::EncodeHighlightPlanesAndPack(backend, context, r, {&plane, 0}, {&plane, 0},
                                              texture, scratch_view, cam_mul, crop, kWidth, kHeight,
                                              flip);
  };
  const auto rgba_request = [&](VulkanBufferView source, VulkanBufferView scratch_view) {
    vulkan::raw::EncodeHighlightRgbaAndPack(backend, context, source, texture, scratch_view,
                                            cam_mul, full_crop, kWidth, kHeight, 0);
  };
  const std::vector<Rejected> requests = {
      {"RGBA source at 4 bytes", [&] { rgba_request({&rgba, 4}, {&scratch, 0}); }},
      {"R plane without a buffer", [&] { planes({}, {&scratch, 0}, full_crop, 0); }},
      {"scratch smaller than the crop",
       [&] { planes({&plane, 0}, {&small_scratch, 0}, full_crop, 0); }},
      {"scratch at 2 bytes", [&] { rgba_request({&rgba, 0}, {&scratch, 2}); }},
      {"crop outside the planes",
       [&] { planes({&plane, 0}, {&scratch, 0}, RectI{0, 1, kWidth, kHeight}, 0); }},
      {"empty crop", [&] { planes({&plane, 0}, {&scratch, 0}, RectI{0, 0, 0, kHeight}, 0); }},
      {"destination of the unturned size for flip 5",
       [&] { planes({&plane, 0}, {&scratch, 0}, full_crop, 5); }},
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
