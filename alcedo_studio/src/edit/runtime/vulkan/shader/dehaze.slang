//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// Construct the transmission estimate from linear AP1. Raw patch minima locate atmospheric
// light. Minima normalized by that light estimate transmission.

[[vk::binding(0, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> scene_image;
[[vk::binding(1, 0)]] [vk::image_format("r8")] RWTexture2D<float> coverage_image;
[[vk::binding(2, 0)]] [vk::image_format("r32f")] RWTexture2D<float> scalar_input;
[[vk::binding(3, 0)]] [vk::image_format("r32f")] RWTexture2D<float> scalar_output;
[[vk::binding(4, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> reduction_input;
[[vk::binding(5, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> reduction_output;
[[vk::binding(6, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> atmosphere_image;

// An affine transform from this render's pixel centers to another image grid.
struct SamplingGrid {
  float transform[6];
  uint width;
  uint height;
};

struct SceneConstants {
  uint64_t source;
  uint width;
  uint height;
  uint radius_x;
  uint radius_y;
  uint has_coverage;
  uint normalize;
  SamplingGrid decoded;
};

struct ReductionConstants {
  uint width;
  uint height;
  uint finalize;
  uint padding;
};

struct ApplyConstants {
  uint64_t source;
  uint64_t destination;
  uint width;
  uint height;
  uint has_coverage;
  float amount;
  SamplingGrid analysis;
  SamplingGrid decoded;
};

static const float kMinLight = 1e-4f;
static const float kMaxProxy = 65536.0f;
static const float kMissing = 1e20f;
static const uint kBins = 64u;
static const uint kPackedBins = kBins / 2u;

groupshared uint dark_histogram[kBins];
groupshared uint light_histogram[kBins];
groupshared float4 candidate_sums[256];

/// Read the cached scene image or the row-major scene-work buffer.
static float4 ScenePixel(uint64_t source, uint width, uint2 xy) {
  if (source != 0) {
    return ((float4*)source)[xy.y * width + xy.x];
  }
  return scene_image[xy];
}

/// Zero coverage and zero alpha are outside the scene statistics.
static bool IsValid(float4 pixel, uint2 xy, uint has_coverage) {
  return pixel.w > 0.0f && (has_coverage == 0u || coverage_image[xy] > 0.0f);
}

static float2 Transform(SamplingGrid grid, float2 xy) {
  return float2(grid.transform[0] * xy.x + grid.transform[1] * xy.y + grid.transform[2],
                grid.transform[3] * xy.x + grid.transform[4] * xy.y + grid.transform[5]);
}

/// A rotated, uncropped frame can include padding outside the decoded source.
static bool InsideDecodedGrid(SamplingGrid decoded, uint2 xy) {
  if (decoded.width == 0u) {
    return true;
  }
  const float2 source = Transform(decoded, float2(xy) + 0.5f);
  return all(source >= 0.0f) && all(source < float2(decoded.width, decoded.height));
}

static bool IsAnalysisPixel(float4 pixel, uint2 xy, SceneConstants push) {
  return InsideDecodedGrid(push.decoded, xy) && IsValid(pixel, xy, push.has_coverage);
}

/// Positive proxies are for analysis only. Bound their range before its reductions.
static float3 PositiveRgb(float3 color) { return clamp(color, 0.0f, kMaxProxy); }

static float Luminance(float3 color) {
  return dot(color, float3(0.2722287f, 0.6740818f, 0.0536895f));
}

static float DarkChannel(float3 color) { return min(color.r, min(color.g, color.b)); }

/// Two logarithmic bins per stop, with the endpoints reserved for the tails.
static uint LogBin(float value) {
  return uint(clamp(floor((log2(max(value, 1.0f / 65536.0f)) + 16.0f) * 2.0f),
                    0.0f, float(kBins - 1u)));
}

static float BinMidpoint(uint bin) { return exp2((float(bin) + 0.5f) * 0.5f - 16.0f); }

/// Compare nearby luminances in units of the inferred atmospheric light.
static bool AcrossEdge(float3 center, float3 neighbor, float light) {
  return abs(Luminance(center) - Luminance(neighbor)) > 0.16f * light;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void dehaze_minimum_x(uint3 id: SV_DispatchThreadID, uniform SceneConstants push) {
  if (id.x >= push.width || id.y >= push.height) {
    return;
  }

  float3 divisor = float3(1.0f);
  float3 center = float3(0.0f);
  float light = 1.0f;
  if (push.normalize != 0u) {
    divisor = atmosphere_image[uint2(0, 0)].rgb;
    light = Luminance(divisor);
    center = PositiveRgb(ScenePixel(push.source, push.width, id.xy).rgb);
  }

  const int first = max(int(id.x) - int(push.radius_x), 0);
  const int last = min(int(id.x + push.radius_x), int(push.width) - 1);
  float minimum = kMissing;
  for (int x = first; x <= last; ++x) {
    const uint2 xy = uint2(uint(x), id.y);
    const float4 pixel = ScenePixel(push.source, push.width, xy);
    const float3 rgb = PositiveRgb(pixel.rgb);
    if (IsAnalysisPixel(pixel, xy, push) &&
        (push.normalize == 0u || !AcrossEdge(center, rgb, light))) {
      minimum = min(minimum, DarkChannel(rgb / divisor));
    }
  }
  scalar_output[id.xy] = minimum;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void dehaze_minimum_y(uint3 id: SV_DispatchThreadID, uniform SceneConstants push) {
  if (id.x >= push.width || id.y >= push.height) {
    return;
  }

  float3 center = float3(0.0f);
  float light = 1.0f;
  if (push.normalize != 0u) {
    light = Luminance(atmosphere_image[uint2(0, 0)].rgb);
    center = PositiveRgb(ScenePixel(push.source, push.width, id.xy).rgb);
  }

  const int first = max(int(id.y) - int(push.radius_y), 0);
  const int last = min(int(id.y + push.radius_y), int(push.height) - 1);
  float minimum = kMissing;
  for (int y = first; y <= last; ++y) {
    const uint2 xy = uint2(id.x, uint(y));
    if (push.normalize != 0u) {
      const float4 pixel = ScenePixel(push.source, push.width, xy);
      if (!IsAnalysisPixel(pixel, xy, push) ||
          AcrossEdge(center, PositiveRgb(pixel.rgb), light)) {
        continue;
      }
    }
    minimum = min(minimum, scalar_input[xy]);
  }
  scalar_output[id.xy] = minimum;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void dehaze_tile_histograms(uint3 id: SV_DispatchThreadID, uint3 tile: SV_GroupID,
                            uint lane: SV_GroupIndex, uniform SceneConstants push) {
  if (lane < kBins) {
    dark_histogram[lane] = 0;
    light_histogram[lane] = 0;
  }
  GroupMemoryBarrierWithGroupSync();

  if (id.x < push.width && id.y < push.height) {
    const float4 pixel = ScenePixel(push.source, push.width, id.xy);
    if (IsAnalysisPixel(pixel, id.xy, push)) {
      InterlockedAdd(dark_histogram[LogBin(scalar_input[id.xy])], 1u);
      InterlockedAdd(light_histogram[LogBin(Luminance(PositiveRgb(pixel.rgb)))], 1u);
    }
  }
  GroupMemoryBarrierWithGroupSync();

  if (lane < kPackedBins) {
    const uint bin = 2u * lane;
    reduction_output[uint2(tile.x * kPackedBins + lane, tile.y)] =
        float4(dark_histogram[bin], dark_histogram[bin + 1u],
               light_histogram[bin], light_histogram[bin + 1u]);
  }
}

[shader("compute")]
[numthreads(32, 1, 1)]
void dehaze_histogram_rows(uint3 id: SV_DispatchThreadID, uniform ReductionConstants push) {
  float4 sum = float4(0.0f);
  for (uint x = 0; x < push.width; ++x) {
    sum += reduction_input[uint2(x * kPackedBins + id.x, id.y)];
  }
  reduction_output[id.xy] = sum;
}

[shader("compute")]
[numthreads(32, 1, 1)]
void dehaze_histogram_thresholds(uint lane: SV_GroupIndex, uniform ReductionConstants push) {
  float4 sum = float4(0.0f);
  for (uint y = 0; y < push.height; ++y) {
    sum += reduction_input[uint2(lane, y)];
  }

  const uint bin = 2u * lane;
  dark_histogram[bin] = uint(sum.x);
  dark_histogram[bin + 1u] = uint(sum.y);
  light_histogram[bin] = uint(sum.z);
  light_histogram[bin + 1u] = uint(sum.w);
  GroupMemoryBarrierWithGroupSync();
  if (lane != 0u) {
    return;
  }

  uint count = 0;
  for (uint i = 0; i < kBins; ++i) {
    count += light_histogram[i];
  }
  const uint dark_rank = max(1u, (count + 999u) / 1000u);
  const uint light_rank = max(1u, (count + 9u) / 10u);
  uint dark_tail = 0;
  uint light_tail = 0;
  uint dark_bin = 0;
  uint light_bin = 0;
  for (int i = int(kBins) - 1; i >= 0; --i) {
    if (dark_tail < dark_rank) {
      dark_bin = uint(i);
      dark_tail += dark_histogram[i];
    }
    if (light_tail < light_rank) {
      light_bin = uint(i);
      light_tail += light_histogram[i];
    }
  }

  reduction_output[uint2(0, 0)] = float4(float(dark_bin), BinMidpoint(light_bin), 0.0f, 0.0f);
}

/// Return the sum of a power-of-two group in lane zero.
static float4 SumCandidates(float4 value, uint lane, uint lanes) {
  candidate_sums[lane] = value;
  GroupMemoryBarrierWithGroupSync();
  for (uint stride = lanes / 2u; stride > 0u; stride /= 2u) {
    if (lane < stride) {
      candidate_sums[lane] += candidate_sums[lane + stride];
    }
    GroupMemoryBarrierWithGroupSync();
  }
  return candidate_sums[0];
}

[shader("compute")]
[numthreads(16, 16, 1)]
void dehaze_airlight_tiles(uint3 id: SV_DispatchThreadID, uint3 tile: SV_GroupID,
                           uint lane: SV_GroupIndex, uniform SceneConstants push) {
  const float2 thresholds = atmosphere_image[uint2(0, 0)].xy;
  float4 candidate = float4(0.0f);
  if (id.x < push.width && id.y < push.height) {
    const float4 pixel = ScenePixel(push.source, push.width, id.xy);
    if (IsAnalysisPixel(pixel, id.xy, push) &&
        float(LogBin(scalar_input[id.xy])) >= thresholds.x) {
      const float3 rgb = PositiveRgb(pixel.rgb);
      // Limit the effect of isolated highlights within the top dark-channel bin.
      const float cap = max(4.0f * thresholds.y, kMinLight);
      const float scale = min(1.0f, cap / max(Luminance(rgb), kMinLight));
      candidate = float4(rgb * scale, 1.0f);
    }
  }

  const float4 sum = SumCandidates(candidate, lane, 256u);
  if (lane == 0u) {
    reduction_output[tile.xy] = sum;
  }
}

[shader("compute")]
[numthreads(128, 1, 1)]
void dehaze_reduce_airlight(uint3 tile: SV_GroupID, uint lane: SV_GroupIndex,
                            uniform ReductionConstants push) {
  float4 candidate = float4(0.0f);
  if (lane < push.width) {
    candidate = reduction_input[uint2(lane, tile.y)];
  }

  const float4 sum = SumCandidates(candidate, lane, 128u);
  if (lane == 0u) {
    if (push.finalize != 0u) {
      const float p90 = atmosphere_image[uint2(0, 0)].y;
      // Keep the added neutral veil at a diffuse scene level even in strong backlight.
      reduction_output[uint2(0, 0)] =
          float4(max(sum.rgb / max(sum.w, 1.0f), kMinLight), clamp(p90, 0.18f, 0.30f));
    } else {
      reduction_output[uint2(tile.y, 0)] = sum;
    }
  }
}

[shader("compute")]
[numthreads(16, 16, 1)]
void dehaze_refine_transmission(uint3 id: SV_DispatchThreadID, uniform SceneConstants push) {
  if (id.x >= push.width || id.y >= push.height) {
    return;
  }

  const float4 center = ScenePixel(push.source, push.width, id.xy);
  if (!IsAnalysisPixel(center, id.xy, push)) {
    reduction_output[id.xy] = float4(0.0f);
    return;
  }

  const float center_light = Luminance(PositiveRgb(center.rgb));
  const float light = Luminance(atmosphere_image[uint2(0, 0)].rgb);
  const float range_sigma = max(0.05f * light, kMinLight);
  const int2 radius = int2(push.radius_x, push.radius_y);
  const int2 first = max(int2(id.xy) - radius, int2(0));
  const int2 last = min(int2(id.xy) + radius, int2(push.width, push.height) - 1);
  float weighted = 0.0f;
  float weights = 0.0f;
  for (int y = first.y; y <= last.y; ++y) {
    for (int x = first.x; x <= last.x; ++x) {
      const uint2 xy = uint2(uint(x), uint(y));
      const float4 pixel = ScenePixel(push.source, push.width, xy);
      if (IsAnalysisPixel(pixel, xy, push)) {
        const float2 offset = float2(int2(x, y) - int2(id.xy)) / float2(radius);
        const float difference = (Luminance(PositiveRgb(pixel.rgb)) - center_light) / range_sigma;
        const float weight = exp(-0.5f * (dot(offset, offset) + difference * difference));
        weighted += weight * (1.0f - saturate(scalar_input[xy]));
        weights += weight;
      }
    }
  }
  reduction_output[id.xy] = float4(saturate(weighted / weights), center_light, 1.0f, 0.0f);
}

/// Reduce the correction for bright neutral subjects and regions close to atmospheric light.
static float RemovalConfidence(float3 color, float3 atmosphere, float transmission) {
  const float scene_light = Luminance(color);
  const float brightness = scene_light / Luminance(atmosphere);
  const float peak = max(color.r, max(color.g, color.b));
  const float chroma = (peak - DarkChannel(color)) / max(peak, kMinLight);
  const float neutral = 1.0f - smoothstep(0.04f, 0.16f, chroma);
  const float bright = smoothstep(0.80f, 1.15f, brightness);
  const float near_atmosphere = (1.0f - smoothstep(0.04f, 0.16f, transmission)) *
                               smoothstep(0.88f, 1.05f, brightness);
  // A bright source can bias the atmospheric estimate above diffuse white. Protect scene-linear
  // highlight headroom even when a pixel is darker than that estimate.
  const float hdr_highlight = smoothstep(1.0f, 2.0f, scene_light);
  const float protected_light = max(bright * neutral, hdr_highlight);
  return (1.0f - 0.96f * protected_light) * (1.0f - 0.65f * near_atmosphere);
}

/// Reconstruct transmission on any render grid. Compare the four taps' guide
/// luminance with the full-resolution scene pixel to avoid crossing strong edges.
static float SampleTransmission(ApplyConstants push, uint2 xy, float scene_light,
                                float atmospheric_light) {
  const float2 p = Transform(push.analysis, float2(xy) + 0.5f) - 0.5f;
  const int2 low = int2(floor(p));
  const float2 fraction = frac(p);
  const int2 limit = int2(push.analysis.width, push.analysis.height) - 1;
  const float sigma = max(0.05f * atmospheric_light, kMinLight);
  float sum = 0.0f;
  float weights = 0.0f;
  for (int y = 0; y < 2; ++y) {
    for (int x = 0; x < 2; ++x) {
      const uint2 tap = uint2(clamp(low + int2(x, y), int2(0), limit));
      const float3 value = reduction_input[tap].xyz;
      const float2 bilinear = lerp(1.0f - fraction, fraction, float2(x, y));
      const float distance = (value.y - scene_light) / sigma;
      const float weight = bilinear.x * bilinear.y * value.z *
                           exp(-min(0.5f * distance * distance, 20.0f));
      sum += weight * value.x;
      weights += weight;
    }
  }
  // Padding contributes zero haze. At the boundary, an empty footprint has full transmission.
  return weights > 0.0f ? saturate(sum / weights) : 1.0f;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void dehaze_apply(uint3 id: SV_DispatchThreadID, uniform ApplyConstants push) {
  if (id.x >= push.width || id.y >= push.height) {
    return;
  }

  float4 pixel = ScenePixel(push.source, push.width, id.xy);
  if (InsideDecodedGrid(push.decoded, id.xy) && IsValid(pixel, id.xy, push.has_coverage)) {
    const float4 atmosphere = atmosphere_image[uint2(0, 0)];
    const float3 positive = PositiveRgb(pixel.rgb);
    const float transmission =
        SampleTransmission(push, id.xy, Luminance(positive), Luminance(atmosphere.rgb));
    if (push.amount > 0.0f) {
      const float confidence = RemovalConfidence(positive, atmosphere.rgb,
                                                  transmission);
      const float removed = min(0.8f, push.amount * confidence * (1.0f - transmission));
      const float scale = removed / (1.0f - removed);
      const float max_float = 3.402823466e+38f;
      pixel.rgb = clamp(fma(pixel.rgb - atmosphere.rgb, float3(scale), pixel.rgb),
                        -max_float, max_float);
    } else {
      const float veil = 0.35f * abs(push.amount) * (0.60f + 0.40f * (1.0f - transmission));
      pixel.rgb = lerp(pixel.rgb, float3(atmosphere.w), veil);
    }
  }
  ((float4*)push.destination)[id.y * push.width + id.x] = pixel;
}
