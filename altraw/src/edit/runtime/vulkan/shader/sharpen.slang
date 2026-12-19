//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The kernel group sharpen (#1492): Sharpen of a Color Grade (an ACEScc scene image) and of the
// DRT/Post finish (a display-encoded image). The names, the bindings, and the push constant
// layouts are in include/vulkan/vulkan_sharpen_kernels.hpp; the parameters are
// GradeNeighborParams (adjustment_runtime.hpp, 312 bytes), read by address arithmetic.
//
// The detail signal L is the luminance in stops from 0.18 (log2 of the AP1 luminance of the
// decoded ACEScc) or the BT.709 luma of the display encoding. Two Gaussian low-pass levels give two
// bands: fine = L - G(sigma / 2) and coarse = G(sigma / 2) - G(sigma). Detail weighs them; a
// smooth onset above Threshold, an edge mask, and a fade near black weigh the change; a positive
// change is limited near the local extrema of L. The change of L becomes a luminance ratio of the
// linear AP1 (scene) or an equal change of the encoded channels (display).
//
// sharpen_blur_h: the horizontal Gaussian sums of L at both sigmas and the horizontal extrema of L,
//   one 256-pixel row segment for each workgroup.
// sharpen_apply: the vertical sums for an 8 x 8 tile and its apron of 2 pixels, the bands, the
//   weights, the composition, and the optional (masked) mix.

#include "color/color_encoding_math.h"
#include "oklab.slangh"

[[vk::binding(0, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> source_image;
[[vk::binding(1, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> destination_image;
[[vk::binding(2, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> mix_image;
[[vk::binding(3, 0)]] [vk::image_format("r8")] RWTexture2D<float> mask_image;

// SharpenBlurPushConstants: 32 bytes.
struct SharpenBlurPushConstants {
  uint64_t params;      // GradeNeighborParams
  uint64_t source;      // float4 row-major, or 0: source_image
  uint64_t horizontal;  // SharpenRow row-major
  uint     width;
  uint     height;
};

// SharpenApplyPushConstants: 64 bytes.
struct SharpenApplyPushConstants {
  uint64_t params;       // GradeNeighborParams
  uint64_t source;       // float4 row-major, or 0: source_image
  uint64_t horizontal;   // SharpenRow row-major
  uint64_t destination;  // float4 row-major, or 0: destination_image
  uint64_t mix_source;   // float4 row-major, or 0: mix_image
  uint     width;
  uint     height;
  uint     apply_mix;  // 0: no mix; 1: the mix with the mix source
  uint     has_mask;   // 1: the mix is multiplied by mask_image
  float    grade_mix;
  uint     pad;
};

// The horizontal result of one pixel: the sums of L at sigma / 2 and sigma, and the extrema of L
// in the extrema window as two halves (low 16 bits: the minimum).
struct SharpenRow {
  float fine;
  float coarse;
  uint  extrema;
};

// Byte layout of GradeNeighborParams.
static const uint kRadiusOffset      = 4u;
static const uint kAmountOffset      = 12u;
static const uint kThresholdOffset   = 16u;
static const uint kSigmaOffset       = 280u;
static const uint kDetailOffset      = 300u;
static const uint kEdgeMaskingOffset = 304u;
static const uint kSignalOffset      = 308u;

static const uint kSignalSceneAcescc = 1u;

// kSharpenMaxSupport and kSharpenApron of adjustment_runtime.hpp.
static const int  kMaxSupport = 256;
static const int  kApron      = 2;
static const uint kRowGroup   = 256u;
static const uint kTileEdge   = 8u;
static const uint kTileSpan   = kTileEdge + 2u * uint(kApron);
static const uint kTileCount  = kTileSpan * kTileSpan;

// Scene signal: stops of the AP1 luminance from 0.18, with a floor 16 stops below 1.
static const float3 kAp1Luminance     = float3(0.272229f, 0.674082f, 0.053689f);
static const float3 kRec709Luma       = float3(0.2126f, 0.7152f, 0.0722f);
static const float  kSceneFloor       = 1.52587890625e-05f;  // 2^-16
static const float  kSceneStopsToUnit = 1.0f / 6.0f;         // threshold units for one stop
// The edge contrast that starts and completes the edge mask, in threshold units.
static const float  kEdgeContrastLow  = 0.004f;
static const float  kEdgeContrastHigh = 0.02f;
// A positive change may leave the local extrema by this part of their range.
static const float  kOvershootAllowance = 0.25f;
// The largest change of the scene luminance: 4 stops either way.
static const float  kMaxStops = 4.0f;

static uint  ParamUint(uint64_t params, uint offset) { return *((uint*)(params + offset)); }
static float ParamFloat(uint64_t params, uint offset) { return *((float*)(params + offset)); }

static float4* Float4At(uint64_t address) { return (float4*)address; }

// A SharpenRow is read and written as three 32-bit words. The Intel graphics compiler (igc64,
// driver 101.7092) crashes in vkCreateComputePipelines on a load or a store of the whole 12-byte
// struct through a device address.
static uint* RowWordsAt(uint64_t address, uint index) {
  return (uint*)(address + 12u * uint64_t(index));
}

static SharpenRow LoadRow(uint64_t address, uint index) {
  uint*      words = RowWordsAt(address, index);
  SharpenRow row;
  row.fine    = asfloat(words[0]);
  row.coarse  = asfloat(words[1]);
  row.extrema = words[2];
  return row;
}

static uint LoadRowExtrema(uint64_t address, uint index) { return RowWordsAt(address, index)[2]; }

static void StoreRow(uint64_t address, uint index, SharpenRow row) {
  uint* words = RowWordsAt(address, index);
  words[0]    = asuint(row.fine);
  words[1]    = asuint(row.coarse);
  words[2]    = row.extrema;
}

static float4 SceneAt(uint64_t buffer, RWTexture2D<float4> image, int2 coord, uint width,
                      uint height) {
  const uint x = uint(clamp(coord.x, 0, int(width) - 1));
  const uint y = uint(clamp(coord.y, 0, int(height) - 1));
  if (buffer != 0u) {
    return Float4At(buffer)[y * width + x];
  }
  return image[uint2(x, y)];
}

// The detail signal of one pixel.
static float SignalOf(float3 rgb, uint signal) {
  if (signal == kSignalSceneAcescc) {
    const float y = dot(AcesccToLinearAp1(rgb), kAp1Luminance);
    return log2(max(y, kSceneFloor) / 0.18f);
  }
  return dot(rgb, kRec709Luma);
}

static float GaussianWeight(int tap, float sigma) {
  if (!(sigma > 1.0e-4f)) {
    return tap == 0 ? 1.0f : 0.0f;
  }
  const float t = float(tap);
  return exp(-(t * t) / (2.0f * sigma * sigma));
}

// The window of the local extrema: the coarse sigma, inside the support.
static int ExtremaRadius(float sigma, int radius) {
  return clamp(int(ceil(sigma)), 1, radius);
}

static float SmoothStep(float edge0, float edge1, float value) {
  const float t = clamp((value - edge0) / max(edge1 - edge0, 1.0e-12f), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

// The binary16 bits of @p value, rounded to nearest, with plain integer operations: the half
// intrinsics declare the Float16 and Int16 capabilities, which a device need not have. A value
// below 2^-14 becomes 0; the extrema of the detail signal stay far inside the range.
static uint HalfBits(float value) {
  const uint bits     = asuint(value);
  const uint sign     = (bits >> 16u) & 0x8000u;
  const int  exponent = int((bits >> 23u) & 0xffu) - 112;
  if (exponent <= 0) {
    return sign;
  }
  if (exponent >= 31) {
    return sign | 0x7bffu;
  }
  return sign | ((uint(exponent) << 10u) + (((bits & 0x7fffffu) + 0x1000u) >> 13u));
}

static float HalfValue(uint half) {
  const uint sign     = (half & 0x8000u) << 16u;
  const uint exponent = (half >> 10u) & 0x1fu;
  if (exponent == 0u) {
    return asfloat(sign);
  }
  return asfloat(sign | ((exponent + 112u) << 23u) | ((half & 0x3ffu) << 13u));
}

// x beyond a limit, compressed to below @p allowance.
static float SoftExcess(float x, float allowance) {
  return allowance > 0.0f ? allowance * x / (allowance + x) : 0.0f;
}

groupshared float row_tile[kRowGroup + 2u * uint(kMaxSupport)];
groupshared float row_fine_weights[kMaxSupport + 1];
groupshared float row_coarse_weights[kMaxSupport + 1];

[shader("compute")]
[numthreads(256, 1, 1)]
void sharpen_blur_h(uint3 group: SV_GroupID, uint3 local_id: SV_GroupThreadID,
                    uniform SharpenBlurPushConstants push) {
  const int   radius  = int(ParamUint(push.params, kRadiusOffset));
  const float sigma   = ParamFloat(push.params, kSigmaOffset);
  const uint  signal  = ParamUint(push.params, kSignalOffset);
  const int   y       = int(group.y);
  const int   x0      = int(group.x * kRowGroup);
  const int   span    = int(kRowGroup) + 2 * radius;
  for (int i = int(local_id.x); i < span; i += int(kRowGroup)) {
    const float4 value = SceneAt(push.source, source_image, int2(x0 - radius + i, y), push.width,
                                 push.height);
    row_tile[i]        = SignalOf(value.xyz, signal);
  }
  for (int t = int(local_id.x); t <= radius; t += int(kRowGroup)) {
    row_fine_weights[t]   = GaussianWeight(t, 0.5f * sigma);
    row_coarse_weights[t] = GaussianWeight(t, sigma);
  }
  GroupMemoryBarrierWithGroupSync();
  const int x = x0 + int(local_id.x);
  if (x >= int(push.width) || y >= int(push.height)) {
    return;
  }
  const int center = int(local_id.x) + radius;
  float2    sum    = float2(row_tile[center], row_tile[center]);
  float2    norm   = float2(1.0f, 1.0f);
  for (int t = 1; t <= radius; ++t) {
    const float  pair   = row_tile[center - t] + row_tile[center + t];
    const float2 weight = float2(row_fine_weights[t], row_coarse_weights[t]);
    sum += weight * pair;
    norm += 2.0f * weight;
  }
  const int extrema_radius = ExtremaRadius(sigma, radius);
  float     low            = row_tile[center];
  float     high           = low;
  for (int t = -extrema_radius; t <= extrema_radius; ++t) {
    low  = min(low, row_tile[center + t]);
    high = max(high, row_tile[center + t]);
  }
  SharpenRow row;
  row.fine    = sum.x / norm.x;
  row.coarse  = sum.y / norm.y;
  row.extrema = HalfBits(low) | (HalfBits(high) << 16u);
  StoreRow(push.horizontal, uint(y) * push.width + uint(x), row);
}

groupshared float2 smooth_tile[kTileCount];
groupshared float  apply_fine_weights[kMaxSupport + 1];
groupshared float  apply_coarse_weights[kMaxSupport + 1];

static float FineAt(int center, int dx, int dy) {
  return smooth_tile[center + dy * int(kTileSpan) + dx].x;
}

// The edge mask: the coherence of the gradients of the fine level in the 3 x 3 window, times a
// smooth onset of the contrast across half a sigma.
static float EdgeWeight(int center, float sigma, float unit) {
  float jxx = 0.0f;
  float jxy = 0.0f;
  float jyy = 0.0f;
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      const int   at = center + dy * int(kTileSpan) + dx;
      const float gx = 0.5f * (FineAt(at, 1, 0) - FineAt(at, -1, 0));
      const float gy = 0.5f * (FineAt(at, 0, 1) - FineAt(at, 0, -1));
      jxx += gx * gx;
      jxy += gx * gy;
      jyy += gy * gy;
    }
  }
  const float trace      = jxx + jyy;
  const float spread     = sqrt((jxx - jyy) * (jxx - jyy) + 4.0f * jxy * jxy);
  const float coherence  = (spread * spread) / (trace * trace + 1.0e-20f);
  const float dominant   = 0.5f * (trace + spread) / 9.0f;
  const float contrast   = sqrt(max(dominant, 0.0f)) * max(0.5f * sigma, 1.0f) * unit;
  return coherence * SmoothStep(kEdgeContrastLow, kEdgeContrastHigh, contrast);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void sharpen_apply(uint3 id: SV_DispatchThreadID, uint3 group: SV_GroupID,
                   uint3 local_id: SV_GroupThreadID, uniform SharpenApplyPushConstants push) {
  const int   radius      = int(ParamUint(push.params, kRadiusOffset));
  const float sigma       = ParamFloat(push.params, kSigmaOffset);
  const uint  signal      = ParamUint(push.params, kSignalOffset);
  const uint  local_index = local_id.y * kTileEdge + local_id.x;
  for (int t = int(local_index); t <= radius; t += int(kTileEdge * kTileEdge)) {
    apply_fine_weights[t]   = GaussianWeight(t, 0.5f * sigma);
    apply_coarse_weights[t] = GaussianWeight(t, sigma);
  }
  GroupMemoryBarrierWithGroupSync();
  for (uint index = local_index; index < kTileCount; index += kTileEdge * kTileEdge) {
    const int x   = clamp(int(group.x * kTileEdge + index % kTileSpan) - kApron, 0,
                          int(push.width) - 1);
    const int y   = clamp(int(group.y * kTileEdge + index / kTileSpan) - kApron, 0,
                          int(push.height) - 1);
    const SharpenRow center = LoadRow(push.horizontal, uint(y) * push.width + uint(x));
    float2           sum    = float2(center.fine, center.coarse);
    float2           norm   = float2(1.0f, 1.0f);
    for (int t = 1; t <= radius; ++t) {
      const SharpenRow above  = LoadRow(push.horizontal, uint(max(y - t, 0)) * push.width + uint(x));
      const SharpenRow below  =
          LoadRow(push.horizontal, uint(min(y + t, int(push.height) - 1)) * push.width + uint(x));
      const float2     weight = float2(apply_fine_weights[t], apply_coarse_weights[t]);
      sum += weight * float2(above.fine + below.fine, above.coarse + below.coarse);
      norm += 2.0f * weight;
    }
    smooth_tile[index] = sum / norm;
  }
  GroupMemoryBarrierWithGroupSync();
  if (id.x >= push.width || id.y >= push.height) {
    return;
  }
  const int2   gid    = int2(id.xy);
  const float4 source = SceneAt(push.source, source_image, gid, push.width, push.height);
  const int    center = int((local_id.y + uint(kApron)) * kTileSpan + local_id.x + uint(kApron));
  // Only this pixel of the source is read here, so the destination may be the source.
  const float  luma   = SignalOf(source.xyz, signal);
  const float  fine   = smooth_tile[center].x;
  const float  coarse = smooth_tile[center].y;

  const float amount       = ParamFloat(push.params, kAmountOffset);
  const float threshold    = ParamFloat(push.params, kThresholdOffset);
  const float detail       = ParamFloat(push.params, kDetailOffset);
  const float edge_masking = ParamFloat(push.params, kEdgeMaskingOffset);
  const bool  scene        = signal == kSignalSceneAcescc;
  const float unit         = scene ? kSceneStopsToUnit : 1.0f;

  // Both band weights stay at most 1, so a negative amount of -1 at most reaches the coarse level:
  // it removes detail and never reverses an edge.
  const float band = min(1.0f, 2.0f * detail) * (luma - fine) +
                     min(1.0f, 2.0f - 2.0f * detail) * (fine - coarse);
  float weight = 1.0f;
  if (threshold > 0.0f) {
    weight *= SmoothStep(threshold, 2.0f * threshold, abs(band) * unit);
  }
  if (edge_masking > 0.0f) {
    weight *= lerp(1.0f, EdgeWeight(center, sigma, unit), edge_masking);
  }
  if (scene) {
    weight *= SmoothStep(-12.0f, -9.0f, luma);
  }
  float change = amount * band * weight;
  if (amount > 0.0f && change != 0.0f) {
    const int extrema_radius = ExtremaRadius(sigma, radius);
    float     low            = luma;
    float     high           = luma;
    for (int t = -extrema_radius; t <= extrema_radius; ++t) {
      const int  y   = clamp(gid.y + t, 0, int(push.height) - 1);
      const uint row = LoadRowExtrema(push.horizontal, uint(y) * push.width + id.x);
      low            = min(low, HalfValue(row & 0xffffu));
      high           = max(high, HalfValue(row >> 16u));
    }
    const float allowance = kOvershootAllowance * (high - low);
    float       target    = luma + change;
    if (target > high) {
      target = high + SoftExcess(target - high, allowance);
    } else if (target < low) {
      target = low - SoftExcess(low - target, allowance);
    }
    change = target - luma;
  }

  float4 adjusted = source;
  if (change != 0.0f) {
    if (scene) {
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
