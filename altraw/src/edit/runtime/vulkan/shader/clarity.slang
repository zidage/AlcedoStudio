//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The kernel group clarity (#1493, #1530): Clarity of a Color Grade (an ACEScc scene image) and of
// the DRT/Post finish (a display-encoded image), a countershading of the light-and-shadow band of
// the luminance (ClarityPyramidPlan, edit/runtime/clarity_pyramid_plan.hpp). The names, the
// bindings, and the push constant layouts are in include/vulkan/vulkan_clarity_kernels.hpp. The
// levels of the Gaussian pyramid of L go down with local_tone_pyr_down (pyramid.slangh). B_l is
// the Laplacian level G_l - expand(G_{l+1}); a float2 plane holds two values of each texel.
//
// clarity_signal: the detail signal L of each pixel into a plane.
// clarity_band: at level k, the band sum S_k = w_k B_k + expand(S_{k+1}) and the activity
//   A_k = w_{k-1} down(|B_{k-1}|) + expand(A_{k+1}).
// clarity_gain: at the gain level, the gain map from the blurred activity, times the midtone
//   weight and the fade near black; keeps S.
// clarity_texture: sqrt|B_l| of a snap level, whose pooled mean is its texture level.
// clarity_expand: the expand of a plane.
// clarity_correct: the correction C of one level, from the level above, and the gain map.
// clarity_apply: the correction of level 0 at each pixel, the luminance ratio or the equal change
//   of the channels, and the optional (masked) mix.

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

// ClarityBandPushConstants: 72 bytes. Level k - 1 is `fine`, level k the output, level k + 1
// `coarse_guide` and `upper`.
struct ClarityBandPushConstants {
  uint64_t fine;          // G_{k-1}
  uint64_t guide;         // G_k
  uint64_t coarse_guide;  // G_{k+1}, or 0 when band_weight is 0
  uint64_t upper;         // float2 (S, A) of level k + 1, or 0 at the top
  uint64_t output;        // float2 (S, A) of level k
  int      fine_width;
  int      fine_height;
  int      width;
  int      height;
  int      coarse_width;
  int      coarse_height;
  float    band_weight;  // the band weight of level k
  float    pool_weight;  // the band weight of level k - 1
};

// ClarityGainPushConstants: 64 bytes.
struct ClarityGainPushConstants {
  uint64_t band;    // float2 (S, A) of the gain level
  uint64_t guide;   // G of the gain level
  uint64_t output;  // float2 (S, g) of the gain level
  int      width;
  int      height;
  float    gain_scale;
  float    gain_rate;
  float    midtone_emphasis;
  float    midtone_center;
  float    inv_two_width_sq;  // 1 / (2 midtone_width^2)
  float    black_fade_low;
  float    black_fade_high;
  uint     flags;  // kBlackFade
};

// ClarityTexturePushConstants: 40 bytes.
struct ClarityTexturePushConstants {
  uint64_t guide;         // G_l
  uint64_t coarse_guide;  // G_{l+1}
  uint64_t output;        // sqrt|B_l|
  int      width;
  int      height;
  int      coarse_width;
  int      coarse_height;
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

// ClarityCorrectPushConstants: 72 bytes. The output is level l; the guide, the coarse values, and
// the pooled texture are at level l + 1 except `guide`.
struct ClarityCorrectPushConstants {
  uint64_t guide;         // G_l
  uint64_t coarse_guide;  // G_{l+1}
  uint64_t coarse;        // float2 (S, g) with kFromBand, else (C, g), of level l + 1
  uint64_t pooled;        // the pooled sqrt|B_l| at level l + 1, or 0 without a snap weight
  uint64_t output;        // float2 (C, g) of level l
  int      width;
  int      height;
  int      coarse_width;
  int      coarse_height;
  float    band_weight;
  float    snap_weight;
  float    snap_ratio;
  uint     flags;  // kFromBand
};

// ClarityApplyPushConstants: 96 bytes. Level 0 is the image; the coarse values, the guide, and
// the pooled texture are at level 1.
struct ClarityApplyPushConstants {
  uint64_t source;        // float4 row-major, or 0: source_image
  uint64_t destination;   // float4 row-major, or 0: destination_image
  uint64_t mix_source;    // float4 row-major, or 0: mix_image
  uint64_t coarse;        // float2 (S, g) with kFromBand, else (C, g), of level 1
  uint64_t coarse_guide;  // G_1, or 0 when both weights are 0
  uint64_t pooled;        // the pooled sqrt|B_0| at level 1, or 0 without a snap weight
  uint     width;
  uint     height;
  int      coarse_width;
  int      coarse_height;
  uint     signal;     // DetailSignal
  uint     apply_mix;  // 0: no mix; 1: the mix with the mix source
  uint     has_mask;   // 1: the mix is multiplied by mask_image
  uint     flags;      // kFromBand
  float    grade_mix;
  float    band_weight;
  float    snap_weight;
  float    snap_ratio;
};

static const uint kSignalSceneAcescc = 1u;

static const uint kBlackFade = 1u;
static const uint kFromBand  = 2u;

static const float3 kAp1Luminance = float3(0.272229f, 0.674082f, 0.053689f);
static const float3 kRec709Luma   = float3(0.2126f, 0.7152f, 0.0722f);
static const float  kSceneFloor   = 1.52587890625e-05f;  // 2^-16, as for Sharpen
// The largest change of the scene luminance: 4 stops either way.
static const float  kMaxStops     = 4.0f;

static float4* Float4At(uint64_t address) { return (float4*)address; }
static float2* Float2At(uint64_t address) { return (float2*)address; }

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

static float2 Plane2Read(uint64_t plane, int x, int y, int width, int height) {
  x = min(max(x, 0), width - 1);
  y = min(max(y, 0), height - 1);
  return Float2At(plane)[uint(y) * uint(width) + uint(x)];
}

// PyramidExpand of a float2 plane.
static float2 Pyramid2Expand(uint64_t coarse, int coarse_width, int coarse_height, int x, int y) {
  float2 sum = float2(0.0f);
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
             Float2At(coarse)[uint(cy) * uint(coarse_width) + uint(cx)];
    }
  }
  return sum;
}

// The Laplacian of a level at (x, y): its Gaussian value less the expand of the level above.
static float LaplacianAt(uint64_t guide, int width, int height, uint64_t coarse_guide,
                         int coarse_width, int coarse_height, int x, int y) {
  return PyramidPlaneRead(guide, x, y, width, height) -
         PyramidExpand(coarse_guide, coarse_width, coarse_height, x, y);
}

static float SmoothStep(float edge0, float edge1, float value) {
  const float t = clamp((value - edge0) / max(edge1 - edge0, 1.0e-12f), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

// The part of b above `ratio` times the texture level: the square of the expanded pooled mean of
// sqrt|B|.
static float SnapPart(float b, float pooled_mean, float ratio) {
  const float limit = ratio * pooled_mean * pooled_mean;
  return sign(b) * max(abs(b) - limit, 0.0f);
}

// The correction of one texel from the expanded (S, g) or (C, g) of the level above and the band
// and snap terms of this level.
static float2 CorrectionOf(float2 coarse, float terms, uint flags) {
  if ((flags & kFromBand) != 0u) {
    return float2(coarse.y * (coarse.x + terms), coarse.y);
  }
  return float2(coarse.x + coarse.y * terms, coarse.y);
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

[shader("compute")]
[numthreads(16, 16, 1)]
void clarity_band(uint3 id: SV_DispatchThreadID, uniform ClarityBandPushConstants push) {
  const int x = int(id.x);
  const int y = int(id.y);
  if (x >= push.width || y >= push.height) {
    return;
  }
  float2 value = float2(0.0f);
  if (push.upper != 0u) {
    value = Pyramid2Expand(push.upper, push.coarse_width, push.coarse_height, x, y);
  }
  if (push.band_weight != 0.0f) {
    value.x += push.band_weight * LaplacianAt(push.guide, push.width, push.height,
                                              push.coarse_guide, push.coarse_width,
                                              push.coarse_height, x, y);
  }
  if (push.pool_weight != 0.0f) {
    // The level-k texel of down(|B_{k-1}|): the 5 x 5 binomial filter at the even texel.
    float pooled = 0.0f;
    for (int ky = -2; ky <= 2; ++ky) {
      for (int kx = -2; kx <= 2; ++kx) {
        const int fx = min(max(2 * x + kx, 0), push.fine_width - 1);
        const int fy = min(max(2 * y + ky, 0), push.fine_height - 1);
        pooled += PyramidWeight(kx) * PyramidWeight(ky) *
                  abs(LaplacianAt(push.fine, push.fine_width, push.fine_height, push.guide,
                                  push.width, push.height, fx, fy));
      }
    }
    value.y += push.pool_weight * pooled;
  }
  Float2At(push.output)[uint(y) * uint(push.width) + uint(x)] = value;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void clarity_gain(uint3 id: SV_DispatchThreadID, uniform ClarityGainPushConstants push) {
  const int x = int(id.x);
  const int y = int(id.y);
  if (x >= push.width || y >= push.height) {
    return;
  }
  float activity = 0.0f;
  for (int ky = -2; ky <= 2; ++ky) {
    for (int kx = -2; kx <= 2; ++kx) {
      activity += PyramidWeight(kx) * PyramidWeight(ky) *
                  Plane2Read(push.band, x + kx, y + ky, push.width, push.height).y;
    }
  }
  // g = gain_scale * tanh(r A) / A = gain_scale * r * tanh(u) / u with u = r A. Near 0,
  // tanh(u) / u = 1 - u^2 / 3; above 15, tanh(u) is 1 in float.
  const float u     = min(push.gain_rate * max(activity, 0.0f), 15.0f);
  const float ratio = u < 1.0e-3f ? 1.0f - u * u / 3.0f : tanh(u) / u;
  const float g     = PyramidFloatAt(push.guide)[uint(y) * uint(push.width) + uint(x)];
  const float bell  = exp(-(g - push.midtone_center) * (g - push.midtone_center) *
                          push.inv_two_width_sq);
  float       gain  = push.gain_scale * push.gain_rate * ratio *
                      (1.0f - push.midtone_emphasis + push.midtone_emphasis * bell);
  if ((push.flags & kBlackFade) != 0u) {
    gain *= SmoothStep(push.black_fade_low, push.black_fade_high, g);
  }
  const uint index = uint(y) * uint(push.width) + uint(x);
  Float2At(push.output)[index] = float2(Float2At(push.band)[index].x, gain);
}

[shader("compute")]
[numthreads(16, 16, 1)]
void clarity_texture(uint3 id: SV_DispatchThreadID, uniform ClarityTexturePushConstants push) {
  const int x = int(id.x);
  const int y = int(id.y);
  if (x >= push.width || y >= push.height) {
    return;
  }
  const float b = LaplacianAt(push.guide, push.width, push.height, push.coarse_guide,
                              push.coarse_width, push.coarse_height, x, y);
  PyramidFloatAt(push.output)[uint(y) * uint(push.width) + uint(x)] = sqrt(abs(b));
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

[shader("compute")]
[numthreads(16, 16, 1)]
void clarity_correct(uint3 id: SV_DispatchThreadID, uniform ClarityCorrectPushConstants push) {
  const int x = int(id.x);
  const int y = int(id.y);
  if (x >= push.width || y >= push.height) {
    return;
  }
  const float2 coarse = Pyramid2Expand(push.coarse, push.coarse_width, push.coarse_height, x, y);
  float        terms  = 0.0f;
  if (push.band_weight != 0.0f || push.snap_weight != 0.0f) {
    const float b = LaplacianAt(push.guide, push.width, push.height, push.coarse_guide,
                                push.coarse_width, push.coarse_height, x, y);
    terms = push.band_weight * b;
    if (push.snap_weight != 0.0f) {
      const float mean = PyramidExpand(push.pooled, push.coarse_width, push.coarse_height, x, y);
      terms += push.snap_weight * SnapPart(b, mean, push.snap_ratio);
    }
  }
  Float2At(push.output)[uint(y) * uint(push.width) + uint(x)] =
      CorrectionOf(coarse, terms, push.flags);
}

// The correction of level 0 at this pixel, as a luminance ratio of the linear AP1 (scene) or an
// equal change of the encoded channels (display). A scene pixel with no positive luminance stays
// as it is. Only this pixel of the source is read, so the destination may be the source.
[shader("compute")]
[numthreads(16, 16, 1)]
void clarity_apply(uint3 id: SV_DispatchThreadID, uniform ClarityApplyPushConstants push) {
  if (id.x >= push.width || id.y >= push.height) {
    return;
  }
  const int2   gid    = int2(id.xy);
  const float4 source = SceneAt(push.source, source_image, gid, push.width, push.height);
  const float2 coarse =
      Pyramid2Expand(push.coarse, push.coarse_width, push.coarse_height, gid.x, gid.y);
  float terms = 0.0f;
  if (push.band_weight != 0.0f || push.snap_weight != 0.0f) {
    // Level 0 of the signal is the signal of this pixel, as clarity_signal writes it.
    const float b = SignalOf(source.xyz, push.signal) -
                    PyramidExpand(push.coarse_guide, push.coarse_width, push.coarse_height, gid.x,
                                  gid.y);
    terms = push.band_weight * b;
    if (push.snap_weight != 0.0f) {
      const float mean =
          PyramidExpand(push.pooled, push.coarse_width, push.coarse_height, gid.x, gid.y);
      terms += push.snap_weight * SnapPart(b, mean, push.snap_ratio);
    }
  }
  const float change   = CorrectionOf(coarse, terms, push.flags).x;
  float4      adjusted = source;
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
