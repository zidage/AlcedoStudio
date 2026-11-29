//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group scope (plan #1036, phase VK17): scope_accumulate_histogram_image and
// scope_accumulate_waveform_image of edit/scope/opencl_shader/scope_analyzer.cl, on the RGBA32F
// storage image of the final display frame. The names, the binding, and the push constant layouts
// are in include/vulkan/vulkan_scope_kernels.hpp.
//
// Each invocation reads one sample (every sample_step-th texel in x and y), clamps R, G, B to
// [0, 1], and adds one count for each channel. The bin arithmetic is the OpenCL arithmetic in
// float: bin = min(int(v * (bins - 1) + 0.5), bins - 1).

[[vk::binding(0, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> input_image;

struct HistogramPushConstants {
  uint64_t counts;  // uint[3 * bins]: R, then G, then B
  uint     width;
  uint     height;
  uint     sample_step;
  uint     bins;
};

struct WaveformPushConstants {
  uint64_t counts;  // uint4 cells: R, G, B, and the sum of the three, row-major
  uint     width;
  uint     height;
  uint     sample_step;
  uint     pitch_cells;
  uint     columns;
  uint     rows;
};

static int BinOf(float value, int bins) {
  return min(int(value * float(bins - 1) + 0.5f), bins - 1);
}

[shader("compute")]
[numthreads(16, 16, 1)]
void scope_accumulate_histogram(uint3 id: SV_DispatchThreadID,
                                uniform HistogramPushConstants push) {
  const uint x = id.x * push.sample_step;
  const uint y = id.y * push.sample_step;
  if (x >= push.width || y >= push.height || push.bins == 0u) {
    return;
  }
  const float4 pixel  = input_image[uint2(x, y)];
  const float3 rgb    = clamp(pixel.xyz, float3(0.0f), float3(1.0f));
  const int    bins   = int(push.bins);
  uint*        counts = (uint*)push.counts;
  InterlockedAdd(counts[BinOf(rgb.x, bins)], 1u);
  InterlockedAdd(counts[uint(bins) + uint(BinOf(rgb.y, bins))], 1u);
  InterlockedAdd(counts[2u * uint(bins) + uint(BinOf(rgb.z, bins))], 1u);
}

[shader("compute")]
[numthreads(16, 16, 1)]
void scope_accumulate_waveform(uint3 id: SV_DispatchThreadID, uniform WaveformPushConstants push) {
  const uint x = id.x * push.sample_step;
  const uint y = id.y * push.sample_step;
  if (x >= push.width || y >= push.height || push.columns == 0u || push.rows == 0u ||
      push.pitch_cells == 0u) {
    return;
  }
  const float4 pixel       = input_image[uint2(x, y)];
  const float3 rgb         = clamp(pixel.xyz, float3(0.0f), float3(1.0f));
  const int    columns     = int(push.columns);
  const int    rows        = int(push.rows);
  const float  width_denom = float(max(int(push.width) - 1, 1));
  const int    x_bin = min(int((float(x) / width_denom) * float(columns - 1) + 0.5f), columns - 1);
  uint*        counts = (uint*)push.counts;
  [ForceUnroll]
  for (int channel = 0; channel < 3; ++channel) {
    const float value = channel == 0 ? rgb.x : (channel == 1 ? rgb.y : rgb.z);
    const int   y_bin = rows - 1 - BinOf(value, rows);
    const uint  base  = (uint(y_bin) * push.pitch_cells + uint(x_bin)) * 4u;
    InterlockedAdd(counts[base + uint(channel)], 1u);
    InterlockedAdd(counts[base + 3u], 1u);
  }
}
