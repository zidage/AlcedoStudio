//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The Metal form of the highlight reconstruction by a local censored Gaussian estimate (#1275),
// the local form of
//   X. Zhang and D. H. Brainard, "Estimation of saturated pixel values in digital color imaging",
//   Journal of the Optical Society of America A 21 (12), 2004.
// It is the kernel group highlight_censored_gaussian.slang of the Vulkan backend on RGBA32F
// textures, with the whole texture as the region. The parameters are in
// include/decoders/processor/operators/highlight_censored_gaussian.hpp; the design is in
// docs/roadmap/alcedo_studio/edit/highlight_censored_gaussian_design.md.
//
// Data: the moment pyramid and the combined pyramid in one buffer, 12 float values for each cell.
// Values 0 to 5 are the chroma moments of the texels with no censored channel: the weight, the
// weighted sums of u = ln R - ln G and v = ln B - ln G, and the weighted sums of u u, v v, u v.
// Values 6 to 11 are, for the pairs (R, G), (R, B), (G, B), the weight and the weighted sum of the
// log ratio (first less second) of the texels where the third channel is censored and the pair
// is not. Level 0 has one cell for each 4 x 4 texels. The host binds each level at its offset.

#include <metal_stdlib>

using namespace metal;

constant uint kCellSize      = 4u;
constant uint kGuardDistance = 2u;
constant uint kMomentCount   = 12u;
// The first value of the pair ratios in a cell, and the channels of each pair.
constant uint kPairMomentOffset = 6u;
constant uint kPairFirst[3]     = {0u, 0u, 1u};
constant uint kPairSecond[3]    = {1u, 2u, 2u};
// The weight of a texel of a pair ratio is its base squared this number of times (power 32).
constant uint kPairWeightSquarings = 5u;
constant uint kWindowSize    = kCellSize + 2u * kGuardDistance;

struct HcgStatisticsParams {
  float clip_r;
  float clip_g;
  float clip_b;
  float censor_start;
  float min_value;
  uint  width;
  uint  height;
};

struct HcgReduceParams {
  uint source_width;
  uint source_height;
  uint width;
  uint height;
};

struct HcgCombineParams {
  uint  width;
  uint  height;
  uint  coarser_width;
  uint  coarser_height;
  float coarser_weight;
  uint  has_coarser;
};

struct HcgReconstructParams {
  float clip_r;
  float clip_g;
  float clip_b;
  float censor_start;
  float min_value;
  float prior_weight;
  float prior_variance;
  float variance_floor;
  float chroma_keep;
  uint  width;
  uint  height;
};

// ---- Source -------------------------------------------------------------------------------------

static inline float SanitizeChannel(float value) {
  return isfinite(value) ? max(value, 0.0f) : 0.0f;
}

static inline float3 Sanitize(float3 value) {
  return float3(SanitizeChannel(value.x), SanitizeChannel(value.y), SanitizeChannel(value.z));
}

static inline float CensorWeight(float value, float clip, float censor_start) {
  const float lo = censor_start * clip;
  const float t  = clamp((value - lo) / (clip - lo), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

// ---- Statistics ---------------------------------------------------------------------------------

kernel void hcg_cell_statistics(texture2d<float, access::read> source [[texture(0)]],
                                device float*                  moments_out [[buffer(0)]],
                                constant HcgStatisticsParams&  params [[buffer(1)]],
                                uint2                          id [[thread_position_in_grid]]) {
  const uint cell_width  = (params.width + kCellSize - 1u) / kCellSize;
  const uint cell_height = (params.height + kCellSize - 1u) / kCellSize;
  if (id.x >= cell_width || id.y >= cell_height) {
    return;
  }
  const float3 clip = float3(params.clip_r, params.clip_g, params.clip_b);
  const int    x0   = int(id.x * kCellSize) - int(kGuardDistance);
  const int    y0   = int(id.y * kCellSize) - int(kGuardDistance);

  // For channel c and row r of the 8 x 8 window, element c * 8 + r has one bit for each texel
  // that has the channel censored, dilated along the row by the guard distance.
  uint near_censored[3u * kWindowSize];
  for (uint row = 0u; row < kWindowSize; ++row) {
    const int y       = y0 + int(row);
    uint      bits[3] = {0u, 0u, 0u};
    if (y >= 0 && y < int(params.height)) {
      for (uint column = 0u; column < kWindowSize; ++column) {
        const int x = x0 + int(column);
        if (x >= 0 && x < int(params.width)) {
          const float3 value = Sanitize(source.read(uint2(uint(x), uint(y))).xyz);
          for (uint c = 0u; c < 3u; ++c) {
            if (value[c] >= params.censor_start * clip[c]) {
              bits[c] |= 1u << column;
            }
          }
        }
      }
    }
    for (uint c = 0u; c < 3u; ++c) {
      near_censored[c * kWindowSize + row] =
          (bits[c] | (bits[c] << 1u) | (bits[c] << 2u) | (bits[c] >> 1u) | (bits[c] >> 2u)) & 0xffu;
    }
  }

  // A channel of a texel is usable when it is above min_value and no texel within the guard
  // distance has this channel censored. The chroma moments take the texels with three usable
  // channels; the ratio of a pair takes the texels where the pair is usable and the third channel
  // is censored.
  float moments[kMomentCount];
  for (uint i = 0u; i < kMomentCount; ++i) {
    moments[i] = 0.0f;
  }
  for (uint row = 0u; row < kCellSize; ++row) {
    const uint y = id.y * kCellSize + row;
    if (y >= params.height) {
      break;
    }
    uint guard[3];
    for (uint c = 0u; c < 3u; ++c) {
      const uint first = c * kWindowSize + row;
      guard[c] = near_censored[first] | near_censored[first + 1u] | near_censored[first + 2u] |
                 near_censored[first + 3u] | near_censored[first + 4u];
    }
    for (uint column = 0u; column < kCellSize; ++column) {
      const uint x = id.x * kCellSize + column;
      if (x >= params.width) {
        break;
      }
      const uint   bit   = 1u << (column + kGuardDistance);
      const float3 value = Sanitize(source.read(uint2(x, y)).xyz);
      bool         usable[3];
      float        l[3];
      for (uint c = 0u; c < 3u; ++c) {
        usable[c] = value[c] > params.min_value && (guard[c] & bit) == 0u;
        l[c]      = usable[c] ? precise::log(value[c]) : 0.0f;
      }
      if (usable[0] && usable[1] && usable[2]) {
        const float brightness = max(value.x / clip.x, max(value.y / clip.y, value.z / clip.z));
        const float weight     = brightness * brightness;
        const float u          = l[0] - l[1];
        const float v          = l[2] - l[1];
        moments[0] += weight;
        moments[1] += weight * u;
        moments[2] += weight * v;
        moments[3] += weight * u * u;
        moments[4] += weight * v * v;
        moments[5] += weight * u * v;
      }
      for (uint pair = 0u; pair < 3u; ++pair) {
        const uint j     = kPairFirst[pair];
        const uint k     = kPairSecond[pair];
        const uint third = 3u - j - k;
        if (!usable[j] || !usable[k] || value[third] < params.censor_start * clip[third]) {
          continue;
        }
        float weight = max(value[j] / clip[j], value[k] / clip[k]) / params.censor_start;
        for (uint i = 0u; i < kPairWeightSquarings; ++i) {
          weight *= weight;
        }
        const uint first = kPairMomentOffset + 2u * pair;
        moments[first] += weight;
        moments[first + 1u] += weight * (l[j] - l[k]);
      }
    }
  }
  const uint base = (id.y * cell_width + id.x) * kMomentCount;
  for (uint i = 0u; i < kMomentCount; ++i) {
    moments_out[base + i] = moments[i];
  }
}

// ---- Pyramid ------------------------------------------------------------------------------------

kernel void hcg_reduce(device const float*       source [[buffer(0)]],
                       device float*             destination [[buffer(1)]],
                       constant HcgReduceParams& params [[buffer(2)]],
                       uint2                     id [[thread_position_in_grid]]) {
  if (id.x >= params.width || id.y >= params.height) {
    return;
  }
  float sums[kMomentCount];
  for (uint i = 0u; i < kMomentCount; ++i) {
    sums[i] = 0.0f;
  }
  for (uint dy = 0u; dy < 2u; ++dy) {
    const uint y = id.y * 2u + dy;
    if (y >= params.source_height) {
      break;
    }
    for (uint dx = 0u; dx < 2u; ++dx) {
      const uint x = id.x * 2u + dx;
      if (x >= params.source_width) {
        break;
      }
      const uint base = (y * params.source_width + x) * kMomentCount;
      for (uint i = 0u; i < kMomentCount; ++i) {
        sums[i] += source[base + i];
      }
    }
  }
  const uint base = (id.y * params.width + id.x) * kMomentCount;
  for (uint i = 0u; i < kMomentCount; ++i) {
    destination[base + i] = sums[i];
  }
}

static inline float BinomialWeight(int offset) {
  return offset == 0 ? 0.5f : 0.25f;
}

kernel void hcg_combine(device const float*        moments [[buffer(0)]],
                        device const float*        coarser [[buffer(1)]],
                        device float*              combined [[buffer(2)]],
                        constant HcgCombineParams& params [[buffer(3)]],
                        uint2                      id [[thread_position_in_grid]]) {
  if (id.x >= params.width || id.y >= params.height) {
    return;
  }
  float sums[kMomentCount];
  for (uint i = 0u; i < kMomentCount; ++i) {
    sums[i] = 0.0f;
  }
  for (int dy = -1; dy <= 1; ++dy) {
    const int y = int(id.y) + dy;
    if (y < 0 || y >= int(params.height)) {
      continue;
    }
    for (int dx = -1; dx <= 1; ++dx) {
      const int x = int(id.x) + dx;
      if (x < 0 || x >= int(params.width)) {
        continue;
      }
      const float weight = BinomialWeight(dx) * BinomialWeight(dy);
      const uint  base   = (uint(y) * params.width + uint(x)) * kMomentCount;
      for (uint i = 0u; i < kMomentCount; ++i) {
        sums[i] += weight * moments[base + i];
      }
    }
  }
  if (params.has_coarser != 0u) {
    const float u  = clamp((float(id.x) + 0.5f) * 0.5f - 0.5f, 0.0f,
                           float(params.coarser_width - 1u));
    const float v  = clamp((float(id.y) + 0.5f) * 0.5f - 0.5f, 0.0f,
                           float(params.coarser_height - 1u));
    const uint  x0 = uint(u);
    const uint  y0 = uint(v);
    const uint  x1 = min(x0 + 1u, params.coarser_width - 1u);
    const uint  y1 = min(y0 + 1u, params.coarser_height - 1u);
    const float fx = u - float(x0);
    const float fy = v - float(y0);
    const float w00 = params.coarser_weight * (1.0f - fx) * (1.0f - fy);
    const float w10 = params.coarser_weight * fx * (1.0f - fy);
    const float w01 = params.coarser_weight * (1.0f - fx) * fy;
    const float w11 = params.coarser_weight * fx * fy;
    const uint  b00 = (y0 * params.coarser_width + x0) * kMomentCount;
    const uint  b10 = (y0 * params.coarser_width + x1) * kMomentCount;
    const uint  b01 = (y1 * params.coarser_width + x0) * kMomentCount;
    const uint  b11 = (y1 * params.coarser_width + x1) * kMomentCount;
    for (uint i = 0u; i < kMomentCount; ++i) {
      sums[i] += w00 * coarser[b00 + i] + w10 * coarser[b10 + i] + w01 * coarser[b01 + i] +
                 w11 * coarser[b11 + i];
    }
  }
  const uint base = (id.y * params.width + id.x) * kMomentCount;
  for (uint i = 0u; i < kMomentCount; ++i) {
    combined[base + i] = sums[i];
  }
}

// ---- Estimate -----------------------------------------------------------------------------------

// The local statistics of a texel: the Gaussian of the chroma (u = ln R - ln G, v = ln B - ln G)
// and the mean log ratio of each pair of channels (first less second).
struct LocalGaussian {
  float mean_u;
  float mean_v;
  float var_u;
  float var_v;
  float cov_uv;
  float pair_ratio[3];
};

// ln(channel c) - ln(channel a) as a combination of u (x) and v (y).
static inline float2 ChannelDifference(uint c, uint a) {
  const float2 chroma[3] = {float2(1.0f, 0.0f), float2(0.0f, 0.0f), float2(0.0f, 1.0f)};
  return chroma[c] - chroma[a];
}

static inline float MeanOf(thread const LocalGaussian& model, float2 p) {
  return p.x * model.mean_u + p.y * model.mean_v;
}

static inline float CovarianceOf(thread const LocalGaussian& model, float2 p, float2 q) {
  return p.x * q.x * model.var_u + (p.x * q.y + p.y * q.x) * model.cov_uv + p.y * q.y * model.var_v;
}

static LocalGaussian GaussianAt(device const float* combined, uint x, uint y,
                                constant HcgReconstructParams& params) {
  const uint  cell_width  = (params.width + kCellSize - 1u) / kCellSize;
  const uint  cell_height = (params.height + kCellSize - 1u) / kCellSize;
  const float u  = clamp((float(x) + 0.5f) / float(kCellSize) - 0.5f, 0.0f,
                         float(cell_width - 1u));
  const float v  = clamp((float(y) + 0.5f) / float(kCellSize) - 0.5f, 0.0f,
                         float(cell_height - 1u));
  const uint  x0 = uint(u);
  const uint  y0 = uint(v);
  const uint  x1 = min(x0 + 1u, cell_width - 1u);
  const uint  y1 = min(y0 + 1u, cell_height - 1u);
  const float fx = u - float(x0);
  const float fy = v - float(y0);
  const float w00 = (1.0f - fx) * (1.0f - fy);
  const float w10 = fx * (1.0f - fy);
  const float w01 = (1.0f - fx) * fy;
  const float w11 = fx * fy;
  const uint  b00 = (y0 * cell_width + x0) * kMomentCount;
  const uint  b10 = (y0 * cell_width + x1) * kMomentCount;
  const uint  b01 = (y1 * cell_width + x0) * kMomentCount;
  const uint  b11 = (y1 * cell_width + x1) * kMomentCount;
  float       moments[kMomentCount];
  for (uint i = 0u; i < kMomentCount; ++i) {
    moments[i] = w00 * combined[b00 + i] + w10 * combined[b10 + i] + w01 * combined[b01 + i] +
                 w11 * combined[b11 + i];
  }

  LocalGaussian model;
  const float   weight = max(moments[0], 0.0f) + params.prior_weight;
  const float   prior  = params.prior_weight * params.prior_variance;
  model.mean_u         = moments[1] / weight;
  model.mean_v         = moments[2] / weight;
  model.var_u = max((moments[3] + 2.0f * prior) / weight - model.mean_u * model.mean_u, 0.0f) +
                2.0f * params.variance_floor;
  model.var_v = max((moments[4] + 2.0f * prior) / weight - model.mean_v * model.mean_v, 0.0f) +
                2.0f * params.variance_floor;
  const float limit = 0.999f * precise::sqrt(model.var_u * model.var_v);
  model.cov_uv      = clamp(
      (moments[5] + prior) / weight - model.mean_u * model.mean_v + params.variance_floor, -limit,
      limit);
  for (uint pair = 0u; pair < 3u; ++pair) {
    const uint  first = kPairMomentOffset + 2u * pair;
    const float full  = MeanOf(model, ChannelDifference(kPairFirst[pair], kPairSecond[pair]));
    model.pair_ratio[pair] = (moments[first + 1u] + params.prior_weight * full) /
                             (max(moments[first], 0.0f) + params.prior_weight);
  }
  return model;
}

// The mean of ln(channel c) - ln(channel a) of the pair statistics.
static inline float PairRatio(thread const LocalGaussian& model, uint c, uint a) {
  const float ratio = model.pair_ratio[c + a - 1u];
  return c < a ? ratio : -ratio;
}

static inline float PredictFromOne(thread const LocalGaussian& model, uint c, uint a,
                                   thread const float* z) {
  return z[a] + PairRatio(model, c, a);
}

static inline float PredictFromTwo(thread const LocalGaussian& model, uint c, uint a, uint b,
                                   thread const float* z) {
  const float2 p      = ChannelDifference(c, a);
  const float2 q      = ChannelDifference(c, b);
  const float  var_a  = CovarianceOf(model, p, p);
  const float  var_b  = CovarianceOf(model, q, q);
  const float  cov_ab = CovarianceOf(model, p, q);
  const float  beta   = (var_b - cov_ab) / (var_a + var_b - 2.0f * cov_ab);
  return beta * (z[a] + MeanOf(model, p)) + (1.0f - beta) * (z[b] + MeanOf(model, q));
}

static float PredictChannel(thread const LocalGaussian& model, uint c, uint known,
                            thread const float* z, thread const float* t) {
  uint first  = 3u;
  uint second = 3u;
  uint other  = 3u;
  for (uint k = 0u; k < 3u; ++k) {
    if (k == c) {
      continue;
    }
    if ((known & (1u << k)) != 0u) {
      if (first == 3u) {
        first = k;
      } else {
        second = k;
      }
    } else {
      other = k;
    }
  }
  if (second != 3u) {
    return PredictFromTwo(model, c, first, second, z);
  }
  const float alone = PredictFromOne(model, c, first, z);
  if (other == 3u) {
    return alone;
  }
  const float both = PredictFromTwo(model, c, first, other, z);
  return alone + (1.0f - t[other]) * (both - alone);
}

static void ReconstructSequential(thread const LocalGaussian& model, thread const float* value,
                                  thread const float* t, uint known, float min_value,
                                  thread float* z, thread float* out_value) {
  for (uint step = 0u; step < 2u && known != 7u; ++step) {
    uint  best       = 3u;
    float best_gap   = 0.0f;
    float best_guess = 0.0f;
    for (uint k = 0u; k < 3u; ++k) {
      if ((known & (1u << k)) != 0u) {
        continue;
      }
      const float guess = PredictChannel(model, k, known, z, t);
      const float gap   = z[k] - guess;
      if (best == 3u || gap > best_gap) {
        best       = k;
        best_gap   = gap;
        best_guess = guess;
      }
    }
    const float observed = value[best];
    const float estimate = max(precise::exp(best_guess), observed);
    const float result   = observed + t[best] * (estimate - observed);
    out_value[best]      = result;
    z[best]              = precise::log(max(result, min_value));
    known |= 1u << best;
  }
}

static float3 ReconstructTexel(thread const LocalGaussian& model, float3 observed, float3 censor,
                               constant HcgReconstructParams& params) {
  float value[3] = {observed.x, observed.y, observed.z};
  float t[3]     = {censor.x, censor.y, censor.z};
  float z[3];
  uint  known = 0u;
  for (uint k = 0u; k < 3u; ++k) {
    z[k] = precise::log(max(value[k], params.min_value));
    if (t[k] <= 0.0f) {
      known |= 1u << k;
    }
  }
  float sequential[3] = {value[0], value[1], value[2]};
  if (known != 0u) {
    ReconstructSequential(model, value, t, known, params.min_value, z, sequential);
    return float3(sequential[0], sequential[1], sequential[2]);
  }
  // Every channel censored: half of the local chroma at the smallest level at or above every
  // observed value, blended towards the sequential estimate from the least censored channel.
  const float centre  = (model.mean_u + model.mean_v) / 3.0f;
  const float mean[3] = {model.mean_u - centre, -centre, model.mean_v - centre};
  float       chroma[3];
  float       level = -INFINITY;
  for (uint k = 0u; k < 3u; ++k) {
    chroma[k] = params.chroma_keep * mean[k];
    level     = max(level, z[k] - chroma[k]);
  }
  float all_censored[3];
  for (uint k = 0u; k < 3u; ++k) {
    const float estimate = max(precise::exp(level + chroma[k]), value[k]);
    all_censored[k]      = value[k] + t[k] * (estimate - value[k]);
  }
  uint least = 0u;
  for (uint k = 1u; k < 3u; ++k) {
    if (t[k] < t[least]) {
      least = k;
    }
  }
  ReconstructSequential(model, value, t, 1u << least, params.min_value, z, sequential);
  float3 result;
  for (uint k = 0u; k < 3u; ++k) {
    result[k] = sequential[k] + t[least] * (all_censored[k] - sequential[k]);
  }
  return result;
}

kernel void hcg_reconstruct(texture2d<float, access::read>  source [[texture(0)]],
                            texture2d<float, access::write> destination [[texture(1)]],
                            device const float*             combined [[buffer(0)]],
                            constant HcgReconstructParams&  params [[buffer(1)]],
                            uint2                           id [[thread_position_in_grid]]) {
  if (id.x >= params.width || id.y >= params.height) {
    return;
  }
  const float4 input  = source.read(id);
  const float3 value  = Sanitize(input.xyz);
  const float3 clip   = float3(params.clip_r, params.clip_g, params.clip_b);
  const float3 censor = float3(CensorWeight(value.x, clip.x, params.censor_start),
                               CensorWeight(value.y, clip.y, params.censor_start),
                               CensorWeight(value.z, clip.z, params.censor_start));
  float3       result = value;
  if (censor.x > 0.0f || censor.y > 0.0f || censor.z > 0.0f) {
    const LocalGaussian model = GaussianAt(combined, id.x, id.y, params);
    result                    = ReconstructTexel(model, value, censor, params);
  }
  destination.write(float4(result, input.w), id);
}
