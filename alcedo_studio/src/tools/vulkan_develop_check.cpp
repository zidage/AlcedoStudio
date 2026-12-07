// Copyright 2026 Yurun Zi
// SPDX-License-Identifier: GPL-3.0-only
// Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "vulkan_develop_check.hpp"

#include <QString>
#include <QtGlobal>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "decoders/processor/raw_linearization_params.hpp"
#include "decoders/processor/raw_processor_pattern.hpp"
#include "edit/geometry/render_request.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/input/prepared_raw_input.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/runtime/execution_plan.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/vulkan/vulkan_develop_pass.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"

namespace alcedo::gpu_check {
namespace {

// The built-in image (#1302): 256 x 256 RGGB, black level 0, white level 16383, as-shot white
// balance 2.0 / 1.0 / 1.5. The raw values of each 2x2 cell give a neutral scene value.
constexpr std::uint32_t kSize        = 256;
constexpr float         kWhite       = 16383.0F;
constexpr float         kCamMul[3]   = {2.0F, 1.0F, 1.5F};
// Rows 0 to 191: a horizontal ramp of the scene value from 0.05 to 0.5.
constexpr std::uint32_t kRampRows    = 192;
// Rows 192 to 255: the highlight band, scene value 0.25 with two discs of radius 18. The left disc
// is clipped in each channel; the right one is clipped in green only (red and blue at 0.95), so
// the highlight reconstruction has both of its cases.
constexpr float         kBandValue   = 0.25F;
constexpr float         kDiscRadius  = 18.0F;
constexpr float         kDiscCenterY = 224.0F;
constexpr float         kDiscLeftX   = 64.0F;
constexpr float         kDiscRightX  = 192.0F;
// The areas that the test reads; a margin keeps the image edge and the band edge out.
constexpr std::uint32_t kMargin      = 8;
// Relative tolerance of the ramp mean, and the factor of the band mean.
constexpr double        kRampTolerance = 0.10;
constexpr double        kBandFactor    = 2.0;

auto RampValue(std::uint32_t x) -> float {
  return 0.05F + 0.45F * static_cast<float>(x) / static_cast<float>(kSize - 1);
}

enum class Disc : std::uint8_t { None, AllClipped, GreenClipped };

auto DiscAt(std::uint32_t x, std::uint32_t y) -> Disc {
  const auto inside = [x, y](float cx) {
    const float dx = static_cast<float>(x) - cx;
    const float dy = static_cast<float>(y) - kDiscCenterY;
    return dx * dx + dy * dy <= kDiscRadius * kDiscRadius;
  };
  if (y < kRampRows) {
    return Disc::None;
  }
  if (inside(kDiscLeftX)) {
    return Disc::AllClipped;
  }
  if (inside(kDiscRightX)) {
    return Disc::GreenClipped;
  }
  return Disc::None;
}

/// The scene value of channel @p color (0 red, 1 green, 2 blue) at (@p x, @p y), with a clipped
/// channel at the clip level 1.
auto SceneValue(std::uint32_t x, std::uint32_t y, int color) -> float {
  if (y < kRampRows) {
    return RampValue(x);
  }
  switch (DiscAt(x, y)) {
    case Disc::AllClipped:
      return 1.0F;
    case Disc::GreenClipped:
      return color == 1 ? 1.0F : 0.95F;
    case Disc::None:
      break;
  }
  return kBandValue;
}

/// The raw value of the CFA sample of channel @p color at (@p x, @p y).
auto RawValue(std::uint32_t x, std::uint32_t y, int color) -> std::uint16_t {
  const Disc disc = DiscAt(x, y);
  if (disc == Disc::AllClipped || (disc == Disc::GreenClipped && color == 1)) {
    return static_cast<std::uint16_t>(kWhite);
  }
  const float raw = SceneValue(x, y, color) * kWhite / (kCamMul[color] / kCamMul[1]);
  return static_cast<std::uint16_t>(std::lround(std::min(raw, kWhite)));
}

/// The expected Develop value of channel @p color at (@p x, @p y): the raw value over the white
/// level. `develop.sensor_linear` is camera RGB before the white balance, which the camera color
/// stage applies; a clipped channel is at 1 before the highlight reconstruction.
auto CameraValue(std::uint32_t x, std::uint32_t y, int color) -> double {
  return static_cast<double>(RawValue(x, y, color)) / kWhite;
}

auto BuiltInBayerInput() -> PreparedRawInput {
  RawCfaPattern pattern;
  pattern.kind = RawCfaKind::Bayer2x2;

  HostImagePlane plane;
  plane.extent       = Extent2D{kSize, kSize};
  plane.stride_bytes = kSize * static_cast<std::uint32_t>(sizeof(std::uint16_t));
  plane.format       = HostPixelFormat::U16Cfa;
  auto storage       = std::shared_ptr<std::byte>(new std::byte[plane.ByteCount()],
                                                  [](std::byte* bytes) { delete[] bytes; });
  auto* samples      = reinterpret_cast<std::uint16_t*>(storage.get());
  for (std::uint32_t y = 0; y < kSize; ++y) {
    for (std::uint32_t x = 0; x < kSize; ++x) {
      const int color = RgbColorAt(pattern, static_cast<int>(y), static_cast<int>(x));
      samples[y * kSize + x] = RawValue(x, y, color);
    }
  }
  plane.bytes = std::const_pointer_cast<const std::byte>(storage);

  RawLinearizationParams linearization;
  for (int c = 0; c < 4; ++c) {
    linearization.black_level[c] = 0.0F;
    linearization.white_level[c] = kWhite;
  }
  linearization.cam_mul[0]       = kCamMul[0];
  linearization.cam_mul[1]       = kCamMul[1];
  linearization.cam_mul[2]       = kCamMul[2];
  linearization.cam_mul[3]       = kCamMul[1];
  linearization.apply_as_shot_wb = 1;

  RawSensorGeometry sensor;
  sensor.raw_width  = static_cast<std::int32_t>(kSize);
  sensor.raw_height = static_cast<std::int32_t>(kSize);
  sensor.width      = sensor.raw_width;
  sensor.height     = sensor.raw_height;
  return RawInputLoader::FromUnpackedCfa(std::move(plane), pattern, linearization, sensor,
                                         DecodeRes::FULL);
}

auto CheckDocument() -> PipelineDocument {
  auto document                  = CreateDefaultPipelineDocument();
  auto payload                   = document.Develop()->Params().Params();
  payload.demosaic_method        = "lmmse";
  payload.highlights_reconstruct = true;
  document.Develop()->Params().ReplaceParams(std::move(payload));
  return document;
}

auto WrongImageFaultRequested() -> bool {
  return qEnvironmentVariable("ALCEDO_VULKAN_START_CHECK_TEST_FAULT") ==
         QLatin1String("wrong_image");
}

struct AreaMeans {
  std::array<double, 3> measured{};
  std::array<double, 3> expected{};
};

/// The Develop output: RGBA32F rows of @ref width texels. The Bayer demosaic gives up a border of
/// @ref offset texels on each side, so texel (x, y) is the image position (x + offset, y + offset).
struct DevelopOutput {
  std::vector<float> values;
  std::uint32_t      width  = 0;
  std::uint32_t      offset = 0;
};

/// The mean of each channel of @p output and of the camera values in the image rows [@p y0, @p y1)
/// and the image columns [kMargin, kSize - kMargin).
auto MeansOf(const DevelopOutput& output, std::uint32_t y0, std::uint32_t y1) -> AreaMeans {
  AreaMeans   means;
  std::size_t count = 0;
  for (std::uint32_t y = y0; y < y1; ++y) {
    for (std::uint32_t x = kMargin; x < kSize - kMargin; ++x) {
      const std::size_t i =
          ((static_cast<std::size_t>(y - output.offset) * output.width) + (x - output.offset)) * 4;
      const auto& values = output.values;
      for (int c = 0; c < 3; ++c) {
        means.measured[c] += values[i + c];
        means.expected[c] += CameraValue(x, y, c);
      }
      ++count;
    }
  }
  for (int c = 0; c < 3; ++c) {
    means.measured[c] /= static_cast<double>(count);
    means.expected[c] /= static_cast<double>(count);
  }
  return means;
}

void AppendMeans(std::ostringstream& text, const char* name, const AreaMeans& means) {
  text << name << "_mean=" << means.measured[0] << ',' << means.measured[1] << ','
       << means.measured[2] << " expected=" << means.expected[0] << ',' << means.expected[1]
       << ',' << means.expected[2];
}

}  // namespace

auto RunVulkanDevelopCheck() -> std::string {
  const PreparedRawInput input    = BuiltInBayerInput();
  const PipelineDocument document = CheckDocument();
  const ExecutionPlan    plan =
      GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});

  DevelopOutput output;
  {
    VulkanRenderDevice device;
    device.BeginRender();
    ExecuteVulkanDevelop(device, plan, input, document);
    device.EndRender();
    device.WaitIdle();
    auto* lease = device.Workspace().Images().Find(plan.sensor_linear_output);
    if (lease == nullptr || lease->Empty()) {
      throw std::runtime_error("The Develop of the start check image has no output");
    }
    const auto&         texture = lease->Texture();
    const std::uint32_t width   = texture.Width();
    // The demosaic border is the same on each side and smaller than the margin of the test.
    if (width != texture.Height() || width > kSize || (kSize - width) % 2 != 0 ||
        (kSize - width) / 2 > kMargin) {
      throw std::runtime_error("The Develop output of the start check image is " +
                               std::to_string(width) + " x " + std::to_string(texture.Height()) +
                               " for the 256 x 256 input");
    }
    output.width  = width;
    output.offset = (kSize - width) / 2;
    output.values.resize(static_cast<std::size_t>(width) * width * 4);
    device.Workspace().Device().DownloadTexture2D(
        texture, std::as_writable_bytes(std::span<float>(output.values)), device.CommandContext());
  }
  if (WrongImageFaultRequested()) {
    for (float& value : output.values) {
      value *= 0.5F;
    }
  }

  for (std::size_t i = 0; i < output.values.size(); ++i) {
    if (!std::isfinite(output.values[i])) {
      const std::size_t texel = i / 4;
      throw std::runtime_error("The Develop output of the start check image has a value that is "
                               "not finite at x=" +
                               std::to_string(texel % output.width) + " y=" +
                               std::to_string(texel / output.width));
    }
  }

  const AreaMeans    ramp = MeansOf(output, kMargin, kRampRows - kMargin);
  const AreaMeans    band = MeansOf(output, kRampRows + kMargin, kSize - kMargin);
  std::ostringstream text;
  AppendMeans(text, "ramp", ramp);
  text << ' ';
  AppendMeans(text, "band", band);
  for (int c = 0; c < 3; ++c) {
    const bool ramp_ok =
        std::abs(ramp.measured[c] - ramp.expected[c]) <= kRampTolerance * ramp.expected[c];
    const bool band_ok = band.measured[c] >= band.expected[c] / kBandFactor &&
                         band.measured[c] <= band.expected[c] * kBandFactor;
    if (!ramp_ok || !band_ok) {
      throw std::runtime_error("The Develop output of the start check image has a wrong mean: " +
                               text.str());
    }
  }
  return text.str();
}

}  // namespace alcedo::gpu_check
