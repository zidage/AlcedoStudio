//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The kernel group clarity (#1493): Clarity of a Color Grade (an ACEScc scene image) and of the
// DRT/Post finish (a display-encoded image), a fast local Laplacian filter of one band of the
// luminance (ClarityPyramidPlan, edit/runtime/clarity_pyramid_plan.hpp). The names, the bindings,
// and the push constant layouts are in include/vulkan/vulkan_clarity_kernels.hpp. The levels of
// the pyramids go down with local_tone_pyr_down, and the two band levels join with
// local_tone_collapse (pyramid.slangh).
//
// clarity_signal: the detail signal L of each pixel into a plane.
// clarity_remap_down: level 1 of the pyramid of the remap correction f(L - g) for one reference
//   value g, from the plane of L.
// clarity_accumulate: the weighted Laplacian of one reference value, added to the correction of a
//   band level.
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

// ClaritySignalPushConstants: 32 bytes.
struct ClaritySignalPushConstants {
  uint64_t source;  // float4 row-major, or 0: source_image
  uint64_t output;  // the plane of L
  uint     width;
  uint     height;
  uint     signal;  // DetailSignal
  uint     pad;
};

// ClarityRemapDownPushConstants: 48 bytes.
struct ClarityRemapDownPushConstants {
  uint64_t source;  // the plane of L (level 0)
  uint64_t output;  // level 1 of the remap correction
  int      src_width;
  int      src_height;
  int      dst_width;
  int      dst_height;
  float    gamma;
  float    gain;
  float    inv_two_sigma_sq;  // 1 / (2 sigma_r^2)
  uint     pad;
};

// ClarityAccumulatePushConstants: 96 bytes.
struct ClarityAccumulatePushConstants {
  uint64_t fine;    // the remap correction at this level, or 0: f(guide - gamma) (level 0)
  uint64_t coarse;  // the remap correction one level up
  uint64_t guide;   // the Gaussian pyramid of L at this level
  uint64_t output;  // the correction of this level
  int      width;
  int      height;
  int      coarse_width;
  int      coarse_height;
  float    gamma;
  float    gamma_step;
  float    gain;
  float    inv_two_sigma_sq;
  float    level_weight;
  float    midtone_emphasis;
  float    midtone_center;
  float    inv_two_width_sq;  // 1 / (2 midtone_width^2)
  float    black_fade_low;
  float    black_fade_high;
  uint     flags;  // kFirstSample | kLastSample | kAssign | kBlackFade
  uint     pad;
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

static const uint kFirstSample = 1u;
static const uint kLastSample  = 2u;
static const uint kAssign      = 4u;
static const uint kBlackFade   = 8u;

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

// The remap correction of a difference d: gain * d near 0, back to 0 beyond sigma_r.
static float RemapCorrection(float d, float gain, float inv_two_sigma_sq) {
  return gain * d * exp(-d * d * inv_two_sigma_sq);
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
}

// Level 1 of the pyramid of f(L - gamma): the binomial filter of the remap correction of the
// level-0 texels around (2x, 2y).
[shader("compute")]
[numthreads(16, 16, 1)]
void clarity_remap_down(uint3 id: SV_DispatchThreadID, uniform ClarityRemapDownPushConstants push) {
  const int x = int(id.x);
  const int y = int(id.y);
  if (x >= push.dst_width || y >= push.dst_height) {
    return;
  }
  float sum = 0.0f;
  for (int ky = -2; ky <= 2; ++ky) {
    for (int kx = -2; kx <= 2; ++kx) {
      const float l =
          PyramidPlaneRead(push.source, x * 2 + kx, y * 2 + ky, push.src_width, push.src_height);
      sum += PyramidWeight(kx) * PyramidWeight(ky) *
             RemapCorrection(l - push.gamma, push.gain, push.inv_two_sigma_sq);
    }
  }
  PyramidFloatAt(push.output)[uint(y) * uint(push.dst_width) + uint(x)] = sum;
}

// The Laplacian of f(L - gamma) at this level, times the tent weight of gamma at the Gaussian
// value g of the texel, the level weight, the midtone weight, and the fade near black; written
// with kAssign (the first reference value), else added. The tent of the first and the last value
// extends beyond them, so the weights of each texel sum to 1.
[shader("compute")]
[numthreads(16, 16, 1)]
void clarity_accumulate(uint3 id: SV_DispatchThreadID, uniform ClarityAccumulatePushConstants push) {
  const int x = int(id.x);
  const int y = int(id.y);
  if (x >= push.width || y >= push.height) {
    return;
  }
  const uint  index  = uint(y) * uint(push.width) + uint(x);
  const float g      = PyramidFloatAt(push.guide)[index];
  const float offset = (g - push.gamma) / push.gamma_step;
  float       tent   = max(1.0f - abs(offset), 0.0f);
  if (((push.flags & kFirstSample) != 0u && offset <= 0.0f) ||
      ((push.flags & kLastSample) != 0u && offset >= 0.0f)) {
    tent = 1.0f;
  }
  const bool assign = (push.flags & kAssign) != 0u;
  if (tent <= 0.0f) {
    if (assign) {
      PyramidFloatAt(push.output)[index] = 0.0f;
    }
    return;
  }
  const float fine = push.fine != 0u
                         ? PyramidFloatAt(push.fine)[index]
                         : RemapCorrection(g - push.gamma, push.gain, push.inv_two_sigma_sq);
  const float laplacian =
      fine - PyramidExpand(push.coarse, push.coarse_width, push.coarse_height, x, y);
  const float bell  = exp(-(g - push.midtone_center) * (g - push.midtone_center) *
                          push.inv_two_width_sq);
  float weight      = push.level_weight * (1.0f - push.midtone_emphasis + push.midtone_emphasis * bell);
  if ((push.flags & kBlackFade) != 0u) {
    weight *= SmoothStep(push.black_fade_low, push.black_fade_high, g);
  }
  const float contribution = tent * weight * laplacian;
  if (assign) {
    PyramidFloatAt(push.output)[index] = contribution;
  } else {
    PyramidFloatAt(push.output)[index] += contribution;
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
