//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include <metal_stdlib>

using namespace metal;

struct ScopeAnalysisParams {
  uint input_width;
  uint input_height;
  uint sample_step;
  uint histogram_bins;
  uint waveform_width;
  uint waveform_height;
  uint waveform_stride;
};

struct ScopeParadeParams {
  uint input_width;
  uint input_height;
  uint sample_step;
  uint channel_columns;
  uint rows;
  uint stride;
};

struct ScopeVectorscopeParams {
  uint  input_width;
  uint  input_height;
  uint  sample_step;
  uint  size;
  float luma_red;
  float luma_blue;
};

struct ScopeOverviewParams {
  uint input_width;
  uint input_height;
  uint out_width;
  uint out_height;
};

struct ScopeProbeParams {
  uint input_width;
  uint input_height;
  uint count;
  uint reserved;
  uint points[10];
};

kernel void scope_accumulate_histogram(texture2d<float, access::read> input_texture [[texture(0)]],
                                       device atomic_uint* histogram_counts [[buffer(0)]],
                                       constant ScopeAnalysisParams& params [[buffer(1)]],
                                       uint2 gid [[thread_position_in_grid]]) {
  const uint x = gid.x * params.sample_step;
  const uint y = gid.y * params.sample_step;
  if (x >= params.input_width || y >= params.input_height || params.histogram_bins == 0) {
    return;
  }

  const float4 pixel = input_texture.read(uint2(x, y));
  const float3 rgb   = clamp(pixel.rgb, 0.0f, 1.0f);

  for (uint channel = 0; channel < 3; ++channel) {
    const uint bin = min(static_cast<uint>(rgb[channel] * float(params.histogram_bins - 1u) + 0.5f),
                         params.histogram_bins - 1u);
    atomic_fetch_add_explicit(&histogram_counts[channel * params.histogram_bins + bin], 1u,
                              memory_order_relaxed);
  }
}

kernel void scope_accumulate_waveform(texture2d<float, access::read> input_texture [[texture(0)]],
                                      device atomic_uint* waveform_counts [[buffer(0)]],
                                      constant ScopeAnalysisParams& params [[buffer(1)]],
                                      uint2 gid [[thread_position_in_grid]]) {
  const uint x = gid.x * params.sample_step;
  const uint y = gid.y * params.sample_step;
  if (x >= params.input_width || y >= params.input_height || params.waveform_width == 0 ||
      params.waveform_height == 0 || params.waveform_stride == 0) {
    return;
  }

  const float4 pixel = input_texture.read(uint2(x, y));
  const float3 rgb   = clamp(pixel.rgb, 0.0f, 1.0f);

  const float width_denom = float(max(params.input_width - 1u, 1u));
  const uint x_bin =
      min(static_cast<uint>((float(x) / width_denom) * float(params.waveform_width - 1u) + 0.5f),
          params.waveform_width - 1u);

  for (uint channel = 0; channel < 3; ++channel) {
    const uint y_bin =
        params.waveform_height - 1u -
        min(static_cast<uint>(rgb[channel] * float(params.waveform_height - 1u) + 0.5f),
            params.waveform_height - 1u);
    const uint base = (y_bin * params.waveform_stride + x_bin) * 4u;
    atomic_fetch_add_explicit(&waveform_counts[base + channel], 1u, memory_order_relaxed);
    atomic_fetch_add_explicit(&waveform_counts[base + 3u], 1u, memory_order_relaxed);
  }
}

// The RGB Parade card (#1379), as scope_accumulate_parade of vulkan_shader/scope.slang: the
// waveform of each channel in its own third. Channel c uses the columns
// [c * channel_columns, (c + 1) * channel_columns) of the waveform cells, `stride` cells per row,
// and adds one count to its own slot of the cell.
kernel void scope_accumulate_parade(texture2d<float, access::read> input_texture [[texture(0)]],
                                    device atomic_uint* parade_counts [[buffer(0)]],
                                    constant ScopeParadeParams& params [[buffer(1)]],
                                    uint2 gid [[thread_position_in_grid]]) {
  const uint x = gid.x * params.sample_step;
  const uint y = gid.y * params.sample_step;
  if (x >= params.input_width || y >= params.input_height || params.channel_columns == 0 ||
      params.rows == 0 || params.stride == 0) {
    return;
  }

  const float4 pixel = input_texture.read(uint2(x, y));
  const float3 rgb   = clamp(pixel.rgb, 0.0f, 1.0f);

  const float width_denom = float(max(params.input_width - 1u, 1u));
  const uint x_bin =
      min(static_cast<uint>((float(x) / width_denom) * float(params.channel_columns - 1u) + 0.5f),
          params.channel_columns - 1u);

  for (uint channel = 0; channel < 3; ++channel) {
    const uint y_bin = params.rows - 1u -
                       min(static_cast<uint>(rgb[channel] * float(params.rows - 1u) + 0.5f),
                           params.rows - 1u);
    const uint column = channel * params.channel_columns + x_bin;
    atomic_fetch_add_explicit(&parade_counts[(y_bin * params.stride + column) * 4u + channel], 1u,
                              memory_order_relaxed);
  }
}

// The Vectorscope card (#1379), as scope_accumulate_vectorscope of vulkan_shader/scope.slang: Cb
// and Cr of the clamped R, G, B with the luma weights of the display primaries, one count in the
// cell of size x size whose column is Cb + 0.5 and whose row is Cr + 0.5 counted from the bottom.
kernel void scope_accumulate_vectorscope(texture2d<float, access::read> input_texture [[texture(0)]],
                                         device atomic_uint* counts [[buffer(0)]],
                                         constant ScopeVectorscopeParams& params [[buffer(1)]],
                                         uint2 gid [[thread_position_in_grid]]) {
  const uint x = gid.x * params.sample_step;
  const uint y = gid.y * params.sample_step;
  if (x >= params.input_width || y >= params.input_height || params.size == 0) {
    return;
  }

  const float4 pixel = input_texture.read(uint2(x, y));
  const float3 rgb   = clamp(pixel.rgb, 0.0f, 1.0f);
  const float  luma  = params.luma_red * rgb.r +
                      (1.0f - params.luma_red - params.luma_blue) * rgb.g +
                      params.luma_blue * rgb.b;
  const float  cb    = (rgb.b - luma) / (2.0f * (1.0f - params.luma_blue));
  const float  cr    = (rgb.r - luma) / (2.0f * (1.0f - params.luma_red));
  const float  last  = float(params.size - 1u);
  const uint   column =
      min(static_cast<uint>(clamp(cb + 0.5f, 0.0f, 1.0f) * last + 0.5f), params.size - 1u);
  const uint   level =
      min(static_cast<uint>(clamp(cr + 0.5f, 0.0f, 1.0f) * last + 0.5f), params.size - 1u);
  const uint   row   = params.size - 1u - level;
  atomic_fetch_add_explicit(&counts[row * params.size + column], 1u, memory_order_relaxed);
}

// The color probe (#1388), as scope_probe of vulkan_shader/scope.slang: one thread for each
// point averages the clamped R, G, B of the 3 x 3 texels around it that lie in the image and
// writes the mean and the count of texels read.
kernel void scope_probe(texture2d<float, access::read> input_texture [[texture(0)]],
                        device float4* values [[buffer(0)]],
                        constant ScopeProbeParams& params [[buffer(1)]],
                        uint2 grid_position [[thread_position_in_grid]]) {
  const uint gid = grid_position.x;
  if (gid >= params.count || params.input_width == 0 || params.input_height == 0) {
    return;
  }
  const int2 center = int2(int(params.points[2u * gid]), int(params.points[2u * gid + 1u]));
  float3     sum    = float3(0.0f);
  float      count  = 0.0f;
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      const int2 texel = center + int2(dx, dy);
      if (texel.x < 0 || texel.y < 0 || texel.x >= int(params.input_width) ||
          texel.y >= int(params.input_height)) {
        continue;
      }
      sum += clamp(input_texture.read(uint2(texel)).rgb, 0.0f, 1.0f);
      count += 1.0f;
    }
  }
  values[gid] = float4(sum / max(count, 1.0f), count);
}

// The Overview of the Navigator card (#1379), as scope_overview of vulkan_shader/scope.slang: one
// thread for each output pixel averages the clamped R, G, B of at most 8 x 8 source texels under
// it and writes them as RGBA8 (R | G << 8 | B << 16 | A << 24) with alpha 255.
kernel void scope_overview(texture2d<float, access::read> input_texture [[texture(0)]],
                           device uint* pixels [[buffer(0)]],
                           constant ScopeOverviewParams& params [[buffer(1)]],
                           uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= params.out_width || gid.y >= params.out_height || params.input_width == 0 ||
      params.input_height == 0) {
    return;
  }
  const uint x0     = gid.x * params.input_width / params.out_width;
  const uint x1     = max((gid.x + 1u) * params.input_width / params.out_width, x0 + 1u);
  const uint y0     = gid.y * params.input_height / params.out_height;
  const uint y1     = max((gid.y + 1u) * params.input_height / params.out_height, y0 + 1u);
  const uint step_x = max((x1 - x0 + 7u) / 8u, 1u);
  const uint step_y = max((y1 - y0 + 7u) / 8u, 1u);
  float3     sum    = float3(0.0f);
  uint       count  = 0u;
  for (uint y = y0; y < y1; y += step_y) {
    for (uint x = x0; x < x1; x += step_x) {
      sum += clamp(input_texture.read(uint2(x, y)).rgb, 0.0f, 1.0f);
      ++count;
    }
  }
  const uint3 rgb = uint3(sum / float(max(count, 1u)) * 255.0f + 0.5f);
  pixels[gid.y * params.out_width + gid.x] = rgb.x | (rgb.y << 8u) | (rgb.z << 16u) | (255u << 24u);
}
