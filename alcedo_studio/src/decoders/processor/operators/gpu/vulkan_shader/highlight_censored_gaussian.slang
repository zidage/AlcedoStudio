//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group highlight_censored_gaussian: the highlight reconstruction by a local censored
// Gaussian estimate (#1275), the local form of
//   X. Zhang and D. H. Brainard, "Estimation of saturated pixel values in digital color imaging",
//   Journal of the Optical Society of America A 21 (12), 2004.
// The code comes from the equations of the paper and from the design document
// docs/roadmap/alcedo_studio/edit/highlight_censored_gaussian_design.md only. The parameters are
// in include/decoders/processor/operators/highlight_censored_gaussian.hpp; the names and the push
// constant layouts are in include/vulkan/vulkan_highlight_censored_gaussian_kernels.hpp.
//
// The source is the crop of R, G, B planes or of an RGBA buffer, white balanced and linear. All
// estimation runs on the natural log of the values. Data of the method:
// - The moment pyramid: for each cell of 4 x 4 texels of the crop, 10 float values: the weight W,
//   the weighted sums of the log values of R, G, B, and the weighted sums of the products RR, GG,
//   BB, RG, RB, GB. Each next level has 2 x 2 cells of the level below in one cell.
// - The combined pyramid: the same layout; level k is the 3 x 3 binomial blur of moment level k
//   plus the level weight times the bilinear sample of combined level k + 1.
// The last kernel samples combined level 0 at each texel with a censored channel.

#include "raw_pack.slangh"
#include "vulkan/shader/math.slangh"

static const uint kCellSize     = 4u;
static const uint kGuardDistance = 2u;
static const uint kMomentCount  = 10u;
// The window of the statistics kernel: a cell and the guard distance on each side (8 texels).
static const uint kWindowSize   = kCellSize + 2u * kGuardDistance;

// HcgStatisticsPushConstants: 80 bytes.
struct HcgStatisticsPushConstants {
  float* r;        // the R plane, or the RGBA buffer when `rgba` is 1
  float* g;        // the G plane; unused for RGBA
  float* b;        // the B plane; unused for RGBA
  float* moments;  // level 0 of the moment pyramid
  float  clip_r;
  float  clip_g;
  float  clip_b;
  float  censor_start;  // fraction of the clip level where the censoring starts
  float  min_value;
  uint   crop_x;
  uint   crop_y;
  uint   width;   // the crop
  uint   height;
  uint   stride;  // texels in a row of the source
  uint   rgba;
  uint   reserved;
};

// HcgReducePushConstants: 32 bytes.
struct HcgReducePushConstants {
  float* source;       // moment level k
  float* destination;  // moment level k + 1
  uint   source_width;
  uint   source_height;
  uint   width;  // of level k + 1
  uint   height;
};

// HcgCombinePushConstants: 48 bytes.
struct HcgCombinePushConstants {
  float* moments;   // moment level k
  float* coarser;   // combined level k + 1; unused when `has_coarser` is 0
  float* combined;  // combined level k
  uint   width;     // of level k
  uint   height;
  uint   coarser_width;
  uint   coarser_height;
  float  coarser_weight;
  uint   has_coarser;
};

// HcgReconstructPushConstants: 120 bytes.
struct HcgReconstructPushConstants {
  float*           r;         // as in HcgStatisticsPushConstants
  float*           g;
  float*           b;
  float*           combined;  // combined level 0
  PackOrientParams pack;      // the crop, the strides, the orientation, the inverse white balance
  float            clip_r;
  float            clip_g;
  float            clip_b;
  float            censor_start;
  float            min_value;
  float            prior_weight;
  float            prior_variance;
  float            variance_floor;
  float            chroma_keep;  // fraction of the local chroma of a texel with every channel censored
  uint             rgba;
};

[[vk::binding(0, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> destination;

// ---- Source -------------------------------------------------------------------------------------

// A finite, non-negative readout, or 0.
static float SanitizeChannel(float value) {
  return isfinite(value) ? max(value, 0.0f) : 0.0f;
}

static float3 Sanitize(float3 value) {
  return float3(SanitizeChannel(value.x), SanitizeChannel(value.y), SanitizeChannel(value.z));
}

// The R, G, B, A values of source texel (x, y); A is 1 for planes.
static float4 LoadSource(float* r, float* g, float* b, uint rgba, uint stride, uint x, uint y) {
  const uint index = y * stride + x;
  if (rgba != 0u) {
    const uint base = index * 4u;
    return float4(r[base], r[base + 1u], r[base + 2u], r[base + 3u]);
  }
  return float4(r[index], g[index], b[index], 1.0f);
}

// The censoring weight of a channel: 0 below censor_start * clip, 1 at the clip level and above,
// smoothstep between.
static float CensorWeight(float value, float clip, float censor_start) {
  const float lo = censor_start * clip;
  const float t  = clamp((value - lo) / (clip - lo), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

static bool AnyCensored(float3 value, float3 clip, float censor_start) {
  return value.x >= censor_start * clip.x || value.y >= censor_start * clip.y ||
         value.z >= censor_start * clip.z;
}

// ---- Statistics ---------------------------------------------------------------------------------

// The moments of one 4 x 4 cell of the crop. A texel adds when every channel is above min_value,
// no channel is censored, and no texel within the guard distance has a censored channel. Its
// weight is the square of its largest channel relative to the clip level.
[shader("compute")]
[numthreads(16, 16, 1)]
void hcg_cell_statistics(uint3 id: SV_DispatchThreadID, uniform HcgStatisticsPushConstants push) {
  const uint cell_width  = (push.width + kCellSize - 1u) / kCellSize;
  const uint cell_height = (push.height + kCellSize - 1u) / kCellSize;
  if (id.x >= cell_width || id.y >= cell_height) {
    return;
  }
  const float3 clip = float3(push.clip_r, push.clip_g, push.clip_b);
  const int    x0   = int(id.x * kCellSize) - int(kGuardDistance);
  const int    y0   = int(id.y * kCellSize) - int(kGuardDistance);

  // One bit for each texel of the 8 x 8 window that has a censored channel, dilated along the
  // row by the guard distance.
  uint near_censored[kWindowSize];
  for (uint row = 0u; row < kWindowSize; ++row) {
    const int y    = y0 + int(row);
    uint      bits = 0u;
    if (y >= 0 && y < int(push.height)) {
      for (uint column = 0u; column < kWindowSize; ++column) {
        const int x = x0 + int(column);
        if (x >= 0 && x < int(push.width)) {
          const float3 value = Sanitize(LoadSource(push.r, push.g, push.b, push.rgba, push.stride,
                                                   push.crop_x + uint(x), push.crop_y + uint(y))
                                            .xyz);
          if (AnyCensored(value, clip, push.censor_start)) {
            bits |= 1u << column;
          }
        }
      }
    }
    near_censored[row] = (bits | (bits << 1u) | (bits << 2u) | (bits >> 1u) | (bits >> 2u)) & 0xffu;
  }

  float moments[kMomentCount];
  for (uint i = 0u; i < kMomentCount; ++i) {
    moments[i] = 0.0f;
  }
  for (uint row = 0u; row < kCellSize; ++row) {
    const uint y = id.y * kCellSize + row;
    if (y >= push.height) {
      break;
    }
    const uint guard = near_censored[row] | near_censored[row + 1u] | near_censored[row + 2u] |
                       near_censored[row + 3u] | near_censored[row + 4u];
    for (uint column = 0u; column < kCellSize; ++column) {
      const uint x = id.x * kCellSize + column;
      if (x >= push.width) {
        break;
      }
      if ((guard & (1u << (column + kGuardDistance))) != 0u) {
        continue;
      }
      const float3 value = Sanitize(LoadSource(push.r, push.g, push.b, push.rgba, push.stride,
                                               push.crop_x + x, push.crop_y + y)
                                        .xyz);
      if (value.x <= push.min_value || value.y <= push.min_value || value.z <= push.min_value) {
        continue;
      }
      const float  brightness = max(value.x / clip.x, max(value.y / clip.y, value.z / clip.z));
      const float  weight     = brightness * brightness;
      const float3 l = float3(AlcedoLog(value.x), AlcedoLog(value.y), AlcedoLog(value.z));
      moments[0] += weight;
      moments[1] += weight * l.x;
      moments[2] += weight * l.y;
      moments[3] += weight * l.z;
      moments[4] += weight * l.x * l.x;
      moments[5] += weight * l.y * l.y;
      moments[6] += weight * l.z * l.z;
      moments[7] += weight * l.x * l.y;
      moments[8] += weight * l.x * l.z;
      moments[9] += weight * l.y * l.z;
    }
  }
  const uint base = (id.y * cell_width + id.x) * kMomentCount;
  for (uint i = 0u; i < kMomentCount; ++i) {
    push.moments[base + i] = moments[i];
  }
}

// ---- Pyramid ------------------------------------------------------------------------------------

// Moment level k + 1: each cell is the sum of the 2 x 2 cells of level k under it.
[shader("compute")]
[numthreads(16, 16, 1)]
void hcg_reduce(uint3 id: SV_DispatchThreadID, uniform HcgReducePushConstants push) {
  if (id.x >= push.width || id.y >= push.height) {
    return;
  }
  float sums[kMomentCount];
  for (uint i = 0u; i < kMomentCount; ++i) {
    sums[i] = 0.0f;
  }
  for (uint dy = 0u; dy < 2u; ++dy) {
    const uint y = id.y * 2u + dy;
    if (y >= push.source_height) {
      break;
    }
    for (uint dx = 0u; dx < 2u; ++dx) {
      const uint x = id.x * 2u + dx;
      if (x >= push.source_width) {
        break;
      }
      const uint base = (y * push.source_width + x) * kMomentCount;
      for (uint i = 0u; i < kMomentCount; ++i) {
        sums[i] += push.source[base + i];
      }
    }
  }
  const uint base = (id.y * push.width + id.x) * kMomentCount;
  for (uint i = 0u; i < kMomentCount; ++i) {
    push.destination[base + i] = sums[i];
  }
}

static float BinomialWeight(int offset) {
  return offset == 0 ? 0.5f : 0.25f;
}

// Combined level k: the 3 x 3 binomial blur of moment level k (cells outside the level add
// nothing), plus `coarser_weight` times the bilinear sample of combined level k + 1 at the centre
// of the cell (clamped to the edge of that level).
[shader("compute")]
[numthreads(16, 16, 1)]
void hcg_combine(uint3 id: SV_DispatchThreadID, uniform HcgCombinePushConstants push) {
  if (id.x >= push.width || id.y >= push.height) {
    return;
  }
  float sums[kMomentCount];
  for (uint i = 0u; i < kMomentCount; ++i) {
    sums[i] = 0.0f;
  }
  for (int dy = -1; dy <= 1; ++dy) {
    const int y = int(id.y) + dy;
    if (y < 0 || y >= int(push.height)) {
      continue;
    }
    for (int dx = -1; dx <= 1; ++dx) {
      const int x = int(id.x) + dx;
      if (x < 0 || x >= int(push.width)) {
        continue;
      }
      const float weight = BinomialWeight(dx) * BinomialWeight(dy);
      const uint  base   = (uint(y) * push.width + uint(x)) * kMomentCount;
      for (uint i = 0u; i < kMomentCount; ++i) {
        sums[i] += weight * push.moments[base + i];
      }
    }
  }
  if (push.has_coarser != 0u) {
    const float u  = clamp((float(id.x) + 0.5f) * 0.5f - 0.5f, 0.0f,
                           float(push.coarser_width - 1u));
    const float v  = clamp((float(id.y) + 0.5f) * 0.5f - 0.5f, 0.0f,
                           float(push.coarser_height - 1u));
    const uint  x0 = uint(u);
    const uint  y0 = uint(v);
    const uint  x1 = min(x0 + 1u, push.coarser_width - 1u);
    const uint  y1 = min(y0 + 1u, push.coarser_height - 1u);
    const float fx = u - float(x0);
    const float fy = v - float(y0);
    const float w00 = push.coarser_weight * (1.0f - fx) * (1.0f - fy);
    const float w10 = push.coarser_weight * fx * (1.0f - fy);
    const float w01 = push.coarser_weight * (1.0f - fx) * fy;
    const float w11 = push.coarser_weight * fx * fy;
    const uint  b00 = (y0 * push.coarser_width + x0) * kMomentCount;
    const uint  b10 = (y0 * push.coarser_width + x1) * kMomentCount;
    const uint  b01 = (y1 * push.coarser_width + x0) * kMomentCount;
    const uint  b11 = (y1 * push.coarser_width + x1) * kMomentCount;
    for (uint i = 0u; i < kMomentCount; ++i) {
      sums[i] += w00 * push.coarser[b00 + i] + w10 * push.coarser[b10 + i] +
                 w01 * push.coarser[b01 + i] + w11 * push.coarser[b11 + i];
    }
  }
  const uint base = (id.y * push.width + id.x) * kMomentCount;
  for (uint i = 0u; i < kMomentCount; ++i) {
    push.combined[base + i] = sums[i];
  }
}

// ---- Estimate -----------------------------------------------------------------------------------

// The local Gaussian of the log values: the means and the covariance (symmetric, 3 x 3).
struct LocalGaussian {
  float mean[3];
  float cov[9];
};

// The moments of combined level 0 at texel (x, y) of the crop: the bilinear sample at the
// position of the texel in cell units, clamped to the edge.
static void SampleCombined(float* combined, uint x, uint y, uint width, uint height,
                           out float moments[kMomentCount]) {
  const uint  cell_width  = (width + kCellSize - 1u) / kCellSize;
  const uint  cell_height = (height + kCellSize - 1u) / kCellSize;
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
  for (uint i = 0u; i < kMomentCount; ++i) {
    moments[i] = w00 * combined[b00 + i] + w10 * combined[b10 + i] + w01 * combined[b01 + i] +
                 w11 * combined[b11 + i];
  }
}

// The Gaussian of the moments with the prior (weight `prior_weight`, mean 0, variance
// `prior_variance`), `variance_floor` added to each variance, and each covariance limited so that
// the correlation stays inside (-1, 1).
static LocalGaussian GaussianOfMoments(float moments[kMomentCount], float prior_weight,
                                       float prior_variance, float variance_floor) {
  LocalGaussian model;
  const float   weight = max(moments[0], 0.0f) + prior_weight;
  const float   prior  = prior_weight * prior_variance;
  for (uint c = 0u; c < 3u; ++c) {
    model.mean[c] = moments[1u + c] / weight;
  }
  float variance[3];
  for (uint c = 0u; c < 3u; ++c) {
    variance[c] = max((moments[4u + c] + prior) / weight - model.mean[c] * model.mean[c], 0.0f) +
                  variance_floor;
    model.cov[c * 3u + c] = variance[c];
  }
  // RG, RB, GB.
  const uint first[3]  = {0u, 0u, 1u};
  const uint second[3] = {1u, 2u, 2u};
  for (uint p = 0u; p < 3u; ++p) {
    const uint  i     = first[p];
    const uint  j     = second[p];
    const float limit = 0.999f * sqrt(variance[i] * variance[j]);
    const float value = clamp(moments[7u + p] / weight - model.mean[i] * model.mean[j], -limit,
                              limit);
    model.cov[i * 3u + j] = value;
    model.cov[j * 3u + i] = value;
  }
  return model;
}

// The estimate of the log value of channel c from known channel a: the regression coefficient is
// 1 (the only coefficient that sums to 1), so the estimate keeps the local ratio of c to a.
static float PredictFromOne(LocalGaussian model, uint c, uint a, float z[3]) {
  return model.mean[c] + (z[a] - model.mean[a]);
}

// The estimate of the log value of channel c from known channels a and b: the conditional mean of
// the Gaussian with the coefficients that minimize the residual variance under the condition
// that they sum to 1.
static float PredictFromTwo(LocalGaussian model, uint c, uint a, uint b, float z[3]) {
  const float s_aa = model.cov[a * 3u + a];
  const float s_bb = model.cov[b * 3u + b];
  const float s_ab = model.cov[a * 3u + b];
  const float s_ca = model.cov[c * 3u + a];
  const float s_cb = model.cov[c * 3u + b];
  const float det  = s_aa * s_bb - s_ab * s_ab;
  // The unconstrained coefficients, then the move along inverse(S) * (1, 1) that makes the sum 1.
  const float beta_a = (s_ca * s_bb - s_cb * s_ab) / det;
  const float beta_b = (s_cb * s_aa - s_ca * s_ab) / det;
  const float move_a = s_bb - s_ab;
  const float move_b = s_aa - s_ab;
  const float step   = (1.0f - beta_a - beta_b) / (move_a + move_b);
  return model.mean[c] + (beta_a + move_a * step) * (z[a] - model.mean[a]) +
         (beta_b + move_b * step) * (z[b] - model.mean[b]);
}

// The estimate of channel c from the known channels (bit k of `known` for channel k), with the
// other unknown channel o (if any) added at its observed value with the weight 1 - t[o].
static float PredictChannel(LocalGaussian model, uint c, uint known, float z[3], float t[3]) {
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

// The censored channels one at a time, from the known channels in `known` (at least one). In each
// step the channel whose estimate is furthest below its observed value goes first: it becomes
// known at its observed value, and the other channels follow it.
static void ReconstructSequential(LocalGaussian model, float3 value, float t[3], uint known,
                                  float min_value, inout float z[3], inout float out_value[3]) {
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
    // The limit in the linear domain: exp(log(v)) can round below v.
    const float observed = value[best];
    const float estimate = max(AlcedoExp(best_guess), observed);
    const float result   = observed + t[best] * (estimate - observed);
    out_value[best]      = result;
    z[best]              = AlcedoLog(max(result, min_value));
    known |= 1u << best;
  }
}

// A texel with every channel censored: the local chroma (log difference from the mean of the
// three channels) times `chroma_keep`, at the smallest level where every channel is at or above
// its observed value.
static float3 ReconstructAllCensored(LocalGaussian model, float3 value, float t[3], float z[3],
                                     float chroma_keep) {
  const float centre = (model.mean[0] + model.mean[1] + model.mean[2]) / 3.0f;
  float       chroma[3];
  float       level = -AlcedoInfinity();
  for (uint k = 0u; k < 3u; ++k) {
    chroma[k] = chroma_keep * (model.mean[k] - centre);
    level     = max(level, z[k] - chroma[k]);
  }
  float result[3];
  for (uint k = 0u; k < 3u; ++k) {
    const float estimate = max(AlcedoExp(level + chroma[k]), value[k]);
    result[k]            = value[k] + t[k] * (estimate - value[k]);
  }
  return float3(result[0], result[1], result[2]);
}

static float3 ReconstructTexel(LocalGaussian model, float3 value, float3 censor,
                               HcgReconstructPushConstants push) {
  float t[3] = {censor.x, censor.y, censor.z};
  float z[3];
  uint  known = 0u;
  for (uint k = 0u; k < 3u; ++k) {
    z[k] = AlcedoLog(max(value[k], push.min_value));
    if (t[k] <= 0.0f) {
      known |= 1u << k;
    }
  }
  float sequential[3] = {value.x, value.y, value.z};
  if (known != 0u) {
    ReconstructSequential(model, value, t, known, push.min_value, z, sequential);
    return float3(sequential[0], sequential[1], sequential[2]);
  }
  // Every channel censored: the rule of the three censored channels, blended towards the
  // sequential estimate from the least censored channel by its censoring weight.
  const float3 all_censored = ReconstructAllCensored(model, value, t, z, push.chroma_keep);
  uint         least        = 0u;
  for (uint k = 1u; k < 3u; ++k) {
    if (t[k] < t[least]) {
      least = k;
    }
  }
  ReconstructSequential(model, value, t, 1u << least, push.min_value, z, sequential);
  const float3 from_least = float3(sequential[0], sequential[1], sequential[2]);
  return from_least + t[least] * (all_censored - from_least);
}

// The reconstruction of the crop and the pack into the RGBA32F image (binding 0) with the
// orientation and the inverse white balance. Alpha is 1 for planes and the source alpha for RGBA.
[shader("compute")]
[numthreads(16, 16, 1)]
void hcg_reconstruct_pack(uint3 id: SV_DispatchThreadID, uniform HcgReconstructPushConstants push) {
  const PackOrientParams pack = push.pack;
  if (id.x >= pack.src_width || id.y >= pack.src_height) {
    return;
  }
  const uint   stride = push.rgba != 0u ? pack.src_stride : pack.plane_stride;
  const float4 source = LoadSource(push.r, push.g, push.b, push.rgba, stride, pack.src_x + id.x,
                                   pack.src_y + id.y);
  const float3 value  = Sanitize(source.xyz);
  const float3 clip   = float3(push.clip_r, push.clip_g, push.clip_b);
  const float3 censor = float3(CensorWeight(value.x, clip.x, push.censor_start),
                               CensorWeight(value.y, clip.y, push.censor_start),
                               CensorWeight(value.z, clip.z, push.censor_start));
  float3       result = value;
  if (censor.x > 0.0f || censor.y > 0.0f || censor.z > 0.0f) {
    float moments[kMomentCount];
    SampleCombined(push.combined, id.x, id.y, pack.src_width, pack.src_height, moments);
    const LocalGaussian model =
        GaussianOfMoments(moments, push.prior_weight, push.prior_variance, push.variance_floor);
    result = ReconstructTexel(model, value, censor, push);
  }
  destination[OrientedCoord(id.x, id.y, pack)] =
      float4(result.x * pack.scale_r, result.y * pack.scale_g, result.z * pack.scale_b, source.w);
}
