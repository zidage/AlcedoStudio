//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group scope (plan #1036, phase VK17): scope_accumulate_histogram_image and
// scope_accumulate_waveform_image of edit/scope/opencl_shader/scope_analyzer.cl, on the RGBA32F
// storage image of the final display frame. The names, the binding, and the push constant layouts
// are in include/vulkan/vulkan_scope_kernels.hpp. scope_accumulate_parade,
// scope_accumulate_vectorscope, and scope_overview (#1379), and scope_probe and
// scope_probe_image (#1388) have no OpenCL counterpart.
//
// Each invocation reads one sample (every sample_step-th texel in x and y), clamps R, G, B to
// [0, 1], and adds one count for each channel. The bin arithmetic is the OpenCL arithmetic in
// float: bin = min(int(v * (bins - 1) + 0.5), bins - 1). The waveform and the RGB Parade split
// each sample over the columns it covers (#599), so their counts are coverage weights, not
// sample counts: see CoverageWeight.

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

struct ParadePushConstants {
  uint64_t counts;  // uint4 cells as the waveform, 3 * channel_columns cells for each row
  uint     width;
  uint     height;
  uint     sample_step;
  uint     channel_columns;
  uint     rows;
};

struct VectorscopePushConstants {
  uint64_t counts;  // uint[size * size], row-major: Cb left to right, Cr top to bottom
  uint     width;
  uint     height;
  uint     sample_step;
  uint     size;
  float    luma_red;
  float    luma_blue;
};

struct OverviewPushConstants {
  uint64_t pixels;  // uint per output pixel, row-major: R | G << 8 | B << 16 | A << 24
  uint     width;
  uint     height;
  uint     out_width;
  uint     out_height;
};

struct ProbePushConstants {
  uint64_t values;     // float4 per point: the mean R, G, B, and the count of texels read
  uint     width;
  uint     height;
  uint     count;      // points in `points`, at most 5
  uint     reserved;
  uint2    points[5];  // the pixel of each point
};

struct ProbeImagePushConstants {
  uint64_t codes;   // uint2 per pixel, row-major: R | G << 16, then B (16-bit codes)
  uint     width;
  uint     height;
};

static int BinOf(float value, int bins) {
  return min(int(value * float(bins - 1) + 0.5f), bins - 1);
}

// The column split of the waveform and the RGB Parade (#599). A sample at x stands for the frame
// columns [x, x + span), span = min(sample_step, width - x). In units of 1 / columns of a frame
// column, the sample covers [x * columns, (x + span) * columns) and plot column c covers
// [c * width, (c + 1) * width): the sample adds the overlap to each plot column it covers. Every
// plot column then receives width units for each sampled row, so no column is denser than its
// neighbors because it holds more frame columns. A cell holds at most 3 * width * sampled rows
// units (the sum slot), within a uint for frames up to 8192 x 8192.
static uint FirstCoveredColumn(uint x, uint columns, uint width) {
  return (x * columns) / width;
}

static uint CoverageWeight(uint column, uint x, uint span, uint columns, uint width) {
  const uint begin = x * columns;
  const uint end   = (x + span) * columns;
  const uint lo    = max(begin, column * width);
  const uint hi    = min(end, (column + 1u) * width);
  return hi > lo ? hi - lo : 0u;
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
  const float4 pixel  = input_image[uint2(x, y)];
  const float3 rgb    = clamp(pixel.xyz, float3(0.0f), float3(1.0f));
  const int    rows   = int(push.rows);
  const uint   span   = min(push.sample_step, push.width - x);
  uint*        counts = (uint*)push.counts;
  int          y_bins[3];
  [ForceUnroll]
  for (int channel = 0; channel < 3; ++channel) {
    const float value = channel == 0 ? rgb.x : (channel == 1 ? rgb.y : rgb.z);
    y_bins[channel]   = rows - 1 - BinOf(value, rows);
  }
  for (uint column = FirstCoveredColumn(x, push.columns, push.width); column < push.columns;
       ++column) {
    const uint weight = CoverageWeight(column, x, span, push.columns, push.width);
    if (weight == 0u) {
      break;
    }
    [ForceUnroll]
    for (int channel = 0; channel < 3; ++channel) {
      const uint base = (uint(y_bins[channel]) * push.pitch_cells + column) * 4u;
      InterlockedAdd(counts[base + uint(channel)], weight);
      InterlockedAdd(counts[base + 3u], weight);
    }
  }
}

// The RGB Parade card (#1379): the waveform of each channel in its own third. The columns of a
// sample are the waveform column split over channel_columns columns, offset by
// channel * channel_columns; the sample adds its weight to its channel's slot of each cell.
[shader("compute")]
[numthreads(16, 16, 1)]
void scope_accumulate_parade(uint3 id: SV_DispatchThreadID, uniform ParadePushConstants push) {
  const uint x = id.x * push.sample_step;
  const uint y = id.y * push.sample_step;
  if (x >= push.width || y >= push.height || push.channel_columns == 0u || push.rows == 0u) {
    return;
  }
  const float4 pixel       = input_image[uint2(x, y)];
  const float3 rgb         = clamp(pixel.xyz, float3(0.0f), float3(1.0f));
  const uint   columns     = push.channel_columns;
  const int    rows        = int(push.rows);
  const uint   pitch_cells = 3u * columns;
  const uint   span        = min(push.sample_step, push.width - x);
  uint*        counts      = (uint*)push.counts;
  int          y_bins[3];
  [ForceUnroll]
  for (int channel = 0; channel < 3; ++channel) {
    const float value = channel == 0 ? rgb.x : (channel == 1 ? rgb.y : rgb.z);
    y_bins[channel]   = rows - 1 - BinOf(value, rows);
  }
  for (uint x_bin = FirstCoveredColumn(x, columns, push.width); x_bin < columns; ++x_bin) {
    const uint weight = CoverageWeight(x_bin, x, span, columns, push.width);
    if (weight == 0u) {
      break;
    }
    [ForceUnroll]
    for (int channel = 0; channel < 3; ++channel) {
      const uint column = uint(channel) * columns + x_bin;
      InterlockedAdd(counts[(uint(y_bins[channel]) * pitch_cells + column) * 4u + uint(channel)],
                     weight);
    }
  }
}

// The Vectorscope card (#1379): Cb and Cr of the clamped display-encoded R, G, B with the luma
// weights of the display primaries, Y = luma_red * R + (1 - luma_red - luma_blue) * G +
// luma_blue * B, Cb = (B - Y) / (2 (1 - luma_blue)), Cr = (R - Y) / (2 (1 - luma_red)). Each
// sample adds one count to its cell: Cb + 0.5 picks the column, Cr + 0.5 the row from the bottom.
// The arithmetic of ScopeVectorscopeChroma and ScopeVectorscopeCell in scope_analyzer.cpp.
[shader("compute")]
[numthreads(16, 16, 1)]
void scope_accumulate_vectorscope(uint3 id: SV_DispatchThreadID,
                                  uniform VectorscopePushConstants push) {
  const uint x = id.x * push.sample_step;
  const uint y = id.y * push.sample_step;
  if (x >= push.width || y >= push.height || push.size == 0u) {
    return;
  }
  const float4 pixel   = input_image[uint2(x, y)];
  const float3 rgb     = clamp(pixel.xyz, float3(0.0f), float3(1.0f));
  const float  luma    = push.luma_red * rgb.x + (1.0f - push.luma_red - push.luma_blue) * rgb.y +
                         push.luma_blue * rgb.z;
  const float  cb      = (rgb.z - luma) / (2.0f * (1.0f - push.luma_blue));
  const float  cr      = (rgb.x - luma) / (2.0f * (1.0f - push.luma_red));
  const int    size    = int(push.size);
  const int    column  = BinOf(clamp(cb + 0.5f, 0.0f, 1.0f), size);
  const int    row     = size - 1 - BinOf(clamp(cr + 0.5f, 0.0f, 1.0f), size);
  uint*        counts  = (uint*)push.counts;
  InterlockedAdd(counts[uint(row) * push.size + uint(column)], 1u);
}

// The color probe (#1388): one invocation for each point. It averages the clamped R, G, B of the
// 3 x 3 texels around the point that lie in the image, the domain of the scopes.
[shader("compute")]
[numthreads(16, 1, 1)]
void scope_probe(uint3 id: SV_DispatchThreadID, uniform ProbePushConstants push) {
  if (id.x >= push.count || push.width == 0u || push.height == 0u) {
    return;
  }
  const int2 center = int2(push.points[id.x]);
  float3     sum    = float3(0.0f);
  float      count  = 0.0f;
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      const int2 texel = center + int2(dx, dy);
      if (texel.x < 0 || texel.y < 0 || texel.x >= int(push.width) ||
          texel.y >= int(push.height)) {
        continue;
      }
      sum += clamp(input_image[uint2(texel)].xyz, float3(0.0f), float3(1.0f));
      count += 1.0f;
    }
  }
  float4* values  = (float4*)push.values;
  values[id.x]    = float4(sum / max(count, 1.0f), count);
}

// The host copy of the color probe (#1388): one invocation for each pixel. It writes the clamped
// R, G, B as 16-bit codes to host-visible memory, where the probe reads the 3 x 3 mean of a point
// on the GUI thread (ScopeProbeImage::Sample).
[shader("compute")]
[numthreads(16, 16, 1)]
void scope_probe_image(uint3 id: SV_DispatchThreadID, uniform ProbeImagePushConstants push) {
  if (id.x >= push.width || id.y >= push.height) {
    return;
  }
  const float3 rgb   = clamp(input_image[id.xy].xyz, float3(0.0f), float3(1.0f));
  const uint3  code  = uint3(rgb * 65535.0f + 0.5f);
  uint2*       codes = (uint2*)push.codes;
  codes[id.y * push.width + id.x] = uint2(code.x | (code.y << 16u), code.z);
}

// The Overview of the Navigator card (#1379): one invocation for each output pixel. It averages
// the clamped R, G, B of the source texels under the pixel, at most 8 x 8 of them (every n-th
// texel of a larger footprint), and writes the average as RGBA8 with alpha 255.
[shader("compute")]
[numthreads(16, 16, 1)]
void scope_overview(uint3 id: SV_DispatchThreadID, uniform OverviewPushConstants push) {
  if (id.x >= push.out_width || id.y >= push.out_height || push.width == 0u ||
      push.height == 0u) {
    return;
  }
  const uint x0     = id.x * push.width / push.out_width;
  const uint x1     = max((id.x + 1u) * push.width / push.out_width, x0 + 1u);
  const uint y0     = id.y * push.height / push.out_height;
  const uint y1     = max((id.y + 1u) * push.height / push.out_height, y0 + 1u);
  const uint step_x = max((x1 - x0 + 7u) / 8u, 1u);
  const uint step_y = max((y1 - y0 + 7u) / 8u, 1u);
  float3     sum    = float3(0.0f);
  uint       count  = 0u;
  for (uint y = y0; y < y1; y += step_y) {
    for (uint x = x0; x < x1; x += step_x) {
      sum += clamp(input_image[uint2(x, y)].xyz, float3(0.0f), float3(1.0f));
      ++count;
    }
  }
  const uint3 rgb    = uint3(sum / float(max(count, 1u)) * 255.0f + 0.5f);
  uint*       pixels = (uint*)push.pixels;
  pixels[id.y * push.out_width + id.x] = rgb.x | (rgb.y << 8u) | (rgb.z << 16u) | (255u << 24u);
}
