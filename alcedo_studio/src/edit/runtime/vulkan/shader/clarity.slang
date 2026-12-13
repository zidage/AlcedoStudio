//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The kernel group clarity (#1493): Clarity of a Color Grade (an ACEScc scene image) and of the
// DRT/Post finish (a display-encoded image), a fast local Laplacian filter of one band of the
// luminance (ClarityPyramidPlan, edit/runtime/clarity_pyramid_plan.hpp). The names, the bindings,
// and the push constant layouts are in include/vulkan/vulkan_clarity_kernels.hpp. The levels of
// the Gaussian pyramid of L go down with local_tone_pyr_down, and the two band levels join with
// local_tone_collapse (pyramid.slangh). One pass handles four reference values: their remap
// corrections are the four channels of an RGBA32F plane.
//
// clarity_signal: the detail signal L of each pixel into a plane; resets the range of the band.
// clarity_range: bounds on both guides per group and across the image. Skip reference
//   values that have zero interpolation weight throughout the affected area.
// clarity_remap_down: level 2 of the pyramids of the remap corrections f(L - g) of four reference
//   values g, from the plane of L, through level 1 in shared memory; level 1 is written only when
//   a band level reads it.
// clarity_down: a level down of the four remap pyramids.
// clarity_accumulate: the weighted Laplacians of four reference values, added to the corrections
//   of both band levels.
// clarity_expand: the expand of a correction level, down to level 1.
// clarity_apply: the correction of each pixel, the luminance ratio or the equal change of the
//   channels, and the optional (masked) mix.

#include "color/color_encoding_math.h"
#include "oklab.slangh"
#include "pyramid.slangh"

[[vk::binding(0, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> source_image;
[[vk::binding(1, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> destination_image;
[[vk::binding(2, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> mix_image;
[[vk::binding(3, 0)]] [vk::image_format("r8")] RWTexture2D<float> mask_image;

// ClaritySignalPushConstants: 40 bytes.
struct ClaritySignalPushConstants {
  uint64_t source;  // float4 row-major, or 0: source_image
  uint64_t output;  // the plane of L
  uint64_t range;   // two uints: reset to the empty range by texel (0, 0)
  uint     width;
  uint     height;
  uint     signal;  // DetailSignal
  uint     pad;
};

// ClarityRangePushConstants: 32 bytes.
struct ClarityRangePushConstants {
  uint64_t guide_upper;
  uint64_t guide;  // the Gaussian pyramid of L at the band level
  uint64_t range;  // min/max pairs for the image, then for each 16 x 16 guide group
  int      width;
  int      height;
};

// ClarityRemapDownPushConstants: 88 bytes.
struct ClarityRemapDownPushConstants {
  uint64_t source;         // the plane of L (level 0)
  uint64_t output;         // level 2 of the four remap corrections (float4)
  uint64_t output_level1;  // float4 for band 0, interpolated float for band 1, or 0
  uint64_t guide_level1;
  uint64_t range;          // the range of the band level (clarity_range)
  int      src_width;
  int      src_height;
  int      level1_width;
  int      level1_height;
  int      dst_width;
  int      dst_height;
  float    gamma;  // the reference value of channel x; channel i has gamma + i * gamma_step
  float    gamma_step;
  float    gain;
  float    inv_two_sigma_sq;  // 1 / (2 sigma_r^2)
  uint     flags;             // kFirstPass | kLastPass
  uint     band_level;
};

// ClarityDownPushConstants: 56 bytes.
struct ClarityDownPushConstants {
  uint64_t source;  // float4
  uint64_t output;  // float4
  uint64_t range;   // the range of the band level
  int      src_width;
  int      src_height;
  int      dst_width;
  int      dst_height;
  float    gamma;  // the reference value of channel x
  float    gamma_step;
  uint     flags;  // kFirstPass | kLastPass
  uint     pad;
};

// ClarityAccumulatePushConstants: 120 bytes. The thread of texel (x, y) of the band level also
// handles texel (x, y) of the level above when that level has it.
struct ClarityAccumulatePushConstants {
  uint64_t fine;          // the remap corrections at the band level (float4), or 0: f(L - gamma)
  uint64_t middle;        // the remap corrections one level up (float4)
  uint64_t coarse;        // the remap corrections two levels up (float4)
  uint64_t guide;         // the Gaussian pyramid of L at the band level
  uint64_t guide_upper;   // the Gaussian pyramid of L one level up
  uint64_t output;        // the correction of the band level
  uint64_t output_upper;  // the correction one level up
  uint64_t range;         // the range of the band level
  int      width;         // of the band level; each level up has (size + 1) / 2
  int      height;
  float    gamma;  // the reference value of channel x
  float    gamma_step;
  float    gain;
  float    inv_two_sigma_sq;
  float    level_weight;
  float    level_weight_upper;
  float    midtone_emphasis;
  float    midtone_center;
  float    inv_two_width_sq;  // 1 / (2 midtone_width^2)
  float    black_fade_low;
  float    black_fade_high;
  uint     flags;  // kFirstPass | kLastPass | kAssign | kBlackFade
};

// ClarityExpandPushConstants: 32 bytes.
struct ClarityExpandPushConstants {
  uint64_t coarse;
  uint64_t output;
  int      width;
  int      height;
  int      coarse_width;
  int      coarse_height;
};

// ClarityApplyPushConstants: 72 bytes.
struct ClarityApplyPushConstants {
  uint64_t source;       // float4 row-major, or 0: source_image
  uint64_t destination;  // float4 row-major, or 0: destination_image
  uint64_t mix_source;   // float4 row-major, or 0: mix_image
  uint64_t fine;         // the correction at level 0, or 0: none
  uint64_t coarse;       // the correction at level 1, or 0: none
  uint     width;
  uint     height;
  int      coarse_width;
  int      coarse_height;
  uint     signal;     // DetailSignal
  uint     apply_mix;  // 0: no mix; 1: the mix with the mix source
  uint     has_mask;   // 1: the mix is multiplied by mask_image
  float    grade_mix;
};

static const uint kSignalSceneAcescc = 1u;

static const uint kFirstPass   = 1u;
static const uint kLastPass    = 2u;
static const uint kAssign      = 4u;
static const uint kBlackFade   = 8u;
static const uint kInterpolatedFine = 16u;

static const float3 kAp1Luminance = float3(0.272229f, 0.674082f, 0.053689f);
static const float3 kRec709Luma   = float3(0.2126f, 0.7152f, 0.0722f);
static const float  kSceneFloor   = 1.52587890625e-05f;  // 2^-16, as for Sharpen
// The largest change of the scene luminance: 4 stops either way.
static const float  kMaxStops     = 4.0f;

static float4* Float4At(uint64_t address) { return (float4*)address; }

static float4 SceneAt(uint64_t buffer, RWTexture2D<float4> image, int2 coord, uint width,
                      uint height) {
  const uint x = uint(clamp(coord.x, 0, int(width) - 1));
  const uint y = uint(clamp(coord.y, 0, int(height) - 1));
  if (buffer != 0u) {
    return Float4At(buffer)[y * width + x];
  }
  return image[uint2(x, y)];
}

// The detail signal of one pixel: the stops of the AP1 luminance from 0.18 (scene), or the BT.709
// luma of the display encoding.
static float SignalOf(float3 rgb, uint signal) {
  if (signal == kSignalSceneAcescc) {
    const float y = dot(AcesccToLinearAp1(rgb), kAp1Luminance);
    return log2(max(y, kSceneFloor) / 0.18f);
  }
  return dot(rgb, kRec709Luma);
}

// Positive detail uses a rational falloff so the remap stays monotone up to +100.
// Gain is uniform across the dispatch. Negative detail keeps its Gaussian falloff.
static float4 RemapCorrection4(float l, float4 gammas, float gain, float inv_two_sigma_sq) {
  const float4 d = l - gammas;
  const float4 distance_sq = d * d * inv_two_sigma_sq;
  if (gain > 0.0f) {
    const float4 denominator = 1.0f + 0.5f * distance_sq;
    return gain * d * rcp(denominator * denominator);
  }
  return gain * d * exp(-distance_sq);
}

static float4 Plane4Read(uint64_t plane, int x, int y, int width, int height) {
  x = min(max(x, 0), width - 1);
  y = min(max(y, 0), height - 1);
  return Float4At(plane)[uint(y) * uint(width) + uint(x)];
}

// PyramidExpand of a float4 plane.
static float4 Pyramid4Expand(uint64_t coarse, int coarse_width, int coarse_height, int x, int y) {
  float4 sum = float4(0.0f);
  for (int ky = -2; ky <= 2; ++ky) {
    const int sample_y = y - ky;
    if ((sample_y & 1) != 0) {
      continue;
    }
    const int cy = min(max(sample_y >> 1, 0), coarse_height - 1);
    for (int kx = -2; kx <= 2; ++kx) {
      const int sample_x = x - kx;
      if ((sample_x & 1) != 0) {
        continue;
      }
      const int cx = min(max(sample_x >> 1, 0), coarse_width - 1);
      sum += 4.0f * PyramidWeight(kx) * PyramidWeight(ky) *
             Float4At(coarse)[uint(cy) * uint(coarse_width) + uint(cx)];
    }
  }
  return sum;
}

static int NextLevelExtent(int extent) { return max(1, (extent + 1) / 2); }

// A float as a uint in the same order, for the atomic range.
static uint OrderedKey(float value) {
  const uint bits = asuint(value);
  return (bits & 0x80000000u) != 0u ? ~bits : (bits | 0x80000000u);
}

static float OrderedValue(uint key) {
  return asfloat((key & 0x80000000u) != 0u ? (key & 0x7FFFFFFFu) : ~key);
}

// Whether a texel of the band level can give the four reference values gamma + i * step a tent
// above 0. The tent of the first value of the first pass extends below it, and of the last value
// of the last pass above it. The margin of 1 % of the step keeps a texel whose rounded tent is
// above 0 inside. A texel of the upper band level is a mean of texels of the band level, so its
// value is inside the same range.
static bool RangeActive(uint low, uint high, float gamma, float step, uint flags) {
  const float lowest = OrderedValue(low);
  const float highest = OrderedValue(high);
  const float margin  = 1.01f * step;
  const bool  below   = (flags & kFirstPass) == 0u && highest <= gamma - margin;
  const bool  above   = (flags & kLastPass) == 0u && lowest >= gamma + 3.0f * step + margin;
  return !(below || above);
}

static bool PassActive(uint64_t range, float gamma, float step, uint flags) {
  uint* keys = (uint*)range;
  return RangeActive(keys[0], keys[1], gamma, step, flags);
}

static float SmoothStep(float edge0, float edge1, float value) {
  const float t = clamp((value - edge0) / max(edge1 - edge0, 1.0e-12f), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

[shader("compute")]
[numthreads(16, 16, 1)]
void clarity_signal(uint3 id: SV_DispatchThreadID, uniform ClaritySignalPushConstants push) {
  if (id.x >= push.width || id.y >= push.height) {
    return;
  }
  const float4 value = SceneAt(push.source, source_image, int2(id.xy), push.width, push.height);
  PyramidFloatAt(push.output)[id.y * push.width + id.x] = SignalOf(value.xyz, push.signal);
  if (id.x == 0u && id.y == 0u) {
    uint* keys = (uint*)push.range;
    keys[0]    = 0xFFFFFFFFu;
    keys[1]    = 0u;
  }
}

groupshared uint range_low;
groupshared uint range_high;

[shader("compute")]
[numthreads(16, 16, 1)]
void clarity_range(uint3 id: SV_DispatchThreadID, uint3 local: SV_GroupThreadID,
                   uniform ClarityRangePushConstants push) {
  const bool first = local.x == 0u && local.y == 0u;
  if (first) {
    range_low  = 0xFFFFFFFFu;
    range_high = 0u;
  }
  GroupMemoryBarrierWithGroupSync();
  if (int(id.x) < push.width && int(id.y) < push.height) {
    const uint key = OrderedKey(PyramidFloatAt(push.guide)[id.y * uint(push.width) + id.x]);
    // Include the matching 8 x 8 upper guide. Its border also samples outside this group.
    uint other = key;
    if (((id.x | id.y) & 1u) == 0u) {
      const uint upper = (id.y / 2u) * uint(NextLevelExtent(push.width)) + id.x / 2u;
      other = OrderedKey(PyramidFloatAt(push.guide_upper)[upper]);
    }
    InterlockedMin(range_low, min(key, other));
    InterlockedMax(range_high, max(key, other));
  }
  GroupMemoryBarrierWithGroupSync();
  if (first) {
    uint* keys = (uint*)push.range;
    InterlockedMin(keys[0], range_low);
    InterlockedMax(keys[1], range_high);
    const uint tile = 1u + (id.y / 16u) * ((uint(push.width) + 15u) / 16u) + id.x / 16u;
    keys[tile * 2u] = range_low;
    keys[tile * 2u + 1u] = range_high;
  }
}

// Linear reference interpolation with the endpoint weights extended beyond the range.
static float4 ReferenceWeights(float g, float4 gammas, float step, uint flags) {
  const float4 offset = (g - gammas) / step;
  float4       tent   = max(1.0f - abs(offset), float4(0.0f));
  if ((flags & kFirstPass) != 0u && offset.x <= 0.0f) {
    tent.x = 1.0f;
  }
  if ((flags & kLastPass) != 0u && offset.w >= 0.0f) {
    tent.w = 1.0f;
  }
  return tent;
}

// Level 2 of the pyramids of f(L - gamma_i). A workgroup makes 8 x 8 texels of level 2: it remaps
// its 41 x 41 texels of L once into shared memory (four exponentials each), filters them to the
// 19 x 19 texels of level 1 that the level-2 filter reads, and filters those. A level-1 texel
// outside the plane takes the value of the nearest edge texel, and a level-0 read outside the
// plane the nearest edge texel, as for two separate level-down passes. The level-1 plane is
// written only when output_level1 is set; each workgroup writes its 16 x 16 inner texels.
// The one tile holds all three stages, inside the 32 KiB of shared memory of Apple GPUs
// (MoltenVK): the 41 x 41 remapped texels, then the 41 x 19 row sums at its start, then the
// 19 x 19 level-1 texels after the row sums.
static const int kRemapOut       = 8;
static const int kRemapMid       = 2 * kRemapOut + 3;
static const int kRemapIn        = 2 * kRemapMid + 3;
static const int kRemapLane      = 16 * 16;
static const int kRemapRows      = kRemapIn * kRemapMid;
static const int kRemapRowsLanes = (kRemapRows + kRemapLane - 1) / kRemapLane;
static const int kRemapLevel1    = kRemapRows;
groupshared float4 remap_tile[kRemapIn * kRemapIn];

[shader("compute")]
[numthreads(16, 16, 1)]
void clarity_remap_down(uint3 group: SV_GroupID, uint3 local: SV_GroupThreadID,
                        uniform ClarityRemapDownPushConstants push) {
  if (!PassActive(push.range, push.gamma, push.gamma_step, push.flags)) {
    return;
  }
  // A group writes a 32 x 32 source area. At band 0 its level-2 samples can reach
  // guide texels six pixels away (expand and guide reduction). At band 1 the extra
  // reduction to level 3 extends the reach to ten band texels. One surrounding ring
  // of 16 x 16 guide groups covers both, including the upper guide's filter support.
  if (push.band_level <= 1u) {
    const int span = 2 >> push.band_level;
    const int cols = ((span == 2 ? push.src_width : push.level1_width) + 15) / 16;
    const int rows = ((span == 2 ? push.src_height : push.level1_height) + 15) / 16;
    const int2 start = int2(group.xy) * span;
    uint* keys = (uint*)push.range;
    uint low = 0xFFFFFFFFu;
    uint high = 0u;
    for (int y = max(0, start.y - 1); y < min(rows, start.y + span + 1); ++y) {
      for (int x = max(0, start.x - 1); x < min(cols, start.x + span + 1); ++x) {
        const int idx = 2 * (1 + y * cols + x);
        low = min(low, keys[idx]);
        high = max(high, keys[idx + 1]);
      }
    }
    if (!RangeActive(low, high, push.gamma, push.gamma_step, push.flags)) {
      // The next reduction reads level 2 even where its result has zero weight.
      const int2 dst = int2(group.xy) * kRemapOut + int2(local.xy);
      if (all(local.xy < uint(kRemapOut)) && dst.x < push.dst_width && dst.y < push.dst_height) {
        Float4At(push.output)[uint(dst.y) * uint(push.dst_width) + uint(dst.x)] = float4(0.0f);
      }
      return;
    }
  }
  const int    invocation = int(local.y) * 16 + int(local.x);
  const int    origin1_x  = int(group.x) * 2 * kRemapOut - 2;
  const int    origin1_y  = int(group.y) * 2 * kRemapOut - 2;
  const int    origin0_x  = 2 * origin1_x - 2;
  const int    origin0_y  = 2 * origin1_y - 2;
  const float4 gammas     = push.gamma + push.gamma_step * float4(0.0f, 1.0f, 2.0f, 3.0f);
  for (int i = invocation; i < kRemapIn * kRemapIn; i += kRemapLane) {
    const float l = PyramidPlaneRead(push.source, origin0_x + i % kRemapIn,
                                     origin0_y + i / kRemapIn, push.src_width, push.src_height);
    remap_tile[i] = RemapCorrection4(l, gammas, push.gain, push.inv_two_sigma_sq);
  }
  GroupMemoryBarrierWithGroupSync();
  // Level 1, rows: tile column c is level-1 column origin1_x + c, clamped to the plane. The sums
  // stay in registers until every thread has read the remapped texels.
  float4 rows[kRemapRowsLanes];
  [unroll]
  for (int lane = 0; lane < kRemapRowsLanes; ++lane) {
    const int i = invocation + lane * kRemapLane;
    float4    sum = float4(0.0f);
    if (i < kRemapRows) {
      const int c  = i % kRemapMid;
      const int ty = i / kRemapMid;
      const int cx = clamp(origin1_x + c, 0, push.level1_width - 1) - origin1_x;
      for (int k = -2; k <= 2; ++k) {
        sum += PyramidWeight(k) * remap_tile[ty * kRemapIn + 2 * cx + 2 + k];
      }
    }
    rows[lane] = sum;
  }
  GroupMemoryBarrierWithGroupSync();
  [unroll]
  for (int lane = 0; lane < kRemapRowsLanes; ++lane) {
    const int i = invocation + lane * kRemapLane;
    if (i < kRemapRows) {
      remap_tile[i] = rows[lane];
    }
  }
  GroupMemoryBarrierWithGroupSync();
  // Level 1, columns, after the row sums (row stride kRemapMid).
  for (int i = invocation; i < kRemapMid * kRemapMid; i += kRemapLane) {
    const int c  = i % kRemapMid;
    const int r  = i / kRemapMid;
    const int cy = clamp(origin1_y + r, 0, push.level1_height - 1) - origin1_y;
    float4    sum = float4(0.0f);
    for (int k = -2; k <= 2; ++k) {
      sum += PyramidWeight(k) * remap_tile[(2 * cy + 2 + k) * kRemapMid + c];
    }
    remap_tile[kRemapLevel1 + i] = sum;
  }
  GroupMemoryBarrierWithGroupSync();
  if (push.output_level1 != 0u) {
    const int x1 = int(group.x) * 2 * kRemapOut + int(local.x);
    const int y1 = int(group.y) * 2 * kRemapOut + int(local.y);
    if (x1 < push.level1_width && y1 < push.level1_height) {
      const uint index = uint(y1) * uint(push.level1_width) + uint(x1);
      const float4 value =
          remap_tile[kRemapLevel1 + (int(local.y) + 2) * kRemapMid + int(local.x) + 2];
      if (push.band_level == 1u) {
        const float g = PyramidFloatAt(push.guide_level1)[index];
        PyramidFloatAt(push.output_level1)[index] =
            dot(ReferenceWeights(g, gammas, push.gamma_step, push.flags), value);
      } else {
        Float4At(push.output_level1)[index] = value;
      }
    }
  }
  if (int(local.x) >= kRemapOut || int(local.y) >= kRemapOut) {
    return;
  }
  const int x = int(group.x) * kRemapOut + int(local.x);
  const int y = int(group.y) * kRemapOut + int(local.y);
  if (x >= push.dst_width || y >= push.dst_height) {
    return;
  }
  float4 sum = float4(0.0f);
  for (int ky = -2; ky <= 2; ++ky) {
    for (int kx = -2; kx <= 2; ++kx) {
      sum += PyramidWeight(kx) * PyramidWeight(ky) *
             remap_tile[kRemapLevel1 + (2 * int(local.y) + 2 + ky) * kRemapMid +
                        2 * int(local.x) + 2 + kx];
    }
  }
  Float4At(push.output)[uint(y) * uint(push.dst_width) + uint(x)] = sum;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void clarity_down(uint3 id: SV_DispatchThreadID, uniform ClarityDownPushConstants push) {
  const int x = int(id.x);
  const int y = int(id.y);
  if (x >= push.dst_width || y >= push.dst_height ||
      !PassActive(push.range, push.gamma, push.gamma_step, push.flags)) {
    return;
  }
  float4 sum = float4(0.0f);
  for (int ky = -2; ky <= 2; ++ky) {
    for (int kx = -2; kx <= 2; ++kx) {
      sum += PyramidWeight(kx) * PyramidWeight(ky) *
             Plane4Read(push.source, x * 2 + kx, y * 2 + ky, push.src_width, push.src_height);
    }
  }
  Float4At(push.output)[uint(y) * uint(push.dst_width) + uint(x)] = sum;
}

// The Laplacians of f(L - gamma_i) at one texel of a band level, each times the tent weight of
// gamma_i at the Gaussian value g of the texel, summed, and times the level weight, the midtone
// weight, and the fade near black; written with kAssign (the first pass), else added. The tent
// of the first and the last reference value extends beyond them, so the weights of each texel sum
// to 1.
static void AccumulateTexel(uint64_t fine, uint64_t coarse, uint64_t guide, uint64_t output,
                            int width, int height, int coarse_width, int coarse_height, int x, int y,
                            float level_weight, ClarityAccumulatePushConstants push) {
  const uint   index  = uint(y) * uint(width) + uint(x);
  const float  g      = PyramidFloatAt(guide)[index];
  const float4 gammas = push.gamma + push.gamma_step * float4(0.0f, 1.0f, 2.0f, 3.0f);
  const float4 tent   = ReferenceWeights(g, gammas, push.gamma_step, push.flags);
  const bool   assign = (push.flags & kAssign) != 0u;
  if (level_weight == 0.0f || all(tent <= 0.0f)) {
    if (assign) {
      PyramidFloatAt(output)[index] = 0.0f;
    }
    return;
  }
  float fine_value;
  if ((push.flags & kInterpolatedFine) != 0u && fine == push.fine) {
    fine_value = PyramidFloatAt(fine)[index];
  } else {
    const float4 remap = fine != 0u ? Float4At(fine)[index]
                                    : RemapCorrection4(g, gammas, push.gain, push.inv_two_sigma_sq);
    fine_value = dot(tent, remap);
  }
  const float laplacian =
      fine_value - dot(tent, Pyramid4Expand(coarse, coarse_width, coarse_height, x, y));
  const float bell = exp(-(g - push.midtone_center) * (g - push.midtone_center) *
                         push.inv_two_width_sq);
  float weight = level_weight * (1.0f - push.midtone_emphasis + push.midtone_emphasis * bell);
  if ((push.flags & kBlackFade) != 0u) {
    weight *= SmoothStep(push.black_fade_low, push.black_fade_high, g);
  }
  // Across a step, opposite sides of the six-texel span stay different even on the
  // plateaus where the Laplacian would draw a rim. Texture peaks have similar flanks.
  // At protection 75 the contour width is 1.19 / sqrt(14) = 0.32 stops.
  const float2 left = float2(PyramidPlaneRead(guide, x - 3, y, width, height),
                             PyramidPlaneRead(guide, x, y - 3, width, height));
  const float2 right = float2(PyramidPlaneRead(guide, x + 3, y, width, height),
                              PyramidPlaneRead(guide, x, y + 3, width, height));
  const float2 slope = right - left;
  const float slope_sq = dot(slope, slope);
  weight *= exp(-14.0f * slope_sq * push.inv_two_sigma_sq);
  if (push.gain > 0.0f) {
    // Favor peaks and troughs over sustained slopes. A floor of (0.05 sigma_r)^2
    // preserves low-contrast detail and keeps the ratio defined on a flat field.
    const float2 curvature = (left - g) + (right - g);
    const float relief = dot(curvature, curvature) * push.inv_two_sigma_sq + 0.00125f;
    weight *= relief * rcp(relief + slope_sq * push.inv_two_sigma_sq);
  }
  const float contribution = weight * laplacian;
  if (assign) {
    PyramidFloatAt(output)[index] = contribution;
  } else {
    PyramidFloatAt(output)[index] += contribution;
  }
}

[shader("compute")]
[numthreads(16, 16, 1)]
void clarity_accumulate(uint3 id: SV_DispatchThreadID, uniform ClarityAccumulatePushConstants push) {
  const int x = int(id.x);
  const int y = int(id.y);
  if (x >= push.width || y >= push.height) {
    return;
  }
  const int upper_width   = NextLevelExtent(push.width);
  const int upper_height  = NextLevelExtent(push.height);
  // Each group covers the same area in both guides. Skip all reference math and
  // guide reads when neither level needs this pass. The first pass initializes both.
  const uint tile = 1u + (id.y / 16u) * ((uint(push.width) + 15u) / 16u) + id.x / 16u;
  // Pack upper work into the first eight columns and rows of each group.
  const int ux = (x / 16) * 8 + x % 16;
  const int uy = (y / 16) * 8 + y % 16;
  const bool upper = x % 16 < 8 && y % 16 < 8 && ux < upper_width && uy < upper_height;
  if (!PassActive(push.range + uint64_t(tile) * 8u, push.gamma, push.gamma_step, push.flags)) {
    if ((push.flags & kAssign) != 0u) {
      PyramidFloatAt(push.output)[id.y * uint(push.width) + id.x] = 0.0f;
      if (upper) {
        PyramidFloatAt(push.output_upper)[uint(uy) * uint(upper_width) + uint(ux)] = 0.0f;
      }
    }
    return;
  }
  AccumulateTexel(push.fine, push.middle, push.guide, push.output, push.width, push.height,
                  upper_width, upper_height, x, y, push.level_weight, push);
  if (upper) {
    AccumulateTexel(push.middle, push.coarse, push.guide_upper, push.output_upper, upper_width,
                    upper_height, NextLevelExtent(upper_width), NextLevelExtent(upper_height),
                    ux, uy, push.level_weight_upper, push);
  }
}

[shader("compute")]
[numthreads(16, 16, 1)]
void clarity_expand(uint3 id: SV_DispatchThreadID, uniform ClarityExpandPushConstants push) {
  const int x = int(id.x);
  const int y = int(id.y);
  if (x >= push.width || y >= push.height) {
    return;
  }
  PyramidFloatAt(push.output)[uint(y) * uint(push.width) + uint(x)] =
      PyramidExpand(push.coarse, push.coarse_width, push.coarse_height, x, y);
}

// The change of L at this pixel (the level-0 correction plus the expand of the level-1 one), as a
// luminance ratio of the linear AP1 (scene) or an equal change of the encoded channels (display).
// A scene pixel with no positive luminance stays as it is. Only this pixel of the source is read,
// so the destination may be the source.
[shader("compute")]
[numthreads(16, 16, 1)]
void clarity_apply(uint3 id: SV_DispatchThreadID, uniform ClarityApplyPushConstants push) {
  if (id.x >= push.width || id.y >= push.height) {
    return;
  }
  const int2   gid    = int2(id.xy);
  const float4 source = SceneAt(push.source, source_image, gid, push.width, push.height);
  float        change = 0.0f;
  if (push.fine != 0u) {
    change += PyramidFloatAt(push.fine)[id.y * push.width + id.x];
  }
  if (push.coarse != 0u) {
    change += PyramidExpand(push.coarse, push.coarse_width, push.coarse_height, gid.x, gid.y);
  }
  float4 adjusted = source;
  if (change != 0.0f) {
    if (push.signal == kSignalSceneAcescc) {
      const float3 linear_ap1 = AcesccToLinearAp1(source.xyz);
      const float  y          = dot(linear_ap1, kAp1Luminance);
      if (y > 0.0f) {
        const float ratio = exp2(clamp(change, -kMaxStops, kMaxStops));
        adjusted          = float4(LinearAp1ToAcescc(linear_ap1 * ratio), source.w);
      }
    } else {
      adjusted = float4(source.xyz + change, source.w);
    }
  }
  if (push.apply_mix != 0u) {
    const float4 original = SceneAt(push.mix_source, mix_image, gid, push.width, push.height);
    float        mix      = push.grade_mix;
    if (push.has_mask != 0u) {
      mix *= mask_image[id.xy];
    }
    mix      = clamp(mix, 0.0f, 1.0f);
    adjusted = float4(original.xyz + (adjusted.xyz - original.xyz) * mix, original.w);
  }
  if (push.destination != 0u) {
    Float4At(push.destination)[id.y * push.width + id.x] = adjusted;
  } else {
    destination_image[id.xy] = adjusted;
  }
}
