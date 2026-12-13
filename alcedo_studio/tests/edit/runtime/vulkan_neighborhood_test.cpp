//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The neighborhood kernels on the Vulkan backend (#1036, phase VK9): Sharpen (#1492), Clarity
// (#1493), and Halation through the shared NeighborExecutor with VulkanNeighborOps, against a host
// evaluation of the neighborhood equations. The mix and the mask, the source and destination kinds,
// the steady state, the failures before a command, and measurements of Sharpen and Clarity.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "color/color_encoding_math.h"
#include "edit/geometry/render_geometry_resolver.hpp"
#include "edit/geometry/source_geometry.hpp"
#include "edit/operators/models/clarity_model.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/operators/models/sharpen_model.hpp"
#include "edit/runtime/adjustment_runtime.hpp"
#include "edit/runtime/clarity_pyramid_plan.hpp"
#include "edit/runtime/neighbor_executor.hpp"
#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/vulkan/vulkan_neighbor_dispatch.hpp"
#include "vulkan/vulkan_primary_grade_neighbor_kernels.hpp"
#include "vulkan_pass_test_support.hpp"
#include "vulkan_workspace_test_support.hpp"

namespace alcedo {
namespace {

using namespace vulkan_pass_test;

/// The largest relative difference of a value against the host evaluation.
constexpr double        kNeighborTolerance = 1.0e-5;
/// Sharpen against its host evaluation: the GPU evaluates log2, exp2, and exp in float.
constexpr Tolerance     kSharpenTolerance  = {2.0e-4, 2.0e-4, 0, 2.0e-5};
/// Clarity against its host evaluation: float pyramids and a float sum over the reference values.
constexpr Tolerance     kClarityTolerance  = {5.0e-4, 5.0e-4, 0, 5.0e-5};

constexpr std::uint32_t kWidth             = 203;
constexpr std::uint32_t kHeight            = 157;

auto                    Hash(std::uint32_t x, std::uint32_t y, std::uint32_t seed) -> float {
  std::uint32_t h = x * 374761393U + y * 668265263U + seed * 2246822519U;
  h               = (h ^ (h >> 13U)) * 1274126177U;
  h ^= h >> 16U;
  return static_cast<float>(h & 0xffffU) / 65535.0F;
}

/// Display-referred or ACEScc-like values from 0.01 to 0.99: a ramp along x, channel variations
/// along y, a bright square with hard edges, a bright column, and texel noise. The alpha differs
/// between texels, so the kernels must keep it.
auto MakePlane(std::uint32_t width, std::uint32_t height, std::uint32_t seed)
    -> std::vector<float> {
  std::vector<float> pixels(static_cast<std::size_t>(width) * height * 4);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const float base = 0.15F + 0.6F * static_cast<float>(x) / static_cast<float>(width - 1);
      float       r    = base * (1.0F + 0.2F * std::sin(0.31F * static_cast<float>(y)));
      float       g    = base;
      float       b =
          base *
          (1.0F + 0.2F * std::cos(0.23F * static_cast<float>(x) + 0.1F * static_cast<float>(y)));
      if (x >= width / 3 && x < 2 * width / 3 && y >= height / 3 && y < 2 * height / 3) {
        r += 0.3F;
        g += 0.25F;
        b += 0.2F;
      }
      if (x == width / 5) {
        r = g = b = 0.95F;
      }
      const float noise = (Hash(x, y, seed) - 0.5F) * 0.06F;
      const auto  index = (static_cast<std::size_t>(y) * width + x) * 4;
      pixels[index + 0] = std::clamp(r + noise, 0.01F, 0.99F);
      pixels[index + 1] = std::clamp(g + noise * 0.7F, 0.01F, 0.99F);
      pixels[index + 2] = std::clamp(b - noise * 0.5F, 0.01F, 0.99F);
      pixels[index + 3] = 0.25F + 0.25F * static_cast<float>((x + y) % 4);
    }
  }
  return pixels;
}

/// An R8 mask with a ramp along x and a step along y: coverage 0, partial, and 1.
auto MakeMask(std::uint32_t width, std::uint32_t height) -> std::vector<std::uint8_t> {
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(width) * height);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const auto ramp = static_cast<std::uint32_t>(255U * x / (width - 1));
      bytes[static_cast<std::size_t>(y) * width + x] =
          static_cast<std::uint8_t>(y < height / 4 ? 0U : (y >= 3 * height / 4 ? 255U : ramp));
    }
  }
  return bytes;
}

auto MakeGeometry(std::uint32_t width, std::uint32_t height) -> ResolvedRenderGeometry {
  return ResolveRenderGeometry(MakeSourceGeometry({width, height}, {width, height}), {}, {}, {},
                               {});
}

auto SharpenParams(float amount, float radius, float threshold, std::uint32_t width,
                   std::uint32_t height) -> GradeNeighborParams {
  SharpenModel sharpen;
  sharpen.SetAmount(amount);
  sharpen.SetRadius(radius);
  sharpen.SetThreshold(threshold);
  return MakeGradeNeighborParams(sharpen, AdjustmentBehavior::Sharpen, MakeGeometry(width, height));
}

auto GradeSharpenParams(float amount, float radius, float threshold, float detail,
                        float edge_masking, std::uint32_t width, std::uint32_t height)
    -> GradeNeighborParams {
  GradeSharpenModel sharpen;
  sharpen.ApplyUpdate(SharpenUpdate{amount, radius, threshold, detail, edge_masking});
  return MakeGradeNeighborParams(sharpen, AdjustmentBehavior::Sharpen, MakeGeometry(width, height));
}

/// DRT/Post Clarity: the display-encoded signal.
auto ClarityParams(float value, std::uint32_t width, std::uint32_t height,
                   float scale           = kClarityDefaultScale,
                   float edge_protection = kClarityDefaultEdgeProtection) -> GradeNeighborParams {
  ClarityModel clarity;
  clarity.SetValue(value);
  clarity.SetScale(scale);
  clarity.SetEdgeProtection(edge_protection);
  return MakeGradeNeighborParams(clarity, AdjustmentBehavior::Clarity, MakeGeometry(width, height));
}

/// Grade Clarity: the scene signal of ACEScc codes.
auto GradeClarityParams(float value, float scale, float midtone_emphasis, float edge_protection,
                        std::uint32_t width, std::uint32_t height) -> GradeNeighborParams {
  GradeClarityModel clarity;
  clarity.ApplyUpdate(ClarityUpdate{value, scale, midtone_emphasis, edge_protection});
  return MakeGradeNeighborParams(clarity, AdjustmentBehavior::Clarity, MakeGeometry(width, height));
}

auto HalationParams(float value, std::uint32_t width, std::uint32_t height) -> GradeNeighborParams {
  HalationModel halation;
  halation.SetValue(value);
  return MakeGradeNeighborParams(halation, AdjustmentBehavior::Halation,
                                 MakeGeometry(width, height));
}

// ------------------------------------------------------------------------------------------------
// Host evaluation of the neighborhood kernels (double precision).

struct HostResult {
  std::vector<float> pixels;
};

constexpr std::uint32_t kHalation = 15;

auto                    HostHalationRadius(float sigma) -> int {
  if (!(sigma > 0.0F)) {
    return 0;
  }
  return std::clamp(static_cast<int>(std::ceil(sigma * 3.0F)), 1,
                                       static_cast<int>(kGradeNeighborMaxTapCount) - 1);
}

/// The Halation window of @p sigma: the weights 1, e^(-1/sigma), ... times the normalization.
auto HostHalationWeights(float sigma) -> std::vector<double> {
  const int           radius = HostHalationRadius(sigma);
  std::vector<double> weights(static_cast<std::size_t>(radius) + 1);
  double              sum = 1.0;
  weights[0]              = 1.0;
  for (int tap = 1; tap <= radius; ++tap) {
    weights[tap] = std::exp(-static_cast<double>(tap) / std::max(sigma, 1.0e-6F));
    sum += 2.0 * weights[tap];
  }
  for (auto& weight : weights) {
    weight /= std::max(sum, 1.0e-6);
  }
  return weights;
}

// ------------------------------------------------------------------------------------------------
// Host evaluation of Sharpen (#1492), in the steps of sharpen.slang.

constexpr double kAp1Luminance[3] = {0.272229, 0.674082, 0.053689};
constexpr double kRec709Luma[3]   = {0.2126, 0.7152, 0.0722};

auto             HostDetailSignal(const float* rgb, std::uint32_t signal) -> double {
  if (signal == static_cast<std::uint32_t>(DetailSignal::SceneAcescc)) {
    double y = 0.0;
    for (int c = 0; c < 3; ++c) {
      y += kAp1Luminance[c] * CeAcesccDecode(rgb[c]);
    }
    return std::log2(std::max(y, std::exp2(-16.0)) / 0.18);
  }
  return kRec709Luma[0] * rgb[0] + kRec709Luma[1] * rgb[1] + kRec709Luma[2] * rgb[2];
}

auto HostSmoothStep(double edge0, double edge1, double value) -> double {
  const double t = std::clamp((value - edge0) / std::max(edge1 - edge0, 1.0e-12), 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

/// The binary16 rounding of sharpen.slang (HalfBits, HalfValue) for the stored extrema.
auto HostHalfRound(float value) -> float {
  std::uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  const std::uint32_t sign     = (bits >> 16U) & 0x8000U;
  const int           exponent = static_cast<int>((bits >> 23U) & 0xffU) - 112;
  std::uint32_t       half     = sign;
  if (exponent >= 31) {
    half = sign | 0x7bffU;
  } else if (exponent > 0) {
    half = sign | ((static_cast<std::uint32_t>(exponent) << 10U) +
                   (((bits & 0x7fffffU) + 0x1000U) >> 13U));
  }
  const std::uint32_t half_exponent = (half >> 10U) & 0x1fU;
  std::uint32_t       out           = (half & 0x8000U) << 16U;
  if (half_exponent != 0U) {
    out |= ((half_exponent + 112U) << 23U) | ((half & 0x3ffU) << 13U);
  }
  float result = 0.0F;
  std::memcpy(&result, &out, sizeof(result));
  return result;
}

/// The change of the signal at texel @p index on the source, as a luminance ratio of linear AP1
/// (@p scene) or an equal change of the channels, then the (masked) mix, into @p result.
void HostCompose(const std::vector<float>& source, const std::vector<float>& original,
                 const std::vector<std::uint8_t>* mask, float mix, bool scene, std::size_t index,
                 double change, HostResult& result) {
  const float* src         = &source[index * 4];
  double       adjusted[4] = {src[0], src[1], src[2], src[3]};
  if (change != 0.0) {
    if (scene) {
      double linear[3];
      double y_lum = 0.0;
      for (int c = 0; c < 3; ++c) {
        linear[c] = CeAcesccDecode(src[c]);
        y_lum += kAp1Luminance[c] * linear[c];
      }
      if (y_lum > 0.0) {
        const double ratio = std::exp2(std::clamp(change, -4.0, 4.0));
        for (int c = 0; c < 3; ++c) {
          adjusted[c] = CeAcesccEncode(static_cast<float>(linear[c] * ratio));
        }
      }
    } else {
      for (int c = 0; c < 3; ++c) {
        adjusted[c] = src[c] + change;
      }
    }
  }
  if (mix != 1.0F || mask != nullptr) {
    double amount = mix;
    if (mask != nullptr) {
      amount *= static_cast<double>((*mask)[index]) / 255.0;
    }
    amount = std::clamp(amount, 0.0, 1.0);
    for (int c = 0; c < 3; ++c) {
      adjusted[c] = original[index * 4 + c] + (adjusted[c] - original[index * 4 + c]) * amount;
    }
    adjusted[3] = original[index * 4 + 3];
  }
  for (int c = 0; c < 4; ++c) {
    result.pixels[index * 4 + c] = static_cast<float>(adjusted[c]);
  }
}

auto HostSharpen(const std::vector<float>& source, const std::vector<float>& original,
                 const std::vector<std::uint8_t>* mask, float mix, const GradeNeighborParams& p,
                 std::uint32_t width, std::uint32_t height) -> HostResult {
  const int  w      = static_cast<int>(width);
  const int  h      = static_cast<int>(height);
  const int  radius = static_cast<int>(p.radius);
  const auto texel  = [&](int x, int y) {
    x = std::clamp(x, 0, w - 1);
    y = std::clamp(y, 0, h - 1);
    return static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x);
  };
  std::vector<double> luma(static_cast<std::size_t>(width) * height);
  for (std::size_t i = 0; i < luma.size(); ++i) {
    luma[i] = HostDetailSignal(&source[i * 4], p.signal);
  }
  const auto gaussian = [](int tap, double sigma) {
    if (!(sigma > 1.0e-4)) {
      return tap == 0 ? 1.0 : 0.0;
    }
    return std::exp(-(static_cast<double>(tap) * tap) / (2.0 * sigma * sigma));
  };
  const double sigma          = p.sigma_x;
  const int    extrema_radius = std::clamp(static_cast<int>(std::ceil(p.sigma_x)), 1, radius);
  struct Row {
    double fine   = 0.0;
    double coarse = 0.0;
    float  low    = 0.0F;
    float  high   = 0.0F;
  };
  std::vector<Row> rows(luma.size());
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      Row    row;
      double norm_fine = 0.0, norm_coarse = 0.0;
      for (int t = -radius; t <= radius; ++t) {
        const double value = luma[texel(x + t, y)];
        row.fine += gaussian(std::abs(t), 0.5 * sigma) * value;
        row.coarse += gaussian(std::abs(t), sigma) * value;
        norm_fine += gaussian(std::abs(t), 0.5 * sigma);
        norm_coarse += gaussian(std::abs(t), sigma);
      }
      row.fine /= norm_fine;
      row.coarse /= norm_coarse;
      double low = luma[texel(x, y)], high = low;
      for (int t = -extrema_radius; t <= extrema_radius; ++t) {
        low  = std::min(low, luma[texel(x + t, y)]);
        high = std::max(high, luma[texel(x + t, y)]);
      }
      row.low           = HostHalfRound(static_cast<float>(low));
      row.high          = HostHalfRound(static_cast<float>(high));
      rows[texel(x, y)] = row;
    }
  }
  std::vector<std::array<double, 2>> smooth(luma.size());
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      double fine = 0.0, coarse = 0.0, norm_fine = 0.0, norm_coarse = 0.0;
      for (int t = -radius; t <= radius; ++t) {
        const auto& row = rows[texel(x, y + t)];
        fine += gaussian(std::abs(t), 0.5 * sigma) * row.fine;
        coarse += gaussian(std::abs(t), sigma) * row.coarse;
        norm_fine += gaussian(std::abs(t), 0.5 * sigma);
        norm_coarse += gaussian(std::abs(t), sigma);
      }
      smooth[texel(x, y)] = {fine / norm_fine, coarse / norm_coarse};
    }
  }
  const bool   scene       = p.signal == static_cast<std::uint32_t>(DetailSignal::SceneAcescc);
  const double unit        = scene ? 1.0 / 6.0 : 1.0;
  const auto   edge_weight = [&](int x, int y) {
    const auto fine_at = [&](int px, int py) { return smooth[texel(px, py)][0]; };
    double     jxx = 0.0, jxy = 0.0, jyy = 0.0;
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dx = -1; dx <= 1; ++dx) {
        // texel() clamps each coordinate, as the apron of the GPU tile does.
        const int    cx = x + dx;
        const double gx = 0.5 * (fine_at(cx + 1, y + dy) - fine_at(cx - 1, y + dy));
        const double gy = 0.5 * (fine_at(cx, y + dy + 1) - fine_at(cx, y + dy - 1));
        jxx += gx * gx;
        jxy += gx * gy;
        jyy += gy * gy;
      }
    }
    const double trace     = jxx + jyy;
    const double spread    = std::sqrt((jxx - jyy) * (jxx - jyy) + 4.0 * jxy * jxy);
    const double coherence = spread * spread / (trace * trace + 1.0e-20);
    const double dominant  = 0.5 * (trace + spread) / 9.0;
    const double contrast = std::sqrt(std::max(dominant, 0.0)) * std::max(0.5 * sigma, 1.0) * unit;
    return coherence * HostSmoothStep(0.004, 0.02, contrast);
  };

  HostResult result;
  result.pixels.resize(source.size());
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const auto   index  = texel(x, y);
      const double l      = luma[index];
      const double fine   = smooth[index][0];
      const double coarse = smooth[index][1];
      const double band   = std::min(1.0, 2.0 * p.detail) * (l - fine) +
                          std::min(1.0, 2.0 - 2.0 * p.detail) * (fine - coarse);
      double weight = 1.0;
      if (p.threshold > 0.0F) {
        weight *= HostSmoothStep(p.threshold, 2.0 * p.threshold, std::abs(band) * unit);
      }
      if (p.edge_masking > 0.0F) {
        weight *= 1.0 + (edge_weight(x, y) - 1.0) * p.edge_masking;
      }
      if (scene) {
        weight *= HostSmoothStep(-12.0, -9.0, l);
      }
      double change = p.amount * band * weight;
      if (p.amount > 0.0F && change != 0.0) {
        double low = l, high = l;
        for (int t = -extrema_radius; t <= extrema_radius; ++t) {
          low  = std::min(low, static_cast<double>(rows[texel(x, y + t)].low));
          high = std::max(high, static_cast<double>(rows[texel(x, y + t)].high));
        }
        const double allowance = 0.25 * (high - low);
        const auto   soft      = [allowance](double excess) {
          return allowance > 0.0 ? allowance * excess / (allowance + excess) : 0.0;
        };
        double target = l + change;
        if (target > high) {
          target = high + soft(target - high);
        } else if (target < low) {
          target = low - soft(low - target);
        }
        change = target - l;
      }
      HostCompose(source, original, mask, mix, scene, index, change, result);
    }
  }
  return result;
}

// ------------------------------------------------------------------------------------------------
// Host evaluation of Clarity (#1493), in the steps of VulkanNeighborOps::ExecuteClarity.

/// One pyramid level; a read outside it takes the nearest edge texel.
struct HostPlane {
  int                 width  = 0;
  int                 height = 0;
  std::vector<double> values;

  HostPlane() = default;
  HostPlane(int w, int h)
      : width(w), height(h), values(static_cast<std::size_t>(w) * static_cast<std::size_t>(h)) {}

  [[nodiscard]] auto At(int x, int y) const -> double {
    x = std::clamp(x, 0, width - 1);
    y = std::clamp(y, 0, height - 1);
    return values[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                  static_cast<std::size_t>(x)];
  }
  auto Ref(int x, int y) -> double& {
    return values[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                  static_cast<std::size_t>(x)];
  }
};

constexpr double kBinomial[5] = {1.0 / 16.0, 4.0 / 16.0, 6.0 / 16.0, 4.0 / 16.0, 1.0 / 16.0};

auto             HostDown(const HostPlane& source) -> HostPlane {
  HostPlane out(std::max(1, (source.width + 1) / 2), std::max(1, (source.height + 1) / 2));
  for (int y = 0; y < out.height; ++y) {
    for (int x = 0; x < out.width; ++x) {
      double sum = 0.0;
      for (int ky = -2; ky <= 2; ++ky) {
        for (int kx = -2; kx <= 2; ++kx) {
          sum += kBinomial[kx + 2] * kBinomial[ky + 2] * source.At(2 * x + kx, 2 * y + ky);
        }
      }
      out.Ref(x, y) = sum;
    }
  }
  return out;
}

/// The expand of @p coarse at (@p x, @p y) of the level below it.
auto HostExpand(const HostPlane& coarse, int x, int y) -> double {
  double sum = 0.0;
  for (int ky = -2; ky <= 2; ++ky) {
    if (((y - ky) & 1) != 0) {
      continue;
    }
    for (int kx = -2; kx <= 2; ++kx) {
      if (((x - kx) & 1) != 0) {
        continue;
      }
      sum += 4.0 * kBinomial[kx + 2] * kBinomial[ky + 2] * coarse.At((x - kx) / 2, (y - ky) / 2);
    }
  }
  return sum;
}

auto HostClarity(const std::vector<float>& source, const std::vector<float>& original,
                 const std::vector<std::uint8_t>* mask, float mix, const GradeNeighborParams& p,
                 std::uint32_t width, std::uint32_t height) -> HostResult {
  const auto plan = MakeClarityPyramidPlan(p);
  const int  band = plan.band_level;
  HostPlane  signal(static_cast<int>(width), static_cast<int>(height));
  for (std::size_t i = 0; i < signal.values.size(); ++i) {
    signal.values[i] = HostDetailSignal(&source[i * 4], p.signal);
  }
  std::vector<HostPlane> guide{signal};
  for (int level = 1; level <= band + 1; ++level) {
    guide.push_back(HostDown(guide.back()));
  }
  std::array<HostPlane, 2> correction       = {HostPlane(guide[band].width, guide[band].height),
                                               HostPlane(guide[band + 1].width, guide[band + 1].height)};
  const double             sigma_r          = plan.sigma_r;
  const double             inv_two_sigma_sq = 0.5 / (sigma_r * sigma_r);
  const double             width_r          = plan.midtone_width;
  const double             inv_two_width_sq = 0.5 / (width_r * width_r);
  const auto remap = [&](double d) {
    if (plan.gain > 0.0F) {
      return plan.gain * d / std::pow(1.0 + 0.5 * d * d * inv_two_sigma_sq, 2);
    }
    return plan.gain * d * std::exp(-d * d * inv_two_sigma_sq);
  };
  for (int sample = 0; sample < plan.sample_count; ++sample) {
    const double           gamma = plan.gamma_first + plan.gamma_step * static_cast<float>(sample);
    std::vector<HostPlane> levels{HostPlane(signal.width, signal.height)};
    for (std::size_t i = 0; i < signal.values.size(); ++i) {
      levels[0].values[i] = remap(signal.values[i] - gamma);
    }
    for (int level = 1; level < plan.level_count; ++level) {
      levels.push_back(HostDown(levels.back()));
    }
    for (int index = 0; index < 2; ++index) {
      const int level = band + index;
      auto&     out   = correction[index];
      for (int y = 0; y < out.height; ++y) {
        for (int x = 0; x < out.width; ++x) {
          const double g      = guide[level].At(x, y);
          const double offset = (g - gamma) / plan.gamma_step;
          double       tent   = std::max(1.0 - std::abs(offset), 0.0);
          if ((sample == 0 && offset <= 0.0) ||
              (sample + 1 == plan.sample_count && offset >= 0.0)) {
            tent = 1.0;
          }
          if (tent <= 0.0) {
            continue;
          }
          const double laplacian = levels[level].At(x, y) - HostExpand(levels[level + 1], x, y);
          const double bell =
              std::exp(-(g - plan.midtone_center) * (g - plan.midtone_center) * inv_two_width_sq);
          double weight = static_cast<double>(plan.level_weights[index]) *
                          (1.0 - plan.midtone_emphasis + plan.midtone_emphasis * bell);
          if (plan.black_fade) {
            weight *= HostSmoothStep(plan.black_fade_low, plan.black_fade_high, g);
          }
          const auto&  plane = guide[level];
          const double dx    = plane.At(x + 3, y) - plane.At(x - 3, y);
          const double dy    = plane.At(x, y + 3) - plane.At(x, y - 3);
          weight *= std::exp(-14.0 * (dx * dx + dy * dy) * inv_two_sigma_sq);
          if (plan.gain > 0.0F) {
            const double dxx = plane.At(x - 3, y) + plane.At(x + 3, y) - 2.0 * g;
            const double dyy = plane.At(x, y - 3) + plane.At(x, y + 3) - 2.0 * g;
            const double relief = dxx * dxx + dyy * dyy + 0.0025 * sigma_r * sigma_r;
            weight *= relief / (relief + dx * dx + dy * dy);
          }
          out.Ref(x, y) += tent * weight * laplacian;
        }
      }
    }
  }
  // The band joins at its level and expands down to level 1, which each pixel expands.
  HostPlane joined = correction[0];
  for (int y = 0; y < joined.height; ++y) {
    for (int x = 0; x < joined.width; ++x) {
      joined.Ref(x, y) += HostExpand(correction[1], x, y);
    }
  }
  for (int level = band - 1; level >= 0; --level) {
    HostPlane finer(guide[level].width, guide[level].height);
    for (int y = 0; y < finer.height; ++y) {
      for (int x = 0; x < finer.width; ++x) {
        finer.Ref(x, y) = HostExpand(joined, x, y);
      }
    }
    joined = std::move(finer);
  }
  HostResult result;
  result.pixels.resize(source.size());
  for (std::size_t index = 0; index < signal.values.size(); ++index) {
    HostCompose(source, original, mask, mix, plan.scene, index, joined.values[index], result);
  }
  return result;
}

auto HostNeighborhood(const std::vector<float>& source, const std::vector<float>& original,
                      const std::vector<std::uint8_t>* mask, float mix,
                      const GradeNeighborParams& p, std::uint32_t width, std::uint32_t height)
    -> HostResult {
  if (p.behavior == static_cast<std::uint32_t>(AdjustmentBehavior::Sharpen)) {
    return HostSharpen(source, original, mask, mix, p, width, height);
  }
  if (p.behavior == static_cast<std::uint32_t>(AdjustmentBehavior::Clarity)) {
    return HostClarity(source, original, mask, mix, p, width, height);
  }
  const auto at = [&](int x, int y) {
    x = std::clamp(x, 0, static_cast<int>(width) - 1);
    y = std::clamp(y, 0, static_cast<int>(height) - 1);
    return (static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)) * 4;
  };
  EXPECT_EQ(p.behavior, kHalation);
  // Horizontal pass.
  std::vector<double> horizontal(source.size());
  const auto          weights_x = HostHalationWeights(p.sigma_x);
  for (int y = 0; y < static_cast<int>(height); ++y) {
    for (int x = 0; x < static_cast<int>(width); ++x) {
      const auto out = at(x, y);
      for (int c = 0; c < 4; ++c) {
        double sum = source[at(x, y) + c] * weights_x[0];
        for (int tap = 1; tap < static_cast<int>(weights_x.size()); ++tap) {
          sum += (static_cast<double>(source[at(x + tap, y) + c]) + source[at(x - tap, y) + c]) *
                 weights_x[tap];
        }
        horizontal[out + c] = sum;
      }
    }
  }
  // Vertical pass, the adjustment, and the mix.
  HostResult result;
  result.pixels.resize(source.size());
  const auto weights_y = HostHalationWeights(p.sigma_y);
  const bool apply_mix = mix != 1.0F || mask != nullptr;
  for (int y = 0; y < static_cast<int>(height); ++y) {
    for (int x = 0; x < static_cast<int>(width); ++x) {
      const auto index = at(x, y);
      double     blur[3]{};
      for (int c = 0; c < 3; ++c) {
        blur[c] = horizontal[index + c] * weights_y[0];
        for (int tap = 1; tap < static_cast<int>(weights_y.size()); ++tap) {
          blur[c] +=
              (horizontal[at(x, y - tap) + c] + horizontal[at(x, y + tap) + c]) * weights_y[tap];
        }
      }
      const double src[3] = {source[index], source[index + 1], source[index + 2]};
      double       adjusted[3]{src[0], src[1], src[2]};
      for (int c = 0; c < 3; ++c) {
        adjusted[c] = src[c] + std::max(blur[c] - src[c], 0.0) * p.amount * p.redshift[c];
      }
      double alpha = source[index + 3];
      if (apply_mix) {
        double amount = mix;
        if (mask != nullptr) {
          amount *= static_cast<double>((*mask)[index / 4]) / 255.0;
        }
        amount = std::clamp(amount, 0.0, 1.0);
        for (int c = 0; c < 3; ++c) {
          adjusted[c] = original[index + c] + (adjusted[c] - original[index + c]) * amount;
        }
        alpha = original[index + 3];
      }
      for (int c = 0; c < 3; ++c) {
        result.pixels[index + c] = static_cast<float>(adjusted[c]);
      }
      result.pixels[index + 3] = static_cast<float>(alpha);
    }
  }
  return result;
}

// ------------------------------------------------------------------------------------------------
// Vulkan runs.

enum class SourceKind { CachedImage, WorkBuffer };
enum class DestinationKind { WorkBuffer, SameAsSource, Image };

/// One neighborhood run: the input, the optional mix source and mask, and the scene kinds.
struct NeighborRun {
  const std::vector<float>*        source      = nullptr;
  const std::vector<float>*        original    = nullptr;  ///< null: the source is the mix source
  const std::vector<std::uint8_t>* mask        = nullptr;
  float                            mix         = 1.0F;
  SourceKind                       source_kind = SourceKind::WorkBuffer;
  DestinationKind                  destination_kind = DestinationKind::WorkBuffer;
};

const GraphValueId kSourceId{NodeId{"test.neighborhood.source"}, PortId{"image"}};
const GraphValueId kOriginalId{NodeId{"test.neighborhood.original"}, PortId{"image"}};
const GraphValueId kMaskId{NodeId{"test.neighborhood.mask"}, PortId{"mask"}};
const GraphValueId kDisplayId{NodeId{"test.neighborhood.drt"}, PortId{"display"}};

void UploadImage(VulkanRenderDevice& device, const GraphValueId& id,
                 std::span<const std::byte> bytes, std::uint32_t width, std::uint32_t height,
                 TextureFormat format) {
  auto& lease = device.Workspace().AcquireImageForWrite(id, {width, height, format});
  device.Workspace().Device().UploadTexture2D(lease.Texture(), bytes, device.CommandContext());
}

/// Uploads the images of @p run into @p device; returns the source, destination, and mix source.
auto PrepareScenes(VulkanRenderDevice& device, const NeighborRun& run, std::uint32_t width,
                   std::uint32_t height) -> std::array<FrameSceneBinding, 3> {
  auto& workspace = device.Workspace();
  workspace.EnsureSceneWorkImages({width, height});
  const auto        source_bytes = std::as_bytes(std::span<const float>(*run.source));
  FrameSceneBinding source;
  if (run.source_kind == SourceKind::CachedImage) {
    UploadImage(device, kSourceId, source_bytes, width, height, TextureFormat::Rgba32f);
    source = FrameSceneBinding::CachedImage(kSourceId);
  } else {
    auto& member = workspace.SceneWork().Member(SceneWorkMember::Member0);
    workspace.Device().UploadBufferRange(member.Storage(), 0, source_bytes,
                                         device.CommandContext());
    source = FrameSceneBinding::WorkImage(SceneWorkMember::Member0);
  }
  FrameSceneBinding destination;
  switch (run.destination_kind) {
    case DestinationKind::WorkBuffer:
      destination = FrameSceneBinding::WorkImage(source.IsWorkImage() ? SceneWorkMember::Member1
                                                                      : SceneWorkMember::Member0);
      break;
    case DestinationKind::SameAsSource:
      destination = source;
      break;
    case DestinationKind::Image:
      (void)workspace.AcquireImageForWrite(kDisplayId, {width, height, TextureFormat::Rgba32f});
      destination = FrameSceneBinding::DisplayImage(kDisplayId);
      break;
  }
  FrameSceneBinding original = source;
  if (run.original != nullptr) {
    UploadImage(device, kOriginalId, std::as_bytes(std::span<const float>(*run.original)), width,
                height, TextureFormat::Rgba32f);
    original = FrameSceneBinding::CachedImage(kOriginalId);
  }
  if (run.mask != nullptr) {
    UploadImage(device, kMaskId, std::as_bytes(std::span<const std::uint8_t>(*run.mask)), width,
                height, TextureFormat::R8);
  }
  return {source, destination, original};
}

auto MakeWork(const GradeNeighborParams& params) -> NeighborWork {
  NeighborWork work;
  work.params        = params;
  work.owner         = NodeId{"test.neighborhood"};
  work.command_index = 0;
  return work;
}

/// The neighborhood of @p params on @p device: the shared NeighborExecutor with VulkanNeighborOps.
auto RunNeighborhood(VulkanRenderDevice& device, const GradeNeighborParams& params,
                     const NeighborRun& run, std::uint32_t width, std::uint32_t height)
    -> std::vector<float> {
  device.BeginRender();
  std::array<FrameSceneBinding, 3> scenes{};
  try {
    scenes                           = PrepareScenes(device, run, width, height);
    const auto& [src, dst, original] = scenes;
    const GraphValueId* mask_id      = run.mask != nullptr ? &kMaskId : nullptr;
    NeighborExecutor<VulkanNeighborOps>::Execute(device, src, dst, original, VulkanLutBinding{},
                                                 MakeWork(params), run.mix, mask_id, width,
                                                 height);
    device.EndRender();
    device.WaitIdle();
  } catch (...) {
    device.CancelRender();
    throw;
  }
  auto pixels = DownloadScene(device, scenes[1]);
  device.PublishResults();
  return pixels;
}

/// Runs @p params on Vulkan and expects the result equal to the host evaluation.
void ExpectNeighborhoodEqualsTheHost(const std::string& label, const GradeNeighborParams& params,
                                     const NeighborRun& run, std::uint32_t width,
                                     std::uint32_t height) {
  VulkanRenderDevice device;
  auto               vulkan = RunNeighborhood(device, params, run, width, height);
  auto host = HostNeighborhood(*run.source, run.original != nullptr ? *run.original : *run.source,
                               run.mask, run.mix, params, width, height);
  // Sharpen and Clarity take logarithms, powers, and exponentials of float values on the GPU.
  const auto behavior = static_cast<AdjustmentBehavior>(params.behavior);
  ExpectEqualToReference(label, host.pixels, vulkan, width,
                         behavior == AdjustmentBehavior::Sharpen   ? kSharpenTolerance
                         : behavior == AdjustmentBehavior::Clarity ? kClarityTolerance
                                                                   : Uniform(kNeighborTolerance),
                         "host");
  // The adjustment changed the image: the case tests the kernel, not a copy.
  double change = 0.0;
  for (std::size_t i = 0; i < vulkan.size(); ++i) {
    change = std::max(change, std::abs(static_cast<double>(vulkan[i]) - (*run.source)[i]));
  }
  EXPECT_GT(change, 1.0e-3) << label << ": the output equals the source";
}

class VulkanNeighborhoodTest : public vulkan_workspace_test::VulkanWorkspaceFixture {};

TEST_F(VulkanNeighborhoodTest, SharpenEqualsTheHostEvaluation) {
  const auto  source = MakePlane(kWidth, kHeight, 1);
  NeighborRun run;
  run.source = &source;
  // The DRT/Post finish: display-encoded values.
  ExpectNeighborhoodEqualsTheHost("sharpen 100, radius 1",
                                  SharpenParams(100.0F, 1.0F, 0.0F, kWidth, kHeight), run,
                                  kWidth, kHeight);
  ExpectNeighborhoodEqualsTheHost("sharpen 60, radius 3, threshold 0.02",
                                  SharpenParams(60.0F, 3.0F, 0.02F, kWidth, kHeight), run,
                                  kWidth, kHeight);
  // A Color Grade: the same values as ACEScc codes.
  ExpectNeighborhoodEqualsTheHost(
      "grade sharpen 70, radius 2, detail 85, edge masking 60",
      GradeSharpenParams(70.0F, 2.0F, 0.0F, 85.0F, 60.0F, kWidth, kHeight), run, kWidth, kHeight);
  ExpectNeighborhoodEqualsTheHost(
      "grade sharpen -60, radius 4, detail 20",
      GradeSharpenParams(-60.0F, 4.0F, 0.0F, 20.0F, 0.0F, kWidth, kHeight), run, kWidth, kHeight);
  // Radius 20: a support of 60 pixels, above the 15 taps of the separable kernels.
  const auto wide = GradeSharpenParams(100.0F, 20.0F, 0.05F, 50.0F, 0.0F, kWidth, kHeight);
  EXPECT_EQ(wide.radius, 60U);
  ExpectNeighborhoodEqualsTheHost("grade sharpen 100, radius 20, threshold 0.05", wide, run, kWidth,
                                  kHeight);
  // Radius 64: the largest support, above the size of the image.
  const auto largest = GradeSharpenParams(50.0F, 64.0F, 0.0F, 50.0F, 0.0F, kWidth, kHeight);
  EXPECT_EQ(largest.radius, 192U);
  EXPECT_EQ(NeighborhoodSupportRadius(largest), 192U + kSharpenApron);
  ExpectNeighborhoodEqualsTheHost("grade sharpen 50, radius 64", largest, run, kWidth, kHeight);
}

TEST_F(VulkanNeighborhoodTest, ClarityEqualsTheHostEvaluation) {
  const auto  source = MakePlane(kWidth, kHeight, 2);
  NeighborRun run;
  run.source          = &source;
  // The DRT/Post finish: display-encoded values. The default Scale 8 is the band of level 1.
  const auto positive = ClarityParams(80.0F, kWidth, kHeight);
  const auto plan     = MakeClarityPyramidPlan(positive);
  EXPECT_EQ(plan.band_level, 1);
  EXPECT_EQ(positive.radius, 32U);
  EXPECT_EQ(NeighborhoodGridAlignment(positive), 8U);
  ExpectNeighborhoodEqualsTheHost("clarity +80", positive, run, kWidth, kHeight);
  ExpectNeighborhoodEqualsTheHost("clarity -60", ClarityParams(-60.0F, kWidth, kHeight), run,
                                  kWidth, kHeight);
  // A Color Grade: the same values as ACEScc codes, with the band at level 0 (scale 1, below the
  // range of the model, set on the parameters) and at level 1, and without midtone emphasis.
  auto finest    = GradeClarityParams(70.0F, 4.0F, 100.0F, 75.0F, kWidth, kHeight);
  finest.sigma_x = 1.0F;
  ASSERT_EQ(MakeClarityPyramidPlan(finest).band_level, 0);
  ExpectNeighborhoodEqualsTheHost("grade clarity +70, band 0", finest, run, kWidth, kHeight);
  ExpectNeighborhoodEqualsTheHost("grade clarity -100, scale 4, uniform weight",
                                  GradeClarityParams(-100.0F, 4.0F, 0.0F, 40.0F, kWidth, kHeight),
                                  run, kWidth, kHeight);
  // Within about half a stop of middle gray one of the seven passes reaches a texel; the others are
  // skipped and add nothing, as in the host evaluation of every reference value. Scale 8 is band 1.
  std::vector<float> narrow(static_cast<std::size_t>(kWidth) * kHeight * 4);
  for (std::uint32_t y = 0; y < kHeight; ++y) {
    for (std::uint32_t x = 0; x < kWidth; ++x) {
      // ACEScc of 0.18 is 0.4136; one stop is 1 / 17.52.
      const float code = 0.4136F + 0.02F * std::sin(0.4F * static_cast<float>(x)) +
                         0.012F * std::cos(0.27F * static_cast<float>(y));
      const auto index  = (static_cast<std::size_t>(y) * kWidth + x) * 4;
      narrow[index]     = code;
      narrow[index + 1] = code + 0.004F;
      narrow[index + 2] = code - 0.006F;
      narrow[index + 3] = 1.0F;
    }
  }
  run.source             = &narrow;
  const auto narrow_plan = GradeClarityParams(100.0F, 8.0F, 100.0F, 75.0F, kWidth, kHeight);
  EXPECT_EQ(MakeClarityPyramidPlan(narrow_plan).band_level, 1);
  EXPECT_EQ(MakeClarityPyramidPlan(narrow_plan).sample_count, 28);
  ExpectNeighborhoodEqualsTheHost("grade clarity +100, band 1, narrow range", narrow_plan, run,
                                  kWidth, kHeight);
  // A longer period exercises reconstruction from band 3.
  for (std::size_t i = 0; i < narrow.size(); i += 4) {
    const auto  x     = (i / 4) % kWidth;
    const float value = 0.4136F + 0.015F * std::cos(0.15F * static_cast<float>(x));
    std::fill_n(narrow.data() + i, 3, value);
  }
  ExpectNeighborhoodEqualsTheHost("grade clarity +70, broad texture",
                                  GradeClarityParams(70.0F, 36.0F, 50.0F, 75.0F, kWidth, kHeight),
                                  run, kWidth, kHeight);
  // The upper levels of the band are a few texels of a small image.
  constexpr std::uint32_t kSmallWidth  = 37;
  constexpr std::uint32_t kSmallHeight = 29;
  // Keep the small field near middle gray. A ten-stop ramp across 37 pixels is
  // entirely protected at 100, so it cannot exercise the reconstruction.
  auto                    small_source = MakePlane(kSmallWidth, kSmallHeight, 3);
  const auto broad = GradeClarityParams(100.0F, 12.0F, 50.0F, 100.0F, kSmallWidth, kSmallHeight);
  run.source       = &small_source;
  VulkanRenderDevice device;
  const auto protected_ramp = RunNeighborhood(device, broad, run, kSmallWidth, kSmallHeight);
  ASSERT_EQ(protected_ramp.size(), small_source.size());
  for (std::size_t i = 0; i < small_source.size(); ++i) {
    EXPECT_NEAR(protected_ramp[i], small_source[i], 0.001F);
  }
  for (auto& code : small_source) {
    code = 0.40F + 0.04F * code;
  }
  EXPECT_EQ(MakeClarityPyramidPlan(broad).band_level, 1);
  ExpectNeighborhoodEqualsTheHost("grade clarity +100, scale 12 on 37 x 29", broad, run,
                                  kSmallWidth, kSmallHeight);
}

TEST_F(VulkanNeighborhoodTest, HalationEqualsTheHostEvaluation) {
  const auto  source = MakePlane(kWidth, kHeight, 4);
  NeighborRun run;
  run.source          = &source;
  const auto halation = HalationParams(1.0F, kWidth, kHeight);
  EXPECT_FLOAT_EQ(halation.sigma_x, 7.0F);
  ExpectNeighborhoodEqualsTheHost("halation 1.0", halation, run, kWidth, kHeight);
  // Different windows on the two axes, and the largest window (radius 63) of the workgroup tile.
  auto anisotropic    = halation;
  anisotropic.sigma_x = 9.0F;
  anisotropic.sigma_y = 2.5F;
  ExpectNeighborhoodEqualsTheHost("halation, sigma 9 x 2.5", anisotropic, run, kWidth, kHeight);
  auto widest    = halation;
  widest.sigma_x = 25.0F;
  widest.sigma_y = 25.0F;
  EXPECT_EQ(NeighborhoodVerticalRadius(widest), vulkan::primary_grade_neighbor_kernels::kMaxRadius);
  ExpectNeighborhoodEqualsTheHost("halation, sigma 25 (radius 63)", widest, run, kWidth,
                                  kHeight);
}

TEST_F(VulkanNeighborhoodTest, MixAndMaskEqualTheHostEvaluation) {
  const auto  source   = MakePlane(kWidth, kHeight, 5);
  const auto  original = MakePlane(kWidth, kHeight, 6);
  const auto  mask     = MakeMask(kWidth, kHeight);
  NeighborRun run;
  run.source   = &source;
  run.original = &original;
  run.mix      = 0.6F;
  ExpectNeighborhoodEqualsTheHost(
      "sharpen, mix 0.6", SharpenParams(100.0F, 2.0F, 0.0F, kWidth, kHeight), run, kWidth, kHeight);
  run.mix  = 0.8F;
  run.mask = &mask;
  ExpectNeighborhoodEqualsTheHost("clarity, mix 0.8 with a mask",
                                  ClarityParams(70.0F, kWidth, kHeight), run, kWidth, kHeight);
  run.mix = 1.0F;
  ExpectNeighborhoodEqualsTheHost("halation, mix 1 with a mask",
                                  HalationParams(0.8F, kWidth, kHeight), run, kWidth, kHeight);
}

TEST_F(VulkanNeighborhoodTest, EachSourceAndDestinationKindGivesTheSameResult) {
  const auto  source = MakePlane(kWidth, kHeight, 7);
  const auto  params = HalationParams(1.0F, kWidth, kHeight);
  NeighborRun run;
  run.source = &source;
  VulkanRenderDevice device;
  const auto         expected = RunNeighborhood(device, params, run, kWidth, kHeight);
  struct Kinds {
    const char*     name;
    SourceKind      source;
    DestinationKind destination;
  };
  const std::vector<Kinds> kinds = {
      {"cached image to a work buffer", SourceKind::CachedImage, DestinationKind::WorkBuffer},
      {"work buffer to itself", SourceKind::WorkBuffer, DestinationKind::SameAsSource},
      {"work buffer to an image", SourceKind::WorkBuffer, DestinationKind::Image},
      {"cached image to an image", SourceKind::CachedImage, DestinationKind::Image},
  };
  for (const auto& kind : kinds) {
    run.source_kind      = kind.source;
    run.destination_kind = kind.destination;
    const auto actual    = RunNeighborhood(device, params, run, kWidth, kHeight);
    ASSERT_EQ(actual.size(), expected.size()) << kind.name;
    std::size_t differing = 0;
    for (std::size_t i = 0; i < actual.size(); ++i) {
      differing += actual[i] != expected[i] ? 1U : 0U;
    }
    EXPECT_EQ(differing, 0U) << kind.name;
  }
}

TEST_F(VulkanNeighborhoodTest, StableNeighborhoodCreatesNoResourceAndRecordsWithoutASubmission) {
  const auto  source = MakePlane(kWidth, kHeight, 8);
  const auto  params = SharpenParams(80.0F, 2.0F, 0.0F, kWidth, kHeight);
  NeighborRun run;
  run.source = &source;
  VulkanRenderDevice device;
  (void)RunNeighborhood(device, params, run, kWidth, kHeight);

  auto& backend = device.Workspace().Device();
  device.BeginRender();
  const auto scenes = PrepareScenes(device, run, kWidth, kHeight);
  backend.ResetCounters();
  NeighborExecutor<VulkanNeighborOps>::Execute(device, scenes[0], scenes[1], scenes[2],
                                               VulkanLutBinding{}, MakeWork(params), 1.0F, nullptr,
                                               kWidth, kHeight);
  EXPECT_EQ(backend.BufferCreateCount(), 0U);
  EXPECT_EQ(backend.TextureCreateCount(), 0U);
  // The only upload is the parameter record of the work.
  EXPECT_EQ(backend.HostToDeviceCopyCount(), 1U);
  EXPECT_EQ(backend.SubmitCount(), 0U);
  EXPECT_EQ(backend.WaitCount(), 0U);
  device.EndRender();
  device.WaitIdle();
  EXPECT_EQ(backend.SubmitCount(), 1U);
  device.PublishResults();
}

TEST_F(VulkanNeighborhoodTest, InvalidRequestsFailBeforeACommand) {
  const auto  source = MakePlane(kWidth, kHeight, 9);
  NeighborRun run;
  run.source = &source;
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  device.BeginRender();
  const auto scenes  = PrepareScenes(device, run, kWidth, kHeight);
  auto       scratch = VulkanNeighborOps::AcquireHorizontalScratch(device, kWidth, kHeight);
  backend.ResetCounters();

  const auto expect_invalid = [&](const GradeNeighborParams& params, const char* label) {
    EXPECT_THROW(VulkanNeighborOps::DispatchHorizontal(device, scenes[0], scratch, MakeWork(params),
                                                       kWidth, kHeight),
                 std::invalid_argument)
        << label;
    EXPECT_THROW(VulkanNeighborOps::DispatchVerticalApply(
                     device, scenes[0], scratch, scenes[1], scenes[2], VulkanLutBinding{},
                     MakeWork(params), 1.0F, nullptr, kWidth, kHeight),
                 std::invalid_argument)
        << label;
  };
  FilmGrainModel grain;
  grain.SetValue(0.5F);
  expect_invalid(
      MakeGradeNeighborParams(grain, AdjustmentBehavior::FilmGrain, MakeGeometry(kWidth, kHeight)),
      "film grain");
  auto point     = HalationParams(0.5F, kWidth, kHeight);
  point.behavior = static_cast<std::uint32_t>(AdjustmentBehavior::Exposure);
  expect_invalid(point, "exposure");
  expect_invalid(ClarityParams(50.0F, kWidth, kHeight), "clarity");
  EXPECT_EQ(backend.HostToDeviceCopyCount(), 0U);

  const auto params    = HalationParams(0.5F, kWidth, kHeight);
  // The vertical pass of a work without its horizontal pass.
  auto       orphan    = MakeWork(params);
  orphan.command_index = 7;
  EXPECT_THROW(VulkanNeighborOps::DispatchVerticalApply(device, scenes[0], scratch, scenes[1],
                                                        scenes[2], VulkanLutBinding{}, orphan, 1.0F,
                                                        nullptr, kWidth, kHeight),
               std::runtime_error);
  // A scratch image of another size.
  auto narrow = VulkanNeighborOps::AcquireHorizontalScratch(device, kWidth / 2, kHeight);
  EXPECT_THROW(VulkanNeighborOps::DispatchHorizontal(device, scenes[0], narrow, MakeWork(params),
                                                     kWidth, kHeight),
               std::runtime_error);
  // A neighborhood size that differs from the scene images.
  EXPECT_THROW(VulkanNeighborOps::DispatchHorizontal(device, scenes[0], scratch, MakeWork(params),
                                                     kWidth - 1, kHeight),
               std::runtime_error);
  EXPECT_EQ(backend.HostToDeviceCopyCount(), 0U);
  // A mask that the workspace does not have, after the horizontal pass of the work.
  VulkanNeighborOps::DispatchHorizontal(device, scenes[0], scratch, MakeWork(params), kWidth,
                                        kHeight);
  try {
    VulkanNeighborOps::DispatchVerticalApply(device, scenes[0], scratch, scenes[1], scenes[2],
                                             VulkanLutBinding{}, MakeWork(params), 0.5F, &kMaskId,
                                             kWidth, kHeight);
    ADD_FAILURE() << "a missing mask did not fail";
  } catch (const std::runtime_error& error) {
    EXPECT_NE(std::string(error.what()).find("mask output is missing"), std::string::npos)
        << error.what();
  }
  device.CancelRender();
}

TEST_F(VulkanNeighborhoodTest, ExecuteSharpenRejectsInvalidParametersBeforeACommand) {
  const auto  source = MakePlane(kWidth, kHeight, 10);
  NeighborRun run;
  run.source = &source;
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  device.BeginRender();
  const auto scenes = PrepareScenes(device, run, kWidth, kHeight);
  backend.ResetCounters();
  const auto expect_invalid = [&](const GradeNeighborParams& params, const char* label) {
    EXPECT_THROW(
        VulkanNeighborOps::ExecuteSharpen(device, scenes[0], scenes[1], scenes[2], MakeWork(params),
                                          1.0F, nullptr, kWidth, kHeight),
        std::invalid_argument)
        << label;
  };
  expect_invalid(ClarityParams(50.0F, kWidth, kHeight), "clarity");
  auto wide   = GradeSharpenParams(50.0F, 2.0F, 0.0F, 50.0F, 0.0F, kWidth, kHeight);
  wide.radius = kSharpenMaxSupport + 1U;
  expect_invalid(wide, "a support above the tile");
  auto flat    = GradeSharpenParams(50.0F, 2.0F, 0.0F, 50.0F, 0.0F, kWidth, kHeight);
  flat.sigma_x = 0.0F;
  expect_invalid(flat, "sigma 0");
  EXPECT_EQ(backend.HostToDeviceCopyCount(), 0U);
  // The separable kernels no longer take Sharpen.
  auto scratch = VulkanNeighborOps::AcquireHorizontalScratch(device, kWidth, kHeight);
  EXPECT_THROW(VulkanNeighborOps::DispatchHorizontal(
                   device, scenes[0], scratch,
                   MakeWork(SharpenParams(50.0F, 1.0F, 0.0F, kWidth, kHeight)), kWidth, kHeight),
               std::invalid_argument);
  device.CancelRender();
}

// ------------------------------------------------------------------------------------------------
// Measurements of Sharpen (#1492, plan node_detail_and_inspection_plan.md section 3): edge slope,
// overshoot, flat-area noise, and color drift, each on its own synthetic Grade input.

/// Linear AP1 from @p linear_of(x, y), as the ACEScc codes of a Grade input, alpha 1.
template <class LinearOf>
auto MakeSceneImage(std::uint32_t width, std::uint32_t height, LinearOf&& linear_of)
    -> std::vector<float> {
  std::vector<float> pixels(static_cast<std::size_t>(width) * height * 4);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const std::array<double, 3> linear = linear_of(x, y);
      const auto                  index  = (static_cast<std::size_t>(y) * width + x) * 4;
      for (std::size_t c = 0; c < 3; ++c) {
        pixels[index + c] = CeAcesccEncode(static_cast<float>(linear[c]));
      }
      pixels[index + 3] = 1.0F;
    }
  }
  return pixels;
}

/// Neutral linear AP1 of @p stops from 0.18.
auto Gray(double stops) -> std::array<double, 3> {
  const double value = 0.18 * std::exp2(stops);
  return {value, value, value};
}

/// The linear AP1 of the texel (@p x, @p y).
auto LinearAt(const std::vector<float>& image, std::uint32_t width, std::uint32_t x,
              std::uint32_t y) -> std::array<double, 3> {
  const auto index = (static_cast<std::size_t>(y) * width + x) * 4;
  return {CeAcesccDecode(image[index]), CeAcesccDecode(image[index + 1]),
          CeAcesccDecode(image[index + 2])};
}

/// The luminance of the texel (@p x, @p y) in stops from 0.18.
auto StopsAt(const std::vector<float>& image, std::uint32_t width, std::uint32_t x, std::uint32_t y)
    -> double {
  const auto linear = LinearAt(image, width, x, y);
  double     y_lum  = 0.0;
  for (std::size_t c = 0; c < 3; ++c) {
    y_lum += kAp1Luminance[c] * linear[c];
  }
  return std::log2(y_lum / 0.18);
}

auto RowStops(const std::vector<float>& image, std::uint32_t width, std::uint32_t y)
    -> std::vector<double> {
  std::vector<double> row(width);
  for (std::uint32_t x = 0; x < width; ++x) {
    row[x] = StopsAt(image, width, x, y);
  }
  return row;
}

/// The standard deviation of the luminance in stops of the texels [x0, x1) x [y0, y1).
auto PatchDeviation(const std::vector<float>& image, std::uint32_t width, std::uint32_t x0,
                    std::uint32_t x1, std::uint32_t y0, std::uint32_t y1) -> double {
  double sum = 0.0, squares = 0.0;
  double count = 0.0;
  for (std::uint32_t y = y0; y < y1; ++y) {
    for (std::uint32_t x = x0; x < x1; ++x) {
      const double value = StopsAt(image, width, x, y);
      sum += value;
      squares += value * value;
      count += 1.0;
    }
  }
  const double mean = sum / count;
  return std::sqrt(std::max(squares / count - mean * mean, 0.0));
}

/// The largest rise of @p row between neighbors in [x0, x1).
auto LargestRise(const std::vector<double>& row, std::size_t x0, std::size_t x1) -> double {
  double rise = 0.0;
  for (std::size_t x = x0; x + 1 < x1; ++x) {
    rise = std::max(rise, row[x + 1] - row[x]);
  }
  return rise;
}

/// The overshoot of @p row beyond the plateaus @p low and @p high, the larger side.
auto Overshoot(const std::vector<double>& row, double low, double high) -> double {
  double overshoot = 0.0;
  for (const double value : row) {
    overshoot = std::max({overshoot, value - high, low - value});
  }
  return overshoot;
}

auto Erf01(double x) -> double { return 0.5 * (1.0 + std::erf(x)); }

auto RunSceneNeighborhood(const std::vector<float>& source, const GradeNeighborParams& params,
                          std::uint32_t width, std::uint32_t height) -> std::vector<float> {
  NeighborRun run;
  run.source = &source;
  VulkanRenderDevice device;
  return RunNeighborhood(device, params, run, width, height);
}

// At the edge slope of Grade Sharpen, an unsharp mask of the same radius on the same luminance
// overshoots more: the limit at the local extrema keeps the rims small.
TEST_F(VulkanNeighborhoodTest, SharpenSteepensASoftStepWithLessOvershootThanAnUnsharpMask) {
  constexpr std::uint32_t kW       = 128;
  constexpr std::uint32_t kH       = 16;
  const auto              stops_at = [](std::uint32_t x) {
    return -1.0 + 2.0 * Erf01((static_cast<double>(x) + 0.5 - 64.0) / 2.5);
  };
  const auto source =
      MakeSceneImage(kW, kH, [&](std::uint32_t x, std::uint32_t) { return Gray(stops_at(x)); });
  const auto          params       = GradeSharpenParams(100.0F, 2.0F, 0.0F, 50.0F, 0.0F, kW, kH);
  const auto          output       = RunSceneNeighborhood(source, params, kW, kH);
  const auto          input_row    = RowStops(source, kW, kH / 2);
  const auto          output_row   = RowStops(output, kW, kH / 2);
  const auto          input_slope  = LargestRise(input_row, 40, 88);
  const auto          output_slope = LargestRise(output_row, 40, 88);
  const auto          overshoot    = Overshoot(output_row, -1.0, 1.0);

  // The unsharp mask L + k (L - G(2)) on the host, with k raised until it reaches the slope.
  std::vector<double> blurred(kW);
  for (std::uint32_t x = 0; x < kW; ++x) {
    double sum = 0.0, norm = 0.0;
    for (int t = -6; t <= 6; ++t) {
      const double weight = std::exp(-(t * t) / 8.0);
      sum += weight * input_row[std::clamp(static_cast<int>(x) + t, 0, static_cast<int>(kW) - 1)];
      norm += weight;
    }
    blurred[x] = sum / norm;
  }
  std::vector<double> unsharp(kW);
  double              k = 0.0;
  for (; k < 8.0; k += 0.01) {
    for (std::uint32_t x = 0; x < kW; ++x) {
      unsharp[x] = input_row[x] + k * (input_row[x] - blurred[x]);
    }
    if (LargestRise(unsharp, 40, 88) >= output_slope) {
      break;
    }
  }
  const auto unsharp_overshoot = Overshoot(unsharp, -1.0, 1.0);
  std::printf(
      "soft step: slope %.4f -> %.4f stops/px; overshoot %.4f stops; unsharp mask k %.2f "
      "overshoot %.4f stops\n",
      input_slope, output_slope, overshoot, k, unsharp_overshoot);
  EXPECT_GT(output_slope, 1.15 * input_slope);
  EXPECT_LT(overshoot, 0.5 * unsharp_overshoot);
  // The rim stays inside a quarter of the step.
  EXPECT_LT(overshoot, 0.25 * 2.0);
}

// Negative Grade Sharpen removes texture and keeps every edge rising where it rose.
TEST_F(VulkanNeighborhoodTest, NegativeSharpenSmoothsTextureWithoutReversingAnEdge) {
  constexpr std::uint32_t kW     = 128;
  constexpr std::uint32_t kH     = 64;
  const auto              source = MakeSceneImage(kW, kH, [](std::uint32_t x, std::uint32_t y) {
    const double texture = 0.2 * (Hash(x, y, 21) - 0.5);
    const double step = x < 96 ? 0.0 : 2.0 * Erf01((static_cast<double>(x) + 0.5 - 104.0));
    return Gray(texture + (x < 96 ? 0.0 : step));
  });
  const auto              params = GradeSharpenParams(-100.0F, 2.0F, 0.0F, 50.0F, 0.0F, kW, kH);
  const auto              output = RunSceneNeighborhood(source, params, kW, kH);
  const auto              before = PatchDeviation(source, kW, 8, 72, 8, 56);
  const auto              after  = PatchDeviation(output, kW, 8, 72, 8, 56);
  std::printf("negative sharpen: flat texture %.4f -> %.4f stops\n", before, after);
  EXPECT_LT(after, 0.6 * before);
  for (std::uint32_t y = 8; y < 56; ++y) {
    const auto input_row  = RowStops(source, kW, y);
    const auto output_row = RowStops(output, kW, y);
    // The step from 100 to 108 rises by far more than the texture: it must keep rising overall,
    // and no texel pair that rose by more than the texture may fall.
    EXPECT_GT(output_row[110] - output_row[98], 1.0) << "row " << y;
    for (std::uint32_t x = 100; x < 108; ++x) {
      if (input_row[x + 1] - input_row[x] > 0.2) {
        EXPECT_GT(output_row[x + 1] - output_row[x], 0.0) << x << "," << y;
      }
    }
  }
}

// Edge masking amplifies the noise of a flat area less and keeps most of the edge slope.
TEST_F(VulkanNeighborhoodTest, EdgeMaskingAmplifiesLessFlatNoiseAndKeepsTheEdge) {
  constexpr std::uint32_t kW     = 128;
  constexpr std::uint32_t kH     = 64;
  const auto              source = MakeSceneImage(kW, kH, [](std::uint32_t x, std::uint32_t y) {
    const double noise = 0.1 * (Hash(x, y, 31) - 0.5);
    return Gray(noise - 1.0 + 2.0 * Erf01((static_cast<double>(x) + 0.5 - 96.0) / 1.5));
  });
  const auto              plain  = RunSceneNeighborhood(
      source, GradeSharpenParams(100.0F, 1.5F, 0.0F, 50.0F, 0.0F, kW, kH), kW, kH);
  const auto masked = RunSceneNeighborhood(
      source, GradeSharpenParams(100.0F, 1.5F, 0.0F, 50.0F, 100.0F, kW, kH), kW, kH);
  const auto noise_in     = PatchDeviation(source, kW, 8, 64, 8, 56);
  const auto noise_plain  = PatchDeviation(plain, kW, 8, 64, 8, 56);
  const auto noise_masked = PatchDeviation(masked, kW, 8, 64, 8, 56);
  double     slope_plain = 0.0, slope_masked = 0.0, slope_in = 0.0;
  for (std::uint32_t y = 8; y < 56; ++y) {
    slope_in += LargestRise(RowStops(source, kW, y), 88, 104) / 48.0;
    slope_plain += LargestRise(RowStops(plain, kW, y), 88, 104) / 48.0;
    slope_masked += LargestRise(RowStops(masked, kW, y), 88, 104) / 48.0;
  }
  std::printf(
      "edge masking: flat noise %.4f -> %.4f (off), %.4f (on); edge slope %.4f -> %.4f "
      "(off), %.4f (on)\n",
      noise_in, noise_plain, noise_masked, slope_in, slope_plain, slope_masked);
  EXPECT_GT(noise_plain, 1.2 * noise_in);
  EXPECT_LT(noise_masked - noise_in, 0.5 * (noise_plain - noise_in));
  EXPECT_GT(slope_masked - slope_in, 0.6 * (slope_plain - slope_in));
}

// Grade Sharpen scales linear AP1 by one luminance ratio: neutrals stay neutral and a saturated
// boundary keeps its chromaticity.
TEST_F(VulkanNeighborhoodTest, GradeSharpenKeepsNeutralsAndTheChromaticityOfSaturatedEdges) {
  constexpr std::uint32_t kW     = 96;
  constexpr std::uint32_t kH     = 48;
  const auto              source = MakeSceneImage(kW, kH, [](std::uint32_t x, std::uint32_t y) {
    const double blend = Erf01((static_cast<double>(x) + 0.5 - 48.0) / 1.2);
    if (y < kH / 2) {
      // Red to green, both far from neutral.
      return std::array<double, 3>{0.40 * (1.0 - blend) + 0.03 * blend,
                                   0.05 * (1.0 - blend) + 0.30 * blend,
                                   0.02 * (1.0 - blend) + 0.05 * blend};
    }
    return Gray(-2.0 + 3.0 * blend + 0.1 * (Hash(x, y, 41) - 0.5));
  });
  const auto              output = RunSceneNeighborhood(
      source, GradeSharpenParams(100.0F, 2.0F, 0.0F, 70.0F, 0.0F, kW, kH), kW, kH);
  double chroma_drift = 0.0, neutral_spread = 0.0, change = 0.0;
  for (std::uint32_t y = 0; y < kH; ++y) {
    for (std::uint32_t x = 0; x < kW; ++x) {
      const auto in  = LinearAt(source, kW, x, y);
      const auto out = LinearAt(output, kW, x, y);
      change         = std::max(change, std::abs(out[1] / in[1] - 1.0));
      for (std::size_t c = 0; c < 3; ++c) {
        chroma_drift = std::max(chroma_drift, std::abs(out[c] / out[1] - in[c] / in[1]) /
                                                  std::max(in[c] / in[1], 1.0e-3));
      }
      if (y >= kH / 2) {
        const auto index = (static_cast<std::size_t>(y) * kW + x) * 4;
        neutral_spread   = std::max(
            {neutral_spread, static_cast<double>(std::abs(output[index] - output[index + 1])),
               static_cast<double>(std::abs(output[index + 2] - output[index + 1]))});
      }
    }
  }
  std::printf(
      "color: largest luminance change %.4f, chromaticity drift %.3g, neutral spread %.3g\n",
      change, chroma_drift, neutral_spread);
  EXPECT_GT(change, 0.05);
  EXPECT_LT(chroma_drift, 1.0e-4);
  EXPECT_EQ(neutral_spread, 0.0);
}

// The Gaussian support follows the radius past the former limit of 15 taps: a radius of 20 raises
// texture with a period of 80 pixels, which a radius of 4 hardly reaches.
TEST_F(VulkanNeighborhoodTest, LargeRadiusRaisesBroadTexture) {
  constexpr std::uint32_t kW        = 256;
  constexpr std::uint32_t kH        = 32;
  const auto              source    = MakeSceneImage(kW, kH, [](std::uint32_t x, std::uint32_t) {
    return Gray(0.5 * std::sin(6.283185307 * (static_cast<double>(x) + 0.5) / 80.0));
  });
  const auto              amplitude = [&](const std::vector<float>& image) {
    const auto row         = RowStops(image, kW, kH / 2);
    // The middle periods, away from the extended borders.
    const auto [low, high] = std::minmax_element(row.begin() + 80, row.begin() + 176);
    return 0.5 * (*high - *low);
  };
  const auto narrow = RunSceneNeighborhood(
      source, GradeSharpenParams(100.0F, 4.0F, 0.0F, 50.0F, 0.0F, kW, kH), kW, kH);
  const auto wide = RunSceneNeighborhood(
      source, GradeSharpenParams(100.0F, 20.0F, 0.0F, 50.0F, 0.0F, kW, kH), kW, kH);
  std::printf("broad texture: amplitude %.4f, radius 4 %.4f, radius 20 %.4f stops\n",
              amplitude(source), amplitude(narrow), amplitude(wide));
  EXPECT_GT(amplitude(wide), 1.08 * amplitude(source));
  EXPECT_GT(amplitude(wide) - amplitude(source), 3.0 * (amplitude(narrow) - amplitude(source)));
}

// Near black the change fades: dark noise is amplified far less than the same noise at middle
// grey, and a threshold leaves weak detail alone.
TEST_F(VulkanNeighborhoodTest, DarkNoiseAndWeakDetailBelowTheThresholdStayNearlyUnchanged) {
  constexpr std::uint32_t kW       = 64;
  constexpr std::uint32_t kH       = 64;
  const auto              noise_at = [](double base) {
    return [base](std::uint32_t x, std::uint32_t y) {
      return Gray(base + 0.3 * (Hash(x, y, 51) - 0.5));
    };
  };
  const auto mid      = MakeSceneImage(kW, kH, noise_at(0.0));
  const auto dark     = MakeSceneImage(kW, kH, noise_at(-11.5));
  const auto params   = GradeSharpenParams(100.0F, 1.0F, 0.0F, 50.0F, 0.0F, kW, kH);
  const auto gain_mid =
      PatchDeviation(RunSceneNeighborhood(mid, params, kW, kH), kW, 4, 60, 4, 60) /
      PatchDeviation(mid, kW, 4, 60, 4, 60);
  const auto gain_dark =
      PatchDeviation(RunSceneNeighborhood(dark, params, kW, kH), kW, 4, 60, 4, 60) /
      PatchDeviation(dark, kW, 4, 60, 4, 60);
  // A threshold of 0.1 (0.6 stops) above noise of +-0.15 stops.
  const auto thresholded =
      PatchDeviation(RunSceneNeighborhood(
                         mid, GradeSharpenParams(100.0F, 1.0F, 0.1F, 50.0F, 0.0F, kW, kH), kW, kH),
                     kW, 4, 60, 4, 60) /
      PatchDeviation(mid, kW, 4, 60, 4, 60);
  std::printf("noise gain: middle grey %.4f, -11.5 stops %.4f, threshold 0.1 %.4f\n", gain_mid,
              gain_dark, thresholded);
  EXPECT_GT(gain_mid, 1.2);
  EXPECT_LT(gain_dark - 1.0, 0.2 * (gain_mid - 1.0));
  EXPECT_LT(thresholded - 1.0, 0.05 * (gain_mid - 1.0));
}

// ------------------------------------------------------------------------------------------------
// Measurements of Clarity (#1493, plan node_detail_and_inspection_plan.md section 4): mid-scale
// contrast, fine noise, rims at strong boundaries, and color drift, against an unsharp mask of the
// old Clarity at matched mid-scale contrast.

TEST_F(VulkanNeighborhoodTest, ExecuteClarityRejectsInvalidParametersBeforeACommand) {
  const auto  source = MakePlane(kWidth, kHeight, 11);
  NeighborRun run;
  run.source = &source;
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  device.BeginRender();
  const auto scenes = PrepareScenes(device, run, kWidth, kHeight);
  backend.ResetCounters();
  const auto execute = [&](const GradeNeighborParams& params, std::uint32_t width) {
    VulkanNeighborOps::ExecuteClarity(device, scenes[0], scenes[1], scenes[2], MakeWork(params),
                                      1.0F, nullptr, width, kHeight);
  };
  EXPECT_THROW(execute(SharpenParams(50.0F, 1.0F, 0.0F, kWidth, kHeight), kWidth),
               std::invalid_argument);
  auto flat    = GradeClarityParams(50.0F, 15.0F, 100.0F, 75.0F, kWidth, kHeight);
  flat.sigma_x = 0.0F;
  EXPECT_THROW(execute(flat, kWidth), std::invalid_argument);
  auto infinite    = flat;
  infinite.sigma_x = std::numeric_limits<float>::infinity();
  EXPECT_THROW(execute(infinite, kWidth), std::invalid_argument);
  // An image size that differs from the scene images.
  EXPECT_THROW(
      execute(GradeClarityParams(50.0F, 15.0F, 100.0F, 75.0F, kWidth, kHeight), kWidth - 1),
      std::runtime_error);
  EXPECT_EQ(backend.HostToDeviceCopyCount(), 0U);
  device.CancelRender();
}

/// The amplitude in stops of the sine of @p period pixels in the texels [x0, x0 + n period) of
/// @p row, by projection.
auto SineAmplitude(const std::vector<double>& row, std::size_t x0, std::size_t periods,
                   double period) -> double {
  const auto count = static_cast<std::size_t>(std::lround(period * static_cast<double>(periods)));
  double     mean  = 0.0;
  for (std::size_t x = x0; x < x0 + count; ++x) {
    mean += row[x] / static_cast<double>(count);
  }
  double sine = 0.0, cosine = 0.0;
  for (std::size_t x = x0; x < x0 + count; ++x) {
    const double phase = 6.283185307179586 * (static_cast<double>(x) + 0.5) / period;
    sine += (row[x] - mean) * std::sin(phase);
    cosine += (row[x] - mean) * std::cos(phase);
  }
  return 2.0 / static_cast<double>(count) * std::sqrt(sine * sine + cosine * cosine);
}

/// The standard deviation in [x0, x1) x [y0, y1) of the luminance minus its 3 x 3 mean: the noise
/// of single texels.
auto FineDeviation(const std::vector<float>& image, std::uint32_t width, std::uint32_t x0,
                   std::uint32_t x1, std::uint32_t y0, std::uint32_t y1) -> double {
  double sum = 0.0, squares = 0.0, count = 0.0;
  for (std::uint32_t y = y0; y < y1; ++y) {
    for (std::uint32_t x = x0; x < x1; ++x) {
      double mean = 0.0;
      for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
          mean += StopsAt(image, width, x + dx, y + dy) / 9.0;
        }
      }
      const double value = StopsAt(image, width, x, y) - mean;
      sum += value;
      squares += value * value;
      count += 1.0;
    }
  }
  const double mean = sum / count;
  return std::sqrt(std::max(squares / count - mean * mean, 0.0));
}

/// The luminance in stops of @p image, as a plane of @p width x @p height.
auto StopsPlane(const std::vector<float>& image, std::uint32_t width, std::uint32_t height)
    -> std::vector<double> {
  std::vector<double> plane(static_cast<std::size_t>(width) * height);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      plane[static_cast<std::size_t>(y) * width + x] = StopsAt(image, width, x, y);
    }
  }
  return plane;
}

/// The old Clarity on the host: L + k (L - G(15) L) on the luminance in stops, a separable Gaussian
/// of sigma 15 with the edge texels extended.
auto HostUnsharpStops(const std::vector<double>& stops, std::uint32_t width, std::uint32_t height,
                      double k) -> std::vector<double> {
  constexpr int       kRadius = 45;
  std::vector<double> weights(kRadius + 1);
  double              norm = 0.0;
  for (int t = 0; t <= kRadius; ++t) {
    weights[t] = std::exp(-(t * t) / (2.0 * 15.0 * 15.0));
    norm += t == 0 ? weights[t] : 2.0 * weights[t];
  }
  const int  w  = static_cast<int>(width);
  const int  h  = static_cast<int>(height);
  const auto at = [&](const std::vector<double>& plane, int x, int y) {
    return plane[static_cast<std::size_t>(std::clamp(y, 0, h - 1)) * width +
                 static_cast<std::size_t>(std::clamp(x, 0, w - 1))];
  };
  std::vector<double> horizontal(stops.size()), out(stops.size());
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      double sum = 0.0;
      for (int t = -kRadius; t <= kRadius; ++t) {
        sum += weights[std::abs(t)] * at(stops, x + t, y);
      }
      horizontal[static_cast<std::size_t>(y) * width + x] = sum / norm;
    }
  }
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      double sum = 0.0;
      for (int t = -kRadius; t <= kRadius; ++t) {
        sum += weights[std::abs(t)] * at(horizontal, x, y + t);
      }
      const auto index = static_cast<std::size_t>(y) * width + x;
      out[index]       = stops[index] + k * (stops[index] - sum / norm);
    }
  }
  return out;
}

// At the mid-scale contrast of Clarity +100, the old unsharp form amplifies the noise of single
// texels more and draws wider and higher rims along a strong boundary.
TEST_F(VulkanNeighborhoodTest, ClarityRaisesMidScaleContrastWithLessFineNoiseAndSmallerRims) {
  constexpr std::uint32_t kW      = 256;
  constexpr std::uint32_t kH      = 64;
  constexpr double        kPeriod = 32.0;
  // Texture: a sine of 32 pixels (+-0.25 stop) and texel noise (+-0.05 stop) at middle gray.
  const auto              texture = MakeSceneImage(kW, kH, [&](std::uint32_t x, std::uint32_t y) {
    return Gray(0.25 * std::sin(6.283185307179586 * (static_cast<double>(x) + 0.5) / kPeriod) +
                             0.1 * (Hash(x, y, 61) - 0.5));
  });
  // A backlit boundary: -2 stops to +2 stops at x = 128.
  const auto              step    = MakeSceneImage(
      kW, kH, [](std::uint32_t x, std::uint32_t) { return Gray(x < kW / 2 ? -2.0 : 2.0); });
  const auto params          = GradeClarityParams(100.0F, 15.0F, 100.0F, 75.0F, kW, kH);
  const auto clarity_texture = RunSceneNeighborhood(texture, params, kW, kH);
  const auto clarity_step    = RunSceneNeighborhood(step, params, kW, kH);

  const auto mid_in          = SineAmplitude(RowStops(texture, kW, kH / 2), 64, 4, kPeriod);
  const auto mid_out         = SineAmplitude(RowStops(clarity_texture, kW, kH / 2), 64, 4, kPeriod);
  const auto fine_in         = FineDeviation(texture, kW, 16, kW - 16, 8, kH - 8);
  const auto fine_out        = FineDeviation(clarity_texture, kW, 16, kW - 16, 8, kH - 8);
  // The rims of a step: the largest overshoot beyond the plateaus, and the texels that move by
  // more than 0.05 stop.
  const auto rims            = [&](const std::vector<double>& row) {
    double      overshoot = 0.0;
    std::size_t wide      = 0;
    for (std::size_t x = 0; x < row.size(); ++x) {
      const double plateau = x < kW / 2 ? -2.0 : 2.0;
      overshoot            = std::max({overshoot, row[x] - 2.0, -2.0 - row[x]});
      wide += std::abs(row[x] - plateau) > 0.05 ? 1U : 0U;
    }
    return std::pair<double, std::size_t>{overshoot, wide};
  };
  const auto [clarity_overshoot, clarity_width] = rims(RowStops(clarity_step, kW, kH / 2));

  // The old Clarity at the same mid-scale gain.
  const auto texture_stops                      = StopsPlane(texture, kW, kH);
  const auto step_stops                         = StopsPlane(step, kW, kH);
  double     k                                  = 0.0;
  for (; k < 4.0; k += 0.01) {
    const auto                unsharp = HostUnsharpStops(texture_stops, kW, kH, k);
    const std::vector<double> row(unsharp.begin() + (kH / 2) * kW,
                                  unsharp.begin() + (kH / 2 + 1) * kW);
    if (SineAmplitude(row, 64, 4, kPeriod) >= mid_out) {
      break;
    }
  }
  const auto unsharp_texture = HostUnsharpStops(texture_stops, kW, kH, k);
  double     fine_unsharp    = 0.0;
  {
    double sum = 0.0, squares = 0.0, count = 0.0;
    for (std::uint32_t y = 8; y < kH - 8; ++y) {
      for (std::uint32_t x = 16; x < kW - 16; ++x) {
        double mean = 0.0;
        for (int dy = -1; dy <= 1; ++dy) {
          for (int dx = -1; dx <= 1; ++dx) {
            mean += unsharp_texture[(y + dy) * kW + x + dx] / 9.0;
          }
        }
        const double value = unsharp_texture[y * kW + x] - mean;
        sum += value;
        squares += value * value;
        count += 1.0;
      }
    }
    fine_unsharp = std::sqrt(std::max(squares / count - (sum / count) * (sum / count), 0.0));
  }
  const auto unsharp_step                       = HostUnsharpStops(step_stops, kW, kH, k);
  const auto [unsharp_overshoot, unsharp_width] = rims(std::vector<double>(
      unsharp_step.begin() + (kH / 2) * kW, unsharp_step.begin() + (kH / 2 + 1) * kW));
  std::printf(
      "clarity: mid-scale amplitude %.4f -> %.4f stops; fine noise %.4f -> %.4f; 4-stop step "
      "overshoot %.4f stops, %zu texels moved\n"
      "unsharp sigma 15 at k %.2f: fine noise %.4f; overshoot %.4f stops, %zu texels moved\n",
      mid_in, mid_out, fine_in, fine_out, clarity_overshoot, clarity_width, k, fine_unsharp,
      unsharp_overshoot, unsharp_width);
  EXPECT_GT(mid_out, 1.3 * mid_in);
  EXPECT_LT(fine_out - fine_in, 0.5 * (fine_unsharp - fine_in));
  EXPECT_LT(clarity_overshoot, 0.25 * unsharp_overshoot);
  EXPECT_LT(clarity_width, unsharp_width / 2);
}

// Measure several texture periods separately from the rims on otherwise flat surfaces.
TEST_F(VulkanNeighborhoodTest, DefaultClarityRaisesTextureAndLimitsModerateEdgeRims) {
  constexpr unsigned kW = 768, kH = 48;
  const auto         params = GradeClarityParams(50.0F, 15.0F, 100.0F, 75.0F, kW, kH);
  for (const unsigned period : {12U, 16U, 24U, 32U, 64U, 96U}) {
    const auto image  = MakeSceneImage(kW, kH, [&](unsigned x, unsigned) {
      return Gray(0.25 * std::sin(6.283185307179586 * (x + 0.5) / period));
    });
    const auto output = RunSceneNeighborhood(image, params, kW, kH);
    ExpectFiniteImage("texture", output, kW, kH);
    const double gain =
        SineAmplitude(RowStops(output, kW, kH / 2), 192, 384 / period, period) / 0.25;
    std::printf("Clarity period %u gain %.4f\n", period, gain);
    if (period <= 32) {
      EXPECT_GT(gain, 1.45) << period;
      if (period == 16 || period == 24) {
        EXPECT_GT(gain, 1.70) << period;
        EXPECT_LT(gain, 2.0) << period;
      }
    } else {
      EXPECT_LT(gain, 1.15) << period;
    }
  }
  for (double step : {0.5, 1.0, 2.0}) {
    for (unsigned edge : {kW / 2, kW / 2 + 3}) {
      const auto image = MakeSceneImage(
          kW, kH, [&](unsigned x, unsigned) { return Gray(x < edge ? -step / 2 : step / 2); });
      const auto output = RunSceneNeighborhood(image, params, kW, kH);
      ExpectFiniteImage("edge", output, kW, kH);
      const auto row = RowStops(output, kW, kH / 2);
      double     rim = 0.0;
      for (unsigned x = 0; x < kW; ++x) {
        rim = std::max(rim, std::abs(row[x] - (x < edge ? -step / 2 : step / 2)));
      }
      std::printf("Clarity step %.1f at %u rim %.4f EV\n", step, edge, rim);
      EXPECT_LT(rim, 0.045) << step;
    }
  }
}

// An oblique display edge crosses both group axes and the partial groups at the borders.
TEST_F(VulkanNeighborhoodTest, PostClarityProtectsAnObliqueEdgeAcrossGroups) {
  constexpr unsigned kW = 259, kH = 193;
  std::vector<float> image(kW * kH * 4, 1.0F);
  for (unsigned y = 0; y < kH; ++y) {
    for (unsigned x = 0; x < kW; ++x) {
      std::fill_n(image.data() + (y * kW + x) * 4, 3, x + y < 217 ? 0.4F : 0.6F);
    }
  }
  // Edge protection 75 keeps a 0.2 step below 0.01 at every group; the default 60 lets it move
  // about 0.012, the same in every group.
  for (float scale : {5.0F, 15.0F}) {
    const auto output =
        RunSceneNeighborhood(image, ClarityParams(50.0F, kW, kH, scale, 75.0F), kW, kH);
    ExpectFiniteImage("display edge", output, kW, kH);
    float rim = 0.0F;
    for (std::size_t i = 0; i < output.size(); ++i) {
      rim = std::max(rim, std::abs(output[i] - image[i]));
    }
    EXPECT_LT(rim, 0.01F) << scale;
  }
}

// Negative Clarity lowers mid-scale relief and keeps a broad gradient and the texel detail.
TEST_F(VulkanNeighborhoodTest, NegativeClaritySoftensMidScaleReliefAndKeepsTheGradient) {
  constexpr std::uint32_t kW      = 256;
  constexpr std::uint32_t kH      = 64;
  constexpr double        kPeriod = 32.0;
  const auto              source  = MakeSceneImage(kW, kH, [&](std::uint32_t x, std::uint32_t y) {
    const double ramp = -1.0 + 2.0 * static_cast<double>(x) / (kW - 1);
    return Gray(ramp +
                              0.25 * std::sin(6.283185307179586 * (static_cast<double>(x) + 0.5) / kPeriod) +
                              0.1 * (Hash(x, y, 71) - 0.5));
  });
  const auto              output =
      RunSceneNeighborhood(source, GradeClarityParams(-100.0F, 15.0F, 0.0F, 75.0F, kW, kH), kW, kH);
  const auto row_in         = RowStops(source, kW, kH / 2);
  const auto row_out        = RowStops(output, kW, kH / 2);
  const auto mid_in         = SineAmplitude(row_in, 64, 4, kPeriod);
  const auto mid_out        = SineAmplitude(row_out, 64, 4, kPeriod);
  const auto fine_in        = FineDeviation(source, kW, 16, kW - 16, 8, kH - 8);
  const auto fine_out       = FineDeviation(output, kW, 16, kW - 16, 8, kH - 8);
  // The gradient: the mean of each 32-texel period, which holds no sine.
  double     gradient_shift = 0.0;
  for (std::size_t x0 = 32; x0 + 32 <= kW - 32; x0 += 32) {
    double in = 0.0, out = 0.0;
    for (std::size_t x = x0; x < x0 + 32; ++x) {
      in += row_in[x] / 32.0;
      out += row_out[x] / 32.0;
    }
    gradient_shift = std::max(gradient_shift, std::abs(out - in));
  }
  std::printf(
      "negative clarity: mid-scale amplitude %.4f -> %.4f stops; fine noise %.4f -> %.4f; "
      "largest shift of the gradient %.4f stops\n",
      mid_in, mid_out, fine_in, fine_out, gradient_shift);
  EXPECT_LT(mid_out, 0.7 * mid_in);
  EXPECT_NEAR(fine_out, fine_in, 0.1 * fine_in);
  EXPECT_LT(gradient_shift, 0.03);
}

// Edge protection keeps a strong boundary: its rims shrink as protection rises, while the
// mid-scale texture keeps most of its gain.
TEST_F(VulkanNeighborhoodTest, EdgeProtectionShrinksTheRimsOfStrongBoundaries) {
  constexpr std::uint32_t kW     = 256;
  constexpr std::uint32_t kH     = 32;
  // A dark branch of 4 texels against a sky 4 stops brighter.
  const auto              branch = MakeSceneImage(kW, kH, [](std::uint32_t x, std::uint32_t) {
    return Gray(x >= 126 && x < 130 ? -1.0 : 3.0);
  });
  const auto              rim    = [&](float protection) {
    const auto output = RunSceneNeighborhood(
        branch, GradeClarityParams(100.0F, 15.0F, 0.0F, protection, kW, kH), kW, kH);
    const auto row  = RowStops(output, kW, kH / 2);
    double     glow = 0.0;
    for (std::size_t x = 0; x < kW; ++x) {
      if (x < 120 || x >= 136) {
        glow = std::max(glow, std::abs(row[x] - 3.0));
      }
    }
    return glow;
  };
  const double none = rim(0.0F);
  const double some = rim(75.0F);
  const double full = rim(100.0F);
  std::printf("edge protection: sky rim beside a 4-stop branch %.4f (0), %.4f (75), %.4f (100)\n",
              none, some, full);
  EXPECT_GT(none, 0.05);
  EXPECT_LT(some, 0.25 * none);
  EXPECT_LE(full, some);
}

// Clarity leaves a constant field as it is, keeps neutrals neutral and the chromaticity of
// saturated colors, keeps alpha, stays finite on HDR highlights and near black, and leaves a pixel
// without positive luminance unchanged.
TEST_F(VulkanNeighborhoodTest, ClarityKeepsConstantFieldsNeutralsChromaticityAndFiniteValues) {
  constexpr std::uint32_t kW     = 96;
  constexpr std::uint32_t kH     = 64;
  const auto              params = GradeClarityParams(100.0F, 8.0F, 0.0F, 50.0F, kW, kH);
  for (const double stops : {-13.0, 0.0, 7.0}) {
    const auto field =
        MakeSceneImage(kW, kH, [&](std::uint32_t, std::uint32_t) { return Gray(stops); });
    const auto output = RunSceneNeighborhood(field, params, kW, kH);
    double     change = 0.0;
    for (std::size_t i = 0; i < field.size(); ++i) {
      change = std::max(change, std::abs(static_cast<double>(output[i]) - field[i]));
    }
    EXPECT_LT(change, 1.0e-5) << "a constant field at " << stops << " stops";
  }

  auto       source = MakeSceneImage(kW, kH, [](std::uint32_t x, std::uint32_t y) {
    const double texture = 0.5 * std::sin(0.4 * x) * std::cos(0.3 * y);
    if (y < kH / 3) {
      // Saturated red and green with texture.
      const double gain = std::exp2(texture);
      return x < kW / 2 ? std::array<double, 3>{0.40 * gain, 0.05 * gain, 0.02 * gain}
                              : std::array<double, 3>{0.03 * gain, 0.30 * gain, 0.05 * gain};
    }
    if (y < 2 * kH / 3) {
      // Neutral HDR highlights of 6 to 12 stops above middle gray, and texture near black.
      return Gray(x < kW / 2 ? 9.0 + 3.0 * texture * 2.0 : -12.5 + texture);
    }
    return Gray(texture);
  });
  // A texel of zero and one of negative linear values, and alpha that differs between texels.
  const auto put    = [&](std::uint32_t x, std::uint32_t y, float code) {
    for (std::uint32_t c = 0; c < 3; ++c) {
      source[(static_cast<std::size_t>(y) * kW + x) * 4 + c] = code;
    }
  };
  put(10, kH - 10, CeAcesccEncode(0.0F));
  put(20, kH - 10, -0.5F);
  for (std::size_t i = 0; i < source.size() / 4; ++i) {
    source[i * 4 + 3] = 0.25F + 0.25F * static_cast<float>(i % 4);
  }
  const auto output = RunSceneNeighborhood(source, params, kW, kH);
  ExpectFiniteImage("clarity", output, kW, kH);
  double chroma_drift = 0.0, neutral_spread = 0.0, change = 0.0;
  for (std::uint32_t y = 0; y < kH; ++y) {
    for (std::uint32_t x = 0; x < kW; ++x) {
      const auto index = (static_cast<std::size_t>(y) * kW + x) * 4;
      EXPECT_EQ(output[index + 3], source[index + 3]);
      if (y < kH / 3) {
        const auto in  = LinearAt(source, kW, x, y);
        const auto out = LinearAt(output, kW, x, y);
        change         = std::max(change, std::abs(out[1] / in[1] - 1.0));
        for (std::size_t c = 0; c < 3; ++c) {
          chroma_drift = std::max(chroma_drift, std::abs(out[c] / out[1] - in[c] / in[1]) /
                                                    std::max(in[c] / in[1], 1.0e-3));
        }
      } else if (!(y == kH - 10 && (x == 10 || x == 20))) {
        neutral_spread = std::max(
            {neutral_spread, static_cast<double>(std::abs(output[index] - output[index + 1])),
             static_cast<double>(std::abs(output[index + 2] - output[index + 1]))});
      }
    }
  }
  for (const std::uint32_t x : {10U, 20U}) {
    const auto index = (static_cast<std::size_t>(kH - 10) * kW + x) * 4;
    for (std::uint32_t c = 0; c < 4; ++c) {
      EXPECT_EQ(output[index + c], source[index + c]) << "texel " << x << " without luminance";
    }
  }
  std::printf(
      "clarity color: largest luminance change %.4f, chromaticity drift %.3g, neutral "
      "spread %.3g\n",
      change, chroma_drift, neutral_spread);
  EXPECT_GT(change, 0.05);
  EXPECT_LT(chroma_drift, 1.0e-4);
  EXPECT_EQ(neutral_spread, 0.0);
}

}  // namespace
}  // namespace alcedo
