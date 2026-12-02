//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The host form of the highlight reconstruction by a local censored Gaussian estimate (#1275):
// the equations of include/decoders/processor/operators/highlight_censored_gaussian.hpp in the
// order of the kernels of highlight_censored_gaussian.slang, for the tests of the GPU forms. The
// values are float with the summation order of the kernels; std::log and std::exp take the place
// of the kernel functions, so a result differs from the kernel by float rounding only.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "decoders/processor/operators/highlight_censored_gaussian.hpp"

namespace alcedo::highlight_censored_gaussian_host {

namespace hcg = highlight_censored_gaussian;

using Rgb     = std::array<float, 3>;
using Moments = std::array<float, hcg::kMomentCount>;

/// The R, G, B values of a crop of a source, row by row (the crop is the whole image here).
struct HostImage {
  std::vector<Rgb>   texels;
  std::uint32_t      width  = 0;
  std::uint32_t      height = 0;

  [[nodiscard]] auto At(std::uint32_t x, std::uint32_t y) const -> const Rgb& {
    return texels[static_cast<std::size_t>(y) * width + x];
  }
};

inline auto SanitizeChannel(float value) -> float {
  return std::isfinite(value) ? std::max(value, 0.0F) : 0.0F;
}

inline auto Sanitize(const Rgb& value) -> Rgb {
  return {SanitizeChannel(value[0]), SanitizeChannel(value[1]), SanitizeChannel(value[2])};
}

inline auto CensorWeight(float value, float clip) -> float {
  const float lo = hcg::kCensorStart * clip;
  const float t  = std::clamp((value - lo) / (clip - lo), 0.0F, 1.0F);
  return t * t * (3.0F - 2.0F * t);
}

inline auto Censored(float value, float clip) -> bool { return value >= hcg::kCensorStart * clip; }

inline auto AnyCensored(const Rgb& value, const Rgb& clip) -> bool {
  return Censored(value[0], clip[0]) || Censored(value[1], clip[1]) || Censored(value[2], clip[2]);
}

/// The pairs of channels of the pair ratios, in the order of the cell values.
inline constexpr std::array<int, 3> kPairFirst  = {0, 0, 1};
inline constexpr std::array<int, 3> kPairSecond = {1, 2, 2};

/// Level 0 of the moment pyramid (`hcg_cell_statistics`).
inline auto CellStatistics(const HostImage& image, const Rgb& clip, const hcg::PyramidLevel& level)
    -> std::vector<Moments> {
  constexpr int        kGuard = static_cast<int>(hcg::kGuardDistance);
  constexpr int        kCell  = static_cast<int>(hcg::kCellSize);
  std::vector<Moments> cells(level.Cells(), Moments{});
  // True when a texel within the guard distance of (x, y) has channel c censored.
  const auto           near_censored = [&](int x, int y, int c) {
    for (int dy = -kGuard; dy <= kGuard; ++dy) {
      for (int dx = -kGuard; dx <= kGuard; ++dx) {
        const int sx = x + dx;
        const int sy = y + dy;
        if (sx < 0 || sy < 0 || sx >= static_cast<int>(image.width) ||
            sy >= static_cast<int>(image.height)) {
          continue;
        }
        if (Censored(SanitizeChannel(image.At(sx, sy)[c]), clip[c])) {
          return true;
        }
      }
    }
    return false;
  };
  for (std::uint32_t cy = 0; cy < level.height; ++cy) {
    for (std::uint32_t cx = 0; cx < level.width; ++cx) {
      Moments& moments = cells[static_cast<std::size_t>(cy) * level.width + cx];
      for (int row = 0; row < kCell; ++row) {
        const int y = static_cast<int>(cy) * kCell + row;
        if (y >= static_cast<int>(image.height)) {
          break;
        }
        for (int column = 0; column < kCell; ++column) {
          const int x = static_cast<int>(cx) * kCell + column;
          if (x >= static_cast<int>(image.width)) {
            break;
          }
          const Rgb           value = Sanitize(image.At(x, y));
          // A channel can add to the statistics when it is above the smallest value and no texel
          // within the guard distance has this channel censored.
          std::array<bool, 3> usable{};
          Rgb                 l{};
          for (int c = 0; c < 3; ++c) {
            usable[c] = value[c] > hcg::kMinValue && !near_censored(x, y, c);
            l[c]      = usable[c] ? std::log(value[c]) : 0.0F;
          }
          if (usable[0] && usable[1] && usable[2]) {
            const float brightness =
                std::max(value[0] / clip[0], std::max(value[1] / clip[1], value[2] / clip[2]));
            const float weight = brightness * brightness;
            const float u      = l[0] - l[1];
            const float v      = l[2] - l[1];
            moments[0] += weight;
            moments[1] += weight * u;
            moments[2] += weight * v;
            moments[3] += weight * u * u;
            moments[4] += weight * v * v;
            moments[5] += weight * u * v;
          }
          for (int pair = 0; pair < 3; ++pair) {
            const int j     = kPairFirst[pair];
            const int k     = kPairSecond[pair];
            const int third = 3 - j - k;
            if (!usable[j] || !usable[k] || !Censored(value[third], clip[third])) {
              continue;
            }
            float weight = std::max(value[j] / clip[j], value[k] / clip[k]) / hcg::kCensorStart;
            for (std::uint32_t i = 0; i < hcg::kPairWeightSquarings; ++i) {
              weight *= weight;
            }
            const std::size_t base = hcg::kPairMomentOffset + 2 * static_cast<std::size_t>(pair);
            moments[base] += weight;
            moments[base + 1] += weight * (l[j] - l[k]);
          }
        }
      }
    }
  }
  return cells;
}

/// The next level of the moment pyramid (`hcg_reduce`).
inline auto Reduce(const std::vector<Moments>& source, const hcg::PyramidLevel& from,
                   const hcg::PyramidLevel& to) -> std::vector<Moments> {
  std::vector<Moments> cells(to.Cells(), Moments{});
  for (std::uint32_t y = 0; y < to.height; ++y) {
    for (std::uint32_t x = 0; x < to.width; ++x) {
      Moments& sums = cells[static_cast<std::size_t>(y) * to.width + x];
      for (std::uint32_t dy = 0; dy < 2; ++dy) {
        const std::uint32_t sy = y * 2 + dy;
        if (sy >= from.height) {
          break;
        }
        for (std::uint32_t dx = 0; dx < 2; ++dx) {
          const std::uint32_t sx = x * 2 + dx;
          if (sx >= from.width) {
            break;
          }
          const Moments& cell = source[static_cast<std::size_t>(sy) * from.width + sx];
          for (std::size_t i = 0; i < sums.size(); ++i) {
            sums[i] += cell[i];
          }
        }
      }
    }
  }
  return cells;
}

/// The bilinear sample of @p cells (a grid of @p width x @p height) at (u, v), clamped to the
/// edge, with each weight times @p scale.
inline auto Bilinear(const std::vector<Moments>& cells, std::uint32_t width, std::uint32_t height,
                     float u, float v, float scale) -> Moments {
  u               = std::clamp(u, 0.0F, static_cast<float>(width - 1));
  v               = std::clamp(v, 0.0F, static_cast<float>(height - 1));
  const auto  x0  = static_cast<std::uint32_t>(u);
  const auto  y0  = static_cast<std::uint32_t>(v);
  const auto  x1  = std::min(x0 + 1, width - 1);
  const auto  y1  = std::min(y0 + 1, height - 1);
  const float fx  = u - static_cast<float>(x0);
  const float fy  = v - static_cast<float>(y0);
  const float w00 = scale * (1.0F - fx) * (1.0F - fy);
  const float w10 = scale * fx * (1.0F - fy);
  const float w01 = scale * (1.0F - fx) * fy;
  const float w11 = scale * fx * fy;
  const auto  at  = [&](std::uint32_t x, std::uint32_t y) -> const Moments& {
    return cells[static_cast<std::size_t>(y) * width + x];
  };
  Moments result{};
  for (std::size_t i = 0; i < result.size(); ++i) {
    result[i] =
        w00 * at(x0, y0)[i] + w10 * at(x1, y0)[i] + w01 * at(x0, y1)[i] + w11 * at(x1, y1)[i];
  }
  return result;
}

/// One level of the combined pyramid (`hcg_combine`); @p coarser is empty for the last level.
inline auto Combine(const std::vector<Moments>& moments, const hcg::PyramidLevel& level,
                    const std::vector<Moments>& coarser, const hcg::PyramidLevel* coarser_level)
    -> std::vector<Moments> {
  std::vector<Moments> cells(level.Cells(), Moments{});
  const auto           binomial = [](int offset) { return offset == 0 ? 0.5F : 0.25F; };
  for (std::uint32_t y = 0; y < level.height; ++y) {
    for (std::uint32_t x = 0; x < level.width; ++x) {
      Moments& sums = cells[static_cast<std::size_t>(y) * level.width + x];
      for (int dy = -1; dy <= 1; ++dy) {
        const int sy = static_cast<int>(y) + dy;
        if (sy < 0 || sy >= static_cast<int>(level.height)) {
          continue;
        }
        for (int dx = -1; dx <= 1; ++dx) {
          const int sx = static_cast<int>(x) + dx;
          if (sx < 0 || sx >= static_cast<int>(level.width)) {
            continue;
          }
          const float    weight = binomial(dx) * binomial(dy);
          const Moments& cell   = moments[static_cast<std::size_t>(sy) * level.width + sx];
          for (std::size_t i = 0; i < sums.size(); ++i) {
            sums[i] += weight * cell[i];
          }
        }
      }
      if (coarser_level != nullptr) {
        const Moments sample =
            Bilinear(coarser, coarser_level->width, coarser_level->height,
                     (static_cast<float>(x) + 0.5F) * 0.5F - 0.5F,
                     (static_cast<float>(y) + 0.5F) * 0.5F - 0.5F, hcg::kHighlightLevelWeight);
        for (std::size_t i = 0; i < sums.size(); ++i) {
          sums[i] += sample[i];
        }
      }
    }
  }
  return cells;
}

/// Combined level 0 of @p image.
inline auto CombinedLevel0(const HostImage& image, const Rgb& clip) -> std::vector<Moments> {
  const auto                        levels = hcg::PyramidLevels(image.width, image.height);
  std::vector<std::vector<Moments>> moments;
  moments.push_back(CellStatistics(image, clip, levels[0]));
  for (std::size_t level = 0; level + 1 < levels.size(); ++level) {
    moments.push_back(Reduce(moments[level], levels[level], levels[level + 1]));
  }
  std::vector<Moments> combined;
  for (std::size_t level = levels.size(); level-- > 0;) {
    const bool has_coarser = level + 1 < levels.size();
    combined               = Combine(moments[level], levels[level], combined,
                       has_coarser ? &levels[level + 1] : nullptr);
  }
  return combined;
}

/// The local statistics of a texel: the Gaussian of the chroma (u = ln R - ln G,
/// v = ln B - ln G) and the mean log ratio of each pair of channels (first less second).
struct LocalGaussian {
  float                mean_u = 0.0F;
  float                mean_v = 0.0F;
  float                var_u  = 0.0F;
  float                var_v  = 0.0F;
  float                cov_uv = 0.0F;
  std::array<float, 3> pair_ratio{};
};

/// The log difference of two channels as a combination of u and v.
struct ChromaVector {
  float u = 0.0F;
  float v = 0.0F;
};

/// ln(channel c) - ln(channel a) in u and v.
inline auto ChannelDifference(int c, int a) -> ChromaVector {
  constexpr std::array<float, 3> kU = {1.0F, 0.0F, 0.0F};
  constexpr std::array<float, 3> kV = {0.0F, 0.0F, 1.0F};
  return {kU[c] - kU[a], kV[c] - kV[a]};
}

inline auto MeanOf(const LocalGaussian& model, ChromaVector p) -> float {
  return p.u * model.mean_u + p.v * model.mean_v;
}

inline auto CovarianceOf(const LocalGaussian& model, ChromaVector p, ChromaVector q) -> float {
  return p.u * q.u * model.var_u + (p.u * q.v + p.v * q.u) * model.cov_uv + p.v * q.v * model.var_v;
}

inline auto GaussianOfMoments(const Moments& moments) -> LocalGaussian {
  LocalGaussian model;
  const float   weight = std::max(moments[0], 0.0F) + hcg::kPriorWeight;
  const float   prior  = hcg::kPriorWeight * hcg::kPriorVariance;
  model.mean_u         = moments[1] / weight;
  model.mean_v         = moments[2] / weight;
  model.var_u = std::max((moments[3] + 2.0F * prior) / weight - model.mean_u * model.mean_u, 0.0F) +
                2.0F * hcg::kVarianceFloor;
  model.var_v = std::max((moments[4] + 2.0F * prior) / weight - model.mean_v * model.mean_v, 0.0F) +
                2.0F * hcg::kVarianceFloor;
  const float limit = 0.999F * std::sqrt(model.var_u * model.var_v);
  model.cov_uv =
      std::clamp((moments[5] + prior) / weight - model.mean_u * model.mean_v + hcg::kVarianceFloor,
                 -limit, limit);
  for (int pair = 0; pair < 3; ++pair) {
    const std::size_t base = hcg::kPairMomentOffset + 2 * static_cast<std::size_t>(pair);
    const float       full = MeanOf(model, ChannelDifference(kPairFirst[pair], kPairSecond[pair]));
    model.pair_ratio[pair] = (moments[base + 1] + hcg::kPriorWeight * full) /
                             (std::max(moments[base], 0.0F) + hcg::kPriorWeight);
  }
  return model;
}

/// The mean of ln(channel c) - ln(channel a) of the pair statistics.
inline auto PairRatio(const LocalGaussian& model, int c, int a) -> float {
  const float ratio = model.pair_ratio[c + a - 1];
  return c < a ? ratio : -ratio;
}

inline auto PredictFromOne(const LocalGaussian& model, int c, int a, const Rgb& z) -> float {
  return z[a] + PairRatio(model, c, a);
}

inline auto PredictFromTwo(const LocalGaussian& model, int c, int a, int b, const Rgb& z) -> float {
  const ChromaVector p      = ChannelDifference(c, a);
  const ChromaVector q      = ChannelDifference(c, b);
  const float        var_a  = CovarianceOf(model, p, p);
  const float        var_b  = CovarianceOf(model, q, q);
  const float        cov_ab = CovarianceOf(model, p, q);
  const float        beta   = (var_b - cov_ab) / (var_a + var_b - 2.0F * cov_ab);
  return beta * (z[a] + MeanOf(model, p)) + (1.0F - beta) * (z[b] + MeanOf(model, q));
}

inline auto PredictChannel(const LocalGaussian& model, int c, unsigned known, const Rgb& z,
                           const Rgb& t) -> float {
  int first  = 3;
  int second = 3;
  int other  = 3;
  for (int k = 0; k < 3; ++k) {
    if (k == c) {
      continue;
    }
    if ((known & (1U << k)) != 0U) {
      (first == 3 ? first : second) = k;
    } else {
      other = k;
    }
  }
  if (second != 3) {
    return PredictFromTwo(model, c, first, second, z);
  }
  const float alone = PredictFromOne(model, c, first, z);
  if (other == 3) {
    return alone;
  }
  const float both = PredictFromTwo(model, c, first, other, z);
  return alone + (1.0F - t[other]) * (both - alone);
}

inline void ReconstructSequential(const LocalGaussian& model, const Rgb& value, const Rgb& t,
                                  unsigned known, Rgb& z, Rgb& out) {
  for (int step = 0; step < 2 && known != 7U; ++step) {
    int   best       = 3;
    float best_gap   = 0.0F;
    float best_guess = 0.0F;
    for (int k = 0; k < 3; ++k) {
      if ((known & (1U << k)) != 0U) {
        continue;
      }
      const float guess = PredictChannel(model, k, known, z, t);
      const float gap   = z[k] - guess;
      if (best == 3 || gap > best_gap) {
        best       = k;
        best_gap   = gap;
        best_guess = guess;
      }
    }
    const float estimate = std::max(std::exp(best_guess), value[best]);
    const float result   = value[best] + t[best] * (estimate - value[best]);
    out[best]            = result;
    z[best]              = std::log(std::max(result, hcg::kMinValue));
    known |= 1U << best;
  }
}

inline auto ReconstructAllCensored(const LocalGaussian& model, const Rgb& value, const Rgb& t,
                                   const Rgb& z) -> Rgb {
  // The log value of each channel less the mean of the three channels.
  const float centre = (model.mean_u + model.mean_v) / 3.0F;
  const Rgb   mean   = {model.mean_u - centre, -centre, model.mean_v - centre};
  Rgb         chroma{};
  float       level = -std::numeric_limits<float>::infinity();
  for (int k = 0; k < 3; ++k) {
    chroma[k] = hcg::kAllCensoredChromaKeep * mean[k];
    level     = std::max(level, z[k] - chroma[k]);
  }
  Rgb result{};
  for (int k = 0; k < 3; ++k) {
    const float estimate = std::max(std::exp(level + chroma[k]), value[k]);
    result[k]            = value[k] + t[k] * (estimate - value[k]);
  }
  return result;
}

inline auto ReconstructTexel(const LocalGaussian& model, const Rgb& value, const Rgb& t) -> Rgb {
  Rgb      z{};
  unsigned known = 0;
  for (int k = 0; k < 3; ++k) {
    z[k] = std::log(std::max(value[k], hcg::kMinValue));
    if (t[k] <= 0.0F) {
      known |= 1U << k;
    }
  }
  Rgb sequential = value;
  if (known != 0U) {
    ReconstructSequential(model, value, t, known, z, sequential);
    return sequential;
  }
  const Rgb all_censored = ReconstructAllCensored(model, value, t, z);
  int       least        = 0;
  for (int k = 1; k < 3; ++k) {
    if (t[k] < t[least]) {
      least = k;
    }
  }
  ReconstructSequential(model, value, t, 1U << least, z, sequential);
  Rgb result{};
  for (int k = 0; k < 3; ++k) {
    result[k] = sequential[k] + t[least] * (all_censored[k] - sequential[k]);
  }
  return result;
}

/// The reconstruction of every texel of @p image (`hcg_reconstruct_pack` without the pack).
inline auto Reconstruct(const HostImage& image, const Rgb& clip) -> std::vector<Rgb> {
  const auto       combined = CombinedLevel0(image, clip);
  const auto       level0   = hcg::PyramidLevels(image.width, image.height)[0];
  std::vector<Rgb> result(image.texels.size());
  constexpr float  kCell = static_cast<float>(hcg::kCellSize);
  for (std::uint32_t y = 0; y < image.height; ++y) {
    for (std::uint32_t x = 0; x < image.width; ++x) {
      const Rgb value = Sanitize(image.At(x, y));
      const Rgb t     = {CensorWeight(value[0], clip[0]), CensorWeight(value[1], clip[1]),
                         CensorWeight(value[2], clip[2])};
      Rgb       out   = value;
      if (t[0] > 0.0F || t[1] > 0.0F || t[2] > 0.0F) {
        const Moments moments = Bilinear(combined, level0.width, level0.height,
                                         (static_cast<float>(x) + 0.5F) / kCell - 0.5F,
                                         (static_cast<float>(y) + 0.5F) / kCell - 0.5F, 1.0F);
        out                   = ReconstructTexel(GaussianOfMoments(moments), value, t);
      }
      result[static_cast<std::size_t>(y) * image.width + x] = out;
    }
  }
  return result;
}

}  // namespace alcedo::highlight_censored_gaussian_host
