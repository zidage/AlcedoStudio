//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The Vulkan LMMSE Bayer demosaic (Zhang and Wu, 2005) against a host form of the same equations,
// one stage at a time: the CFA code, the difference words, the R, G, B planes, and the pack into
// the image of the graph. The host form is in this file; it follows the kernel
// demosaic_lmmse.slang. A last test compares the error of the demosaic with the error of RCD on a
// photo that is mosaiced again. Each test runs with the validation layer.

#include "decoders/processor/operators/gpu/vulkan_lmmse_demosaic.hpp"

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
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "../edit/runtime/vulkan_workspace_test_support.hpp"
#include "decoders/processor/operators/gpu/vulkan_raw_encode.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"
#include "vulkan/vulkan_lmmse_kernels.hpp"

namespace alcedo {
namespace {

/// A Bayer RAW (Nikon NEF) of the test images.
constexpr const char*                kBayerRaw       = "raw/airplane/_DSC1704.NEF";
/// Bayer RAW files of the comparison with RCD: an airplane, a building, a landscape, a plant.
constexpr std::array<const char*, 4> kComparisonRaws = {
    "raw/airplane/_DSC1704.NEF", "raw/building/_DSC3870.ARW", "raw/landscape/_DSC4735.ARW",
    "raw/plant/_DSC0180.ARW"};
/// The rows of the RAW that the stage tests use (the host form is slow in a debug build).
constexpr std::uint32_t      kStageRows      = 256;
/// The orientations of LibRaw (`flip`): none, 180 degrees, and the two 90 degree turns.
constexpr std::array<int, 4> kFlips          = {0, 3, 5, 6};

/// The host and the kernel round a value that is at most one float step apart, so a code differs
/// by one at most.
constexpr int                kCodeTolerance  = 1;
/// The planes against the host form on the same difference words: float rounding only.
constexpr double             kPlaneTolerance = 1.0e-5;

using vulkan::lmmse_kernels::kCompandToe;

// ---- The host form of the kernels ---------------------------------------------------------------

struct HostCfa {
  std::vector<std::uint16_t> code;
  int                        width  = 0;
  int                        height = 0;
  int                        red_x  = 0;
  int                        red_y  = 0;

  [[nodiscard]] auto         Unit(int x, int y) const -> float {
    return static_cast<float>(code[static_cast<std::size_t>(y) * width + x]) * (1.0F / 65535.0F);
  }
};

auto RedSiteOf(const BayerPattern2x2& pattern) -> std::array<int, 2> {
  for (int cell = 0; cell < 4; ++cell) {
    if (pattern.rgb_fc[cell] == 0) {
      return {cell & 1, cell >> 1};
    }
  }
  return {0, 0};
}

auto Compand(float linear) -> float {
  return std::sqrt(linear + kCompandToe * kCompandToe) - kCompandToe;
}

/// `EncodeSample` of the kernel: the linear, white balanced sample and its code.
auto HostCode(std::uint16_t sample, int x, int y, const RawLinearizationParams& linearization,
              const BayerPattern2x2& pattern, float sample_limit) -> std::uint16_t {
  const int color = RawColorAt(pattern, y, x);
  float     black = linearization.black_level[color];
  if (linearization.black_tile_width > 0 && linearization.black_tile_height > 0) {
    black +=
        linearization
            .pattern_black[(y % linearization.black_tile_height) * linearization.black_tile_width +
                           x % linearization.black_tile_width];
  }
  const float denominator = linearization.white_level[color] - black;
  float       linear      = 0.0F;
  if (denominator > 0.0F) {
    linear = std::clamp((static_cast<float>(sample) - black) / denominator, 0.0F, 1.0F);
  }
  const float green = linearization.cam_mul[1];
  if (linearization.apply_as_shot_wb != 0 && green > 0.0F && (color == 0 || color == 2)) {
    linear *= linearization.cam_mul[color] / green;
  }
  linear                = std::min(linear, sample_limit);
  const float companded = Compand(linear);
  return static_cast<std::uint16_t>(
      std::clamp(companded * (1.0F / Compand(sample_limit)), 0.0F, 1.0F) * 65535.0F + 0.5F);
}

auto Reflect(int index, int size) -> int {
  const int period = 2 * size - 2;
  const int folded = (index + 16 * period) % period;
  return folded < size ? folded : period - folded;
}

struct Estimate {
  float value = 0.0F;
  float error = 0.0F;
};

constexpr float kVarianceFloor = 1.0e-10F;

auto            DirectionalEstimate(const std::array<float, 21>& samples) -> Estimate {
  constexpr std::array<float, 5> kLowPass = {0.20416369F, 0.18017383F, 0.12383154F, 0.06628224F,
                                                        0.02763055F};
  std::array<float, 17>          observation{};
  for (int k = 0; k < 17; ++k) {
    const float second = 0.25F * (samples[k] + samples[k + 4]) -
                         0.5F * (samples[k + 1] + samples[k + 3]) + 0.5F * samples[k + 2];
    observation[k] = (k & 1) == 0 ? -second : second;
  }
  std::array<float, 9> smooth{};
  float                mean = 0.0F;
  for (int k = 0; k < 9; ++k) {
    smooth[k] = kLowPass[0] * observation[k + 4] +
                kLowPass[1] * (observation[k + 3] + observation[k + 5]) +
                kLowPass[2] * (observation[k + 2] + observation[k + 6]) +
                kLowPass[3] * (observation[k + 1] + observation[k + 7]) +
                kLowPass[4] * (observation[k] + observation[k + 8]);
    mean += smooth[k];
  }
  mean *= (1.0F / 9.0F);
  float signal_variance = 0.0F;
  float noise_variance  = 0.0F;
  for (int k = 0; k < 9; ++k) {
    const float signal = smooth[k] - mean;
    const float noise  = smooth[k] - observation[k + 4];
    signal_variance += signal * signal;
    noise_variance += noise * noise;
  }
  signal_variance *= (1.0F / 9.0F);
  noise_variance *= (1.0F / 9.0F);
  const float total = signal_variance + noise_variance + kVarianceFloor;
  return {mean + signal_variance / total * (observation[8] - mean),
                     signal_variance * noise_variance / total};
}

auto FusedDifference(const HostCfa& cfa, int x, int y) -> float {
  std::array<float, 21> row{};
  std::array<float, 21> column{};
  for (int k = 0; k < 21; ++k) {
    row[k]    = cfa.Unit(Reflect(x + k - 10, cfa.width), Reflect(y, cfa.height));
    column[k] = cfa.Unit(Reflect(x, cfa.width), Reflect(y + k - 10, cfa.height));
  }
  const Estimate horizontal = DirectionalEstimate(row);
  const Estimate vertical   = DirectionalEstimate(column);
  const float    floor_half = 0.5F * kVarianceFloor;
  return ((vertical.error + floor_half) * horizontal.value +
          (horizontal.error + floor_half) * vertical.value) /
         (horizontal.error + vertical.error + kVarianceFloor);
}

auto DifferenceCode(float difference) -> std::uint32_t {
  const float scaled = std::clamp(difference, -1.0F, 1.0F) * 32767.0F;
  return static_cast<std::uint32_t>(static_cast<std::int32_t>(std::floor(scaled + 0.5F))) & 0xFFFFU;
}

auto HostDifferenceWords(const HostCfa& cfa) -> std::vector<std::uint32_t> {
  const int                  cells_x = (cfa.width + 1) / 2;
  const int                  cells_y = (cfa.height + 1) / 2;
  std::vector<std::uint32_t> words(static_cast<std::size_t>(cells_x) * cells_y);
  for (int cy = 0; cy < cells_y; ++cy) {
    for (int cx = 0; cx < cells_x; ++cx) {
      const float red  = FusedDifference(cfa, cx * 2 + cfa.red_x, cy * 2 + cfa.red_y);
      const float blue = FusedDifference(cfa, cx * 2 + 1 - cfa.red_x, cy * 2 + 1 - cfa.red_y);
      words[static_cast<std::size_t>(cy) * cells_x + cx] =
          DifferenceCode(red) | (DifferenceCode(blue) << 16);
    }
  }
  return words;
}

/// The signed 16-bit half of @p word: the low half for red, the high half for blue.
auto SignedHalf(std::uint32_t word, bool red) -> int {
  return static_cast<std::int16_t>(red ? word & 0xFFFFU : word >> 16);
}

struct HostSource {
  const HostCfa&                    cfa;
  const std::vector<std::uint32_t>& words;

  [[nodiscard]] auto DifferenceAt(int x, int y, int offset_x, int offset_y) const -> float {
    const int cells_x = (cfa.width + 1) / 2;
    const int cells_y = (cfa.height + 1) / 2;
    // The division rounds to minus infinity, as the arithmetic shift of the kernel.
    const int cell_x =
        std::clamp(static_cast<int>(std::floor((x - offset_x) / 2.0)), 0, cells_x - 1);
    const int cell_y =
        std::clamp(static_cast<int>(std::floor((y - offset_y) / 2.0)), 0, cells_y - 1);
    const auto word = words[static_cast<std::size_t>(cell_y) * cells_x + cell_x];
    return static_cast<float>(SignedHalf(word, offset_x == cfa.red_x)) * (1.0F / 32767.0F);
  }

  [[nodiscard]] auto Diagonal(int x, int y, int offset_x, int offset_y) const -> float {
    return 0.25F * (DifferenceAt(x - 1, y - 1, offset_x, offset_y) +
                    DifferenceAt(x + 1, y - 1, offset_x, offset_y) +
                    DifferenceAt(x - 1, y + 1, offset_x, offset_y) +
                    DifferenceAt(x + 1, y + 1, offset_x, offset_y));
  }

  [[nodiscard]] auto Axial(int x, int y, int axis_x, int axis_y, int offset_x, int offset_y) const
      -> float {
    const int   far_x    = 2 * axis_y;
    const int   far_y    = 2 * axis_x;
    const float near_sum = DifferenceAt(x - axis_x, y - axis_y, offset_x, offset_y) +
                           DifferenceAt(x + axis_x, y + axis_y, offset_x, offset_y);
    const float far_sum = DifferenceAt(x - axis_x - far_x, y - axis_y - far_y, offset_x, offset_y) +
                          DifferenceAt(x - axis_x + far_x, y - axis_y + far_y, offset_x, offset_y) +
                          DifferenceAt(x + axis_x - far_x, y + axis_y - far_y, offset_x, offset_y) +
                          DifferenceAt(x + axis_x + far_x, y + axis_y + far_y, offset_x, offset_y);
    return 0.375F * near_sum + 0.0625F * far_sum;
  }

  [[nodiscard]] auto UnitRgbAt(int x, int y) const -> std::array<float, 3> {
    const float native     = cfa.Unit(x, y);
    const int   blue_x     = 1 - cfa.red_x;
    const int   blue_y     = 1 - cfa.red_y;
    const bool  red_column = (x & 1) == cfa.red_x;
    const bool  red_row    = (y & 1) == cfa.red_y;
    if (red_column && red_row) {
      const float green = native + DifferenceAt(x, y, cfa.red_x, cfa.red_y);
      return {native, green, green - Diagonal(x, y, blue_x, blue_y)};
    }
    if (!red_column && !red_row) {
      const float green = native + DifferenceAt(x, y, blue_x, blue_y);
      return {green - Diagonal(x, y, cfa.red_x, cfa.red_y), green, native};
    }
    const int red_axis_x = red_row ? 1 : 0;
    const int red_axis_y = 1 - red_axis_x;
    return {native - Axial(x, y, red_axis_x, red_axis_y, cfa.red_x, cfa.red_y), native,
            native - Axial(x, y, red_axis_y, red_axis_x, blue_x, blue_y)};
  }
};

auto UnitToLinear(float unit, float range) -> float {
  const float companded = std::max(unit, 0.0F) * range;
  return companded * (companded + 2.0F * kCompandToe);
}

struct Planes {
  std::vector<float> r;
  std::vector<float> g;
  std::vector<float> b;
};

auto HostPlanes(const HostCfa& cfa, const std::vector<std::uint32_t>& words, float sample_limit)
    -> Planes {
  const HostSource  source{cfa, words};
  const float       range = Compand(sample_limit);
  const std::size_t count = static_cast<std::size_t>(cfa.width) * cfa.height;
  Planes planes{std::vector<float>(count), std::vector<float>(count), std::vector<float>(count)};
  for (int y = 0; y < cfa.height; ++y) {
    for (int x = 0; x < cfa.width; ++x) {
      const auto        unit  = source.UnitRgbAt(x, y);
      const std::size_t index = static_cast<std::size_t>(y) * cfa.width + x;
      planes.r[index]         = UnitToLinear(unit[0], range);
      planes.g[index]         = UnitToLinear(unit[1], range);
      planes.b[index]         = UnitToLinear(unit[2], range);
    }
  }
  return planes;
}

/// The pack rule of raw_pack.slangh on the host: the crop of the planes with the inverse white
/// balance, turned by @p flip, as RGBA.
auto HostPack(const Planes& planes, int plane_width, RectI crop, std::span<const float, 4> cam_mul,
              int flip) -> std::vector<float> {
  const float                green     = std::max(cam_mul[1], 1.0e-6F);
  const std::array<float, 3> scale     = {green / std::max(cam_mul[0], 1.0e-6F), 1.0F,
                                          green / std::max(cam_mul[2], 1.0e-6F)};
  const int          destination_width = (flip == 5 || flip == 6) ? crop.height : crop.width;
  std::vector<float> rgba(static_cast<std::size_t>(crop.width) * crop.height * 4);
  for (int y = 0; y < crop.height; ++y) {
    for (int x = 0; x < crop.width; ++x) {
      int dx = x;
      int dy = y;
      if (flip == 3) {
        dx = crop.width - 1 - x;
        dy = crop.height - 1 - y;
      } else if (flip == 5) {
        dx = y;
        dy = crop.width - 1 - x;
      } else if (flip == 6) {
        dx = crop.height - 1 - y;
        dy = x;
      }
      const std::size_t source = static_cast<std::size_t>(crop.y + y) * plane_width + (crop.x + x);
      const std::size_t texel  = (static_cast<std::size_t>(dy) * destination_width + dx) * 4;
      rgba[texel]              = planes.r[source] * scale[0];
      rgba[texel + 1]          = planes.g[source] * scale[1];
      rgba[texel + 2]          = planes.b[source] * scale[2];
      rgba[texel + 3]          = 1.0F;
    }
  }
  return rgba;
}

// ---- The Vulkan stages --------------------------------------------------------------------------

/// A CFA of U16 samples with its parameters.
struct CfaInput {
  std::vector<std::uint16_t> samples;
  std::uint32_t              width  = 0;
  std::uint32_t              height = 0;
  RawLinearizationParams     linearization;
  RawCfaPattern              pattern;
};

struct StageResults {
  std::vector<std::uint16_t> code;
  std::vector<std::uint32_t> words;
  Planes                     planes;
};

template <class T>
auto DownloadValues(VulkanBackend& backend, VulkanCommandContext& context,
                    const VulkanBackend::Buffer& buffer, std::size_t count) -> std::vector<T> {
  std::vector<T> values(count);
  backend.DownloadBufferRange(buffer, 0, std::as_writable_bytes(std::span<T>(values)), context);
  return values;
}

/// The device buffers of the demosaic of @p input after `EncodeLmmseCfaCode` and
/// `EncodeLmmseDifference` are recorded.
struct RecordedDemosaic {
  VulkanBackend::Buffer cfa;
  VulkanBackend::Buffer parameters;
  VulkanBackend::Buffer difference;
};

auto RecordDemosaic(VulkanBackend& backend, VulkanCommandContext& context, const CfaInput& input,
                    float sample_limit) -> RecordedDemosaic {
  RecordedDemosaic recorded{
      .cfa        = backend.CreateBuffer(vulkan::raw::LmmseCfaCodeBytes(input.width, input.height)),
      .parameters = backend.CreateBuffer(vulkan::raw::kToLinearRefParameterBytes),
      .difference =
          backend.CreateBuffer(vulkan::raw::LmmseDifferenceBytes(input.width, input.height)),
  };
  backend.UploadBufferRange(recorded.cfa, 0,
                            std::as_bytes(std::span<const std::uint16_t>(input.samples)), context);
  vulkan::raw::EncodeLmmseCfaCode(backend, context, {&recorded.cfa, 0}, {&recorded.parameters, 0},
                                  input.width, input.height, input.linearization, input.pattern,
                                  sample_limit);
  vulkan::raw::EncodeLmmseDifference(backend, context, {&recorded.cfa, 0},
                                     {&recorded.difference, 0}, input.pattern.bayer_pattern,
                                     input.width, input.height);
  return recorded;
}

auto RunStages(const CfaInput& input, float sample_limit) -> StageResults {
  VulkanRenderDevice device;
  auto&              backend  = device.Workspace().Device();
  auto&              context  = device.CommandContext();
  const std::size_t  count    = static_cast<std::size_t>(input.width) * input.height;
  auto               recorded = RecordDemosaic(backend, context, input, sample_limit);
  auto               r        = backend.CreateBuffer(count * sizeof(float));
  auto               g        = backend.CreateBuffer(count * sizeof(float));
  auto               b        = backend.CreateBuffer(count * sizeof(float));
  vulkan::raw::EncodeLmmsePlanes(backend, context, {&recorded.cfa, 0}, {&recorded.difference, 0},
                                 {&r, 0}, {&g, 0}, {&b, 0}, input.pattern.bayer_pattern,
                                 input.width, input.height, sample_limit);
  StageResults results;
  results.code  = DownloadValues<std::uint16_t>(backend, context, recorded.cfa, count);
  results.words = DownloadValues<std::uint32_t>(
      backend, context, recorded.difference,
      vulkan::raw::LmmseDifferenceBytes(input.width, input.height) / sizeof(std::uint32_t));
  results.planes = {DownloadValues<float>(backend, context, r, count),
                    DownloadValues<float>(backend, context, g, count),
                    DownloadValues<float>(backend, context, b, count)};
  return results;
}

auto PackOnVulkan(const CfaInput& input, float sample_limit, RectI crop, int flip)
    -> std::vector<float> {
  VulkanRenderDevice device;
  auto&              backend     = device.Workspace().Device();
  auto&              context     = device.CommandContext();
  auto               recorded    = RecordDemosaic(backend, context, input, sample_limit);
  const bool         turned      = flip == 5 || flip == 6;
  auto               destination = backend.CreateTexture2D(
      static_cast<std::uint32_t>(turned ? crop.height : crop.width),
      static_cast<std::uint32_t>(turned ? crop.width : crop.height), TextureFormat::Rgba32f);
  vulkan::raw::EncodeLmmsePackCropInverseOrient(
      backend, context, {&recorded.cfa, 0}, {&recorded.difference, 0}, destination, crop,
      input.pattern.bayer_pattern, input.width, input.height, sample_limit,
      input.linearization.cam_mul, flip);
  std::vector<float> rgba(static_cast<std::size_t>(crop.width) * crop.height * 4);
  backend.DownloadTexture2D(destination, std::as_writable_bytes(std::span<float>(rgba)), context);
  return rgba;
}

// ---- Comparisons --------------------------------------------------------------------------------

auto HostCfaOf(const CfaInput& input, std::vector<std::uint16_t> code) -> HostCfa {
  const auto red = RedSiteOf(input.pattern.bayer_pattern);
  return {std::move(code), static_cast<int>(input.width), static_cast<int>(input.height), red[0],
          red[1]};
}

void ExpectCodesWithinTolerance(const std::string& label, const CfaInput& input, float sample_limit,
                                const std::vector<std::uint16_t>& code) {
  ASSERT_EQ(code.size(), input.samples.size()) << label;
  int         largest = 0;
  std::size_t above   = 0;
  for (std::size_t i = 0; i < code.size(); ++i) {
    const int x          = static_cast<int>(i % input.width);
    const int y          = static_cast<int>(i / input.width);
    const int host       = HostCode(input.samples[i], x, y, input.linearization,
                                    input.pattern.bayer_pattern, sample_limit);
    const int difference = std::abs(host - static_cast<int>(code[i]));
    largest              = std::max(largest, difference);
    above += difference > kCodeTolerance ? 1 : 0;
  }
  std::printf("[%s] CFA code: largest difference %d of %zu codes\n", label.c_str(), largest,
              code.size());
  EXPECT_EQ(above, 0U) << label << ": largest code difference " << largest;
}

void ExpectWordsWithinTolerance(const std::string& label, const std::vector<std::uint32_t>& host,
                                const std::vector<std::uint32_t>& vulkan) {
  ASSERT_EQ(host.size(), vulkan.size()) << label;
  int         largest = 0;
  std::size_t above   = 0;
  for (std::size_t i = 0; i < host.size(); ++i) {
    for (const bool red : {true, false}) {
      const int difference = std::abs(SignedHalf(host[i], red) - SignedHalf(vulkan[i], red));
      largest              = std::max(largest, difference);
      above += difference > kCodeTolerance ? 1 : 0;
    }
  }
  std::printf("[%s] difference words: largest difference %d of %zu words\n", label.c_str(), largest,
              host.size());
  EXPECT_EQ(above, 0U) << label << ": largest difference " << largest;
}

void ExpectValuesWithinTolerance(const std::string& label, std::span<const float> host,
                                 std::span<const float> vulkan, double tolerance) {
  ASSERT_EQ(host.size(), vulkan.size()) << label;
  double      largest = 0.0;
  std::size_t index   = 0;
  std::size_t above   = 0;
  for (std::size_t i = 0; i < host.size(); ++i) {
    const double difference = std::abs(static_cast<double>(host[i]) - vulkan[i]) /
                              std::max(1.0, std::abs(static_cast<double>(host[i])));
    if (!(difference <= largest)) {
      largest = difference;
      index   = i;
    }
    above += !(difference <= tolerance) ? 1 : 0;
  }
  std::printf("[%s] largest difference %.3e at index %zu (host %.9g, Vulkan %.9g)\n", label.c_str(),
              largest, index, host[index], vulkan[index]);
  EXPECT_EQ(above, 0U) << label << ": largest difference " << largest << " at index " << index;
}

/// Each stage of the demosaic of @p input against the host form of the stage on the Vulkan result
/// of the stage before.
void ExpectStagesEqualHost(const std::string& label, const CfaInput& input, float sample_limit) {
  const StageResults results = RunStages(input, sample_limit);
  ExpectCodesWithinTolerance(label, input, sample_limit, results.code);
  const HostCfa cfa = HostCfaOf(input, results.code);
  ExpectWordsWithinTolerance(label, HostDifferenceWords(cfa), results.words);
  const Planes host = HostPlanes(cfa, results.words, sample_limit);
  ExpectValuesWithinTolerance(label + " R", host.r, results.planes.r, kPlaneTolerance);
  ExpectValuesWithinTolerance(label + " G", host.g, results.planes.g, kPlaneTolerance);
  ExpectValuesWithinTolerance(label + " B", host.b, results.planes.b, kPlaneTolerance);
}

// ---- Inputs -------------------------------------------------------------------------------------

auto LoadBayerRaw(const std::string& relative = kBayerRaw)
    -> std::shared_ptr<const PreparedRawInput> {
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

/// The first @p rows rows of the RAW.
auto RowsOfRaw(const PreparedRawInput& raw, std::uint32_t rows) -> CfaInput {
  CfaInput input;
  input.width  = raw.host_extent.width;
  input.height = rows;
  input.samples.resize(static_cast<std::size_t>(input.width) * rows);
  std::memcpy(input.samples.data(), raw.pixels.bytes.get(),
              input.samples.size() * sizeof(std::uint16_t));
  input.linearization = raw.linearization;
  input.pattern       = raw.cfa_pattern;
  return input;
}

/// The Bayer pattern with red at (@p red_x, @p red_y) of the 2 x 2 cell.
auto BayerPatternWithRedAt(int red_x, int red_y) -> RawCfaPattern {
  RawCfaPattern pattern;
  const int     red       = (red_y << 1) | red_x;
  const int     blue      = 3 - red;
  int           raw_green = 1;
  for (int cell = 0; cell < 4; ++cell) {
    if (cell == red) {
      pattern.bayer_pattern.rgb_fc[cell] = 0;
      pattern.bayer_pattern.raw_fc[cell] = 0;
    } else if (cell == blue) {
      pattern.bayer_pattern.rgb_fc[cell] = 2;
      pattern.bayer_pattern.raw_fc[cell] = 2;
    } else {
      pattern.bayer_pattern.rgb_fc[cell] = 1;
      pattern.bayer_pattern.raw_fc[cell] = raw_green;
      raw_green                          = 3;
    }
  }
  return pattern;
}

/// A CFA of a scene with waves, one edge, and noise, with a white balance that gives samples above
/// 1. The random values come from a fixed start value.
auto SyntheticCfa(std::uint32_t width, std::uint32_t height, const RawCfaPattern& pattern)
    -> CfaInput {
  CfaInput input;
  input.width   = width;
  input.height  = height;
  input.pattern = pattern;
  for (int c = 0; c < 4; ++c) {
    input.linearization.black_level[c] = 256.0F;
    input.linearization.white_level[c] = 16383.0F;
  }
  input.linearization.cam_mul[0]       = 2.0F;
  input.linearization.cam_mul[2]       = 1.5F;
  input.linearization.apply_as_shot_wb = 1;
  std::mt19937                          generator(20261130U);
  std::uniform_real_distribution<float> noise(-0.01F, 0.01F);
  const std::array<float, 3>            tint = {0.45F, 1.0F, 0.6F};
  input.samples.resize(static_cast<std::size_t>(width) * height);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const float fx    = static_cast<float>(x);
      const float fy    = static_cast<float>(y);
      float       scene = 0.4F + 0.25F * std::sin(fx * 0.37F) * std::cos(fy * 0.23F);
      if (x * 2 > width + y) {
        scene += 0.3F;
      }
      const int color = RgbColorAt(pattern.bayer_pattern, static_cast<int>(y), static_cast<int>(x));
      const float value = std::clamp(scene * tint[color] + noise(generator), 0.0F, 1.0F);
      input.samples[static_cast<std::size_t>(y) * width + x] =
          static_cast<std::uint16_t>(256.0F + value * (16383.0F - 256.0F) + 0.5F);
    }
  }
  return input;
}

class VulkanLmmseDemosaicTest : public vulkan_workspace_test::VulkanWorkspaceFixture {};

// ---- Tests --------------------------------------------------------------------------------------

TEST_F(VulkanLmmseDemosaicTest, StagesOfARealBayerRawEqualTheHostForm) {
  const auto raw = LoadBayerRaw();
  ASSERT_NE(raw, nullptr) << "test image is missing: " << kBayerRaw;
  const CfaInput input = RowsOfRaw(*raw, kStageRows);
  // Without and with the samples above 1 of the highlight reconstruction.
  ExpectStagesEqualHost("NEF, limit 1", input,
                        vulkan::raw::LmmseSampleLimit(input.linearization, true));
  ExpectStagesEqualHost("NEF, white balance limit", input,
                        vulkan::raw::LmmseSampleLimit(input.linearization, false));
}

TEST_F(VulkanLmmseDemosaicTest, EachBayerPatternAndOddSizeEqualsTheHostForm) {
  // Sizes below and above the reach of 10 samples; an odd size has a last cell with sites
  // outside the CFA.
  const std::array<std::array<std::uint32_t, 2>, 4> sizes = {{{64, 48}, {37, 29}, {7, 5}, {2, 2}}};
  for (const auto& size : sizes) {
    for (int red = 0; red < 4; ++red) {
      const auto     pattern = BayerPatternWithRedAt(red & 1, red >> 1);
      const CfaInput input   = SyntheticCfa(size[0], size[1], pattern);
      const float    limit   = vulkan::raw::LmmseSampleLimit(input.linearization, false);
      EXPECT_FLOAT_EQ(limit, 2.0F);
      ExpectStagesEqualHost(std::to_string(size[0]) + " x " + std::to_string(size[1]) + " " +
                                DescribeBayerPattern(pattern.bayer_pattern),
                            input, limit);
    }
  }
}

TEST_F(VulkanLmmseDemosaicTest, PackWithACropAndEachOrientationEqualsThePackOfThePlanes) {
  const CfaInput     input   = SyntheticCfa(96, 70, BayerPatternWithRedAt(1, 0));
  const float        limit   = vulkan::raw::LmmseSampleLimit(input.linearization, false);
  const StageResults results = RunStages(input, limit);
  const RectI        crop{5, 3, 80, 61};
  for (const int flip : kFlips) {
    ExpectValuesWithinTolerance("pack flip=" + std::to_string(flip),
                                HostPack(results.planes, static_cast<int>(input.width), crop,
                                         input.linearization.cam_mul, flip),
                                PackOnVulkan(input, limit, crop, flip), 1.0e-6);
  }
}

TEST_F(VulkanLmmseDemosaicTest, NativeSampleOfEachSiteKeepsItsCodedValue) {
  const CfaInput     input   = SyntheticCfa(40, 32, BayerPatternWithRedAt(0, 1));
  const float        limit   = 1.0F;
  const StageResults results = RunStages(input, limit);
  const float        range   = Compand(limit);
  std::size_t        wrong   = 0;
  for (std::uint32_t y = 0; y < input.height; ++y) {
    for (std::uint32_t x = 0; x < input.width; ++x) {
      const std::size_t index = static_cast<std::size_t>(y) * input.width + x;
      const float       expected =
          UnitToLinear(static_cast<float>(results.code[index]) * (1.0F / 65535.0F), range);
      const int color =
          RgbColorAt(input.pattern.bayer_pattern, static_cast<int>(y), static_cast<int>(x));
      const float value = color == 0   ? results.planes.r[index]
                          : color == 1 ? results.planes.g[index]
                                       : results.planes.b[index];
      wrong += std::abs(value - expected) > 1.0e-6F ? 1 : 0;
    }
  }
  EXPECT_EQ(wrong, 0U);
}

TEST_F(VulkanLmmseDemosaicTest, RequestOutsideTheMethodThrowsBeforeACommand) {
  VulkanRenderDevice device;
  auto&              backend    = device.Workspace().Device();
  auto&              context    = device.CommandContext();
  CfaInput           input      = SyntheticCfa(16, 16, BayerPatternWithRedAt(0, 0));
  auto               cfa        = backend.CreateBuffer(vulkan::raw::LmmseCfaCodeBytes(16, 16));
  auto               parameters = backend.CreateBuffer(vulkan::raw::kToLinearRefParameterBytes);
  auto               difference = backend.CreateBuffer(vulkan::raw::LmmseDifferenceBytes(16, 16));

  RawCfaPattern      xtrans     = input.pattern;
  xtrans.kind                   = RawCfaKind::XTrans6x6;
  EXPECT_THROW(vulkan::raw::EncodeLmmseCfaCode(backend, context, {&cfa, 0}, {&parameters, 0}, 16,
                                               16, input.linearization, xtrans, 1.0F),
               std::invalid_argument);
  // Red and blue in one row: not a Bayer pattern.
  BayerPattern2x2 row_pattern;
  row_pattern.rgb_fc[0] = 0;
  row_pattern.rgb_fc[1] = 2;
  row_pattern.rgb_fc[2] = 1;
  row_pattern.rgb_fc[3] = 1;
  EXPECT_THROW(vulkan::raw::EncodeLmmseDifference(backend, context, {&cfa, 0}, {&difference, 0},
                                                  row_pattern, 16, 16),
               std::invalid_argument);
  EXPECT_THROW(vulkan::raw::EncodeLmmseDifference(backend, context, {&cfa, 0}, {&difference, 0},
                                                  input.pattern.bayer_pattern, 1, 16),
               std::invalid_argument);
  // A difference range of a smaller CFA.
  auto small = backend.CreateBuffer(vulkan::raw::LmmseDifferenceBytes(8, 8));
  EXPECT_THROW(vulkan::raw::EncodeLmmseDifference(backend, context, {&cfa, 0}, {&small, 0},
                                                  input.pattern.bayer_pattern, 16, 16),
               std::invalid_argument);
  EXPECT_THROW(vulkan::raw::EncodeLmmseCfaCode(backend, context, {&cfa, 0}, {&parameters, 0}, 16,
                                               16, input.linearization, input.pattern, 0.0F),
               std::invalid_argument);
}

// ---- The error on a photo that is mosaiced again ---------------------------------------------

/// The measured RGB of the RAW at one twelfth of its size: each 12 x 12 block of the CFA gives one
/// RGB texel, the mean of its 36 red, 72 green, and 36 blue samples. The mean makes the image
/// sharp at the size of a texel and its noise small against the error of a demosaic.
struct MeasuredRgb {
  std::vector<float> rgb;  ///< width * height * 3, each value in [0, 1]
  std::uint32_t      width  = 0;
  std::uint32_t      height = 0;
};

auto MeasuredRgbOf(const PreparedRawInput& raw) -> MeasuredRgb {
  constexpr std::uint32_t kStep     = 12;
  const std::uint32_t     raw_width = raw.host_extent.width;
  const auto*             samples = reinterpret_cast<const std::uint16_t*>(raw.pixels.bytes.get());
  const float             limit   = vulkan::raw::LmmseSampleLimit(raw.linearization, false);
  const float             range   = Compand(limit);
  MeasuredRgb             measured;
  measured.width         = std::min<std::uint32_t>(raw_width / kStep, 1024) / 2 * 2;
  measured.height        = std::min<std::uint32_t>(raw.host_extent.height / kStep, 768) / 2 * 2;
  // The center of the photo.
  const std::uint32_t x0 = (raw_width / kStep - measured.width) / 2 * kStep;
  const std::uint32_t y0 = (raw.host_extent.height / kStep - measured.height) / 2 * kStep;
  measured.rgb.assign(static_cast<std::size_t>(measured.width) * measured.height * 3, 0.0F);
  for (std::uint32_t y = 0; y < measured.height; ++y) {
    for (std::uint32_t x = 0; x < measured.width; ++x) {
      std::array<float, 3> sum{};
      std::array<int, 3>   count{};
      for (std::uint32_t dy = 0; dy < kStep; ++dy) {
        for (std::uint32_t dx = 0; dx < kStep; ++dx) {
          const int  sx    = static_cast<int>(x0 + x * kStep + dx);
          const int  sy    = static_cast<int>(y0 + y * kStep + dy);
          const int  color = RgbColorAt(raw.cfa_pattern.bayer_pattern, sy, sx);
          const auto code = HostCode(samples[static_cast<std::size_t>(sy) * raw_width + sx], sx, sy,
                                     raw.linearization, raw.cfa_pattern.bayer_pattern, limit);
          sum[color] += UnitToLinear(static_cast<float>(code) * (1.0F / 65535.0F), range) / limit;
          ++count[color];
        }
      }
      for (int c = 0; c < 3; ++c) {
        measured.rgb[(static_cast<std::size_t>(y) * measured.width + x) * 3 + c] =
            sum[c] / static_cast<float>(count[c]);
      }
    }
  }
  return measured;
}

/// The mean square error of @p planes against @p measured in the square root of the values (a
/// uniform scale for the noise of the sensor), without a border of 16 texels.
auto ErrorAgainst(const MeasuredRgb& measured, const Planes& planes) -> std::array<double, 3> {
  constexpr std::uint32_t kBorder = 16;
  std::array<double, 3>   sum{};
  std::size_t             count = 0;
  const auto encode = [](float value) { return std::sqrt(std::clamp(value, 0.0F, 1.0F)); };
  for (std::uint32_t y = kBorder; y + kBorder < measured.height; ++y) {
    for (std::uint32_t x = kBorder; x + kBorder < measured.width; ++x) {
      const std::size_t          index  = static_cast<std::size_t>(y) * measured.width + x;
      const std::array<float, 3> values = {planes.r[index], planes.g[index], planes.b[index]};
      for (int c = 0; c < 3; ++c) {
        const double difference = encode(values[c]) - encode(measured.rgb[index * 3 + c]);
        sum[c] += difference * difference;
      }
      ++count;
    }
  }
  return {sum[0] / static_cast<double>(count), sum[1] / static_cast<double>(count),
          sum[2] / static_cast<double>(count)};
}

auto RcdOnVulkan(const std::vector<float>& linear, const BayerPattern2x2& pattern,
                 std::uint32_t width, std::uint32_t height) -> Planes {
  const std::size_t  bytes = linear.size() * sizeof(float);
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  auto&              context = device.CommandContext();
  auto               cfa     = backend.CreateBuffer(bytes);
  backend.UploadBufferRange(cfa, 0, std::as_bytes(std::span<const float>(linear)), context);
  auto r = backend.CreateBuffer(bytes), g = backend.CreateBuffer(bytes);
  auto b = backend.CreateBuffer(bytes), vh = backend.CreateBuffer(bytes);
  auto pq = backend.CreateBuffer(bytes);
  vulkan::raw::EncodeBayerRcd(backend, context, {&cfa, 0},
                              {{&r, 0}, {&g, 0}, {&b, 0}, {&vh, 0}, {&pq, 0}}, pattern, width,
                              height);
  return {DownloadValues<float>(backend, context, r, linear.size()),
          DownloadValues<float>(backend, context, g, linear.size()),
          DownloadValues<float>(backend, context, b, linear.size())};
}

/// The errors of LMMSE and of RCD on the measured image of @p relative as an RGGB CFA.
struct ErrorPair {
  std::array<double, 3> lmmse{};
  std::array<double, 3> rcd{};
};

auto ErrorsOnMeasuredImageOf(const std::string& relative) -> ErrorPair {
  const auto raw = LoadBayerRaw(relative);
  if (raw == nullptr) {
    ADD_FAILURE() << "test image is missing: " << relative;
    return {};
  }
  const MeasuredRgb measured = MeasuredRgbOf(*raw);

  // The measured image as an RGGB CFA of 16-bit samples without a white balance.
  CfaInput          input;
  input.width   = measured.width;
  input.height  = measured.height;
  input.pattern = BayerPatternWithRedAt(0, 0);
  for (int c = 0; c < 4; ++c) {
    input.linearization.white_level[c] = 65535.0F;
  }
  input.linearization.apply_as_shot_wb = 0;
  input.samples.resize(static_cast<std::size_t>(input.width) * input.height);
  std::vector<float> linear(input.samples.size());
  for (std::uint32_t y = 0; y < input.height; ++y) {
    for (std::uint32_t x = 0; x < input.width; ++x) {
      const std::size_t index = static_cast<std::size_t>(y) * input.width + x;
      const int         color =
          RgbColorAt(input.pattern.bayer_pattern, static_cast<int>(y), static_cast<int>(x));
      input.samples[index] =
          static_cast<std::uint16_t>(measured.rgb[index * 3 + color] * 65535.0F + 0.5F);
      linear[index] = static_cast<float>(input.samples[index]) * (1.0F / 65535.0F);
    }
  }

  ErrorPair errors;
  errors.lmmse = ErrorAgainst(measured, RunStages(input, 1.0F).planes);
  errors.rcd   = ErrorAgainst(
      measured, RcdOnVulkan(linear, input.pattern.bayer_pattern, input.width, input.height));
  const auto decibel = [](double error) { return -10.0 * std::log10(error); };
  std::printf("[%s, %u x %u] LMMSE R %.2f G %.2f B %.2f dB; RCD R %.2f G %.2f B %.2f dB\n",
              relative.c_str(), input.width, input.height, decibel(errors.lmmse[0]),
              decibel(errors.lmmse[1]), decibel(errors.lmmse[2]), decibel(errors.rcd[0]),
              decibel(errors.rcd[1]), decibel(errors.rcd[2]));
  return errors;
}

TEST_F(VulkanLmmseDemosaicTest, GreenErrorOnPhotosMosaicedAgainIsBelowTheErrorOfRcd) {
  for (const char* relative : kComparisonRaws) {
    const ErrorPair errors = ErrorsOnMeasuredImageOf(relative);
    EXPECT_LT(errors.lmmse[1], errors.rcd[1]) << relative;
  }
}

}  // namespace
}  // namespace alcedo
