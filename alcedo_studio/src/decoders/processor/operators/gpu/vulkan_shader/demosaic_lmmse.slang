//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group demosaic_lmmse: a Bayer demosaic by directional linear minimum mean
// square-error estimation, written from the paper
//   L. Zhang and X. Wu, "Color demosaicking via directional linear minimum mean square-error
//   estimation", IEEE Transactions on Image Processing 14 (12), 2005.
// The code comes from the equations of the paper only; it has no part of another implementation.
// The design is in docs/roadmap/alcedo_studio/edit/vulkan_lmmse_demosaic_design.md. The names and
// the push constant layouts are in include/vulkan/vulkan_lmmse_kernels.hpp.
//
// Data of the method (W x H is the CFA size):
// - The CFA code: W * H U16 values, written over the uploaded U16 samples. A code is the
//   companded value v = sqrt(x + toe^2) - toe of the linear, white balanced sample x, as
//   65535 * v / v(range_max). The estimation runs on u = code / 65535 (the paper needs color
//   differences that are low-pass, which is nearer to the truth after a companding curve).
// - The difference words: one 32-bit word for each 2 x 2 cell of the CFA. The low half is green
//   minus red at the red site of the cell, the high half is green minus blue at the blue site;
//   each is a signed 16-bit fraction of u.
// The demosaic has no other intermediate data: the first kernel keeps the two directional
// estimates of a site in registers, and the last kernel computes each output texel from the CFA
// code and at most twelve difference words.

#include "raw_pack.slangh"
#include "raw_utils.slangh"

// LmmseEncodePushConstants: 40 bytes.
struct LmmseEncodePushConstants {
  uint64_t cfa;         // W * H U16 values (4-byte aligned), read and written
  uint64_t parameters;  // WBParams, then PatternParams at kPatternParamsOffset
  uint     sample_count;   // W * H
  uint     grid_width;     // words in a row of the dispatch
  float    toe;
  float    inverse_range;  // 1 / v(range_max)
  float    range_max;      // upper limit of a linear sample
  uint     reserved;
};

// LmmseDifferencePushConstants: 32 bytes.
struct LmmseDifferencePushConstants {
  uint64_t cfa;         // the CFA code
  uint*    difference;  // ceil(W / 2) * ceil(H / 2) words
  uint     width;
  uint     height;
  uint     red_x;  // the position of red in a 2 x 2 cell; blue is at the opposite corner
  uint     red_y;
};

// LmmsePackPushConstants: 88 bytes.
struct LmmsePackPushConstants {
  uint64_t         cfa;
  uint*            difference;
  PackOrientParams params;  // the crop of the CFA, the orientation, the inverse white balance
  uint             width;
  uint             height;
  uint             red_x;
  uint             red_y;
  float            toe;
  float            range;  // v(range_max)
};

// LmmsePlanesPushConstants: 64 bytes.
struct LmmsePlanesPushConstants {
  uint64_t cfa;
  uint*    difference;
  float*   r;  // W * H values each, white balanced linear
  float*   g;
  float*   b;
  uint     width;
  uint     height;
  uint     red_x;
  uint     red_y;
  float    toe;
  float    range;
};

[[vk::binding(0, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> destination;

// ---- The CFA code ------------------------------------------------------------------------------

static float CodeUnit(uint code) {
  return float(code) * (1.0f / 65535.0f);
}

// The word of the U16 pair that holds sample `index`.
static uint LoadPair(uint64_t base, uint index) {
  return *((uint*)(base + uint64_t(index >> 1) * 4));
}

static float LoadUnit(uint64_t base, uint index) {
  return CodeUnit((LoadPair(base, index) >> ((index & 1u) * 16u)) & 0xFFFFu);
}

static uint EncodeSample(uint sample, uint index, LmmseEncodePushConstants push) {
  WBParams*      wb      = (WBParams*)(push.parameters);
  PatternParams* pattern = (PatternParams*)(push.parameters + kPatternParamsOffset);
  const uint     width   = uint(pattern->width);
  const int      x       = int(index % width);
  const int      y       = int(index / width);
  const int      color   = RawColorAt(pattern, y, x);
  const float    black   = wb->black_level[color] + PatternBlackAt(wb, y, x);
  float linear = NormalizeSample(float(sample), black, wb->white_level[color]);
  linear       = min(linear * RelativeWBMultiplier(wb, color), push.range_max);
  const float companded = sqrt(linear + push.toe * push.toe) - push.toe;
  return uint(clamp(companded * push.inverse_range, 0.0f, 1.0f) * 65535.0f + 0.5f);
}

// One invocation for each 32-bit word of the samples: it has two samples, and no other invocation
// writes the word, so the kernel needs no 16-bit storage and the samples are coded in place.
[shader("compute")]
[numthreads(16, 16, 1)]
void lmmse_encode_cfa(uint3 id: SV_DispatchThreadID, uniform LmmseEncodePushConstants push) {
  if (id.x >= push.grid_width) {
    return;
  }
  const uint pair  = id.y * push.grid_width + id.x;
  const uint first = pair * 2u;
  if (first >= push.sample_count) {
    return;
  }
  uint*      word  = (uint*)(push.cfa + uint64_t(pair) * 4);
  const uint value = *word;
  uint       low   = EncodeSample(value & 0xFFFFu, first, push);
  uint       high  = value >> 16;
  if (first + 1u < push.sample_count) {
    high = EncodeSample(high, first + 1u, push);
  }
  *word = low | (high << 16);
}

// ---- The directional estimate ------------------------------------------------------------------

// The samples of one direction that an estimate reads: the site and kReach samples on each side.
// Reach 10 = 2 (interpolation) + 4 (low-pass filter) + 4 (statistics window).
static const int kReach = 10;
static const int kTaps  = 21;

// The low-pass filter of equation (3-5): a Gaussian with sigma 2 at the offsets 0 to 4, with a
// sum of 1 over the nine taps.
static const float kLowPass0 = 0.20416369f;
static const float kLowPass1 = 0.18017383f;
static const float kLowPass2 = 0.12383154f;
static const float kLowPass3 = 0.06628224f;
static const float kLowPass4 = 0.02763055f;

// The variance below which a statistic is zero for the divisions (u is in [0, 1]).
static const float kVarianceFloor = 1.0e-10f;

// `index` reflected into [0, size) about the first and the last sample. The reflection keeps the
// parity of the index, so a reflected sample has the color of the sample that it stands for.
// `index` is at least -16 * (2 * size - 2); `size` is at least 2.
static int Reflect(int index, int size) {
  const uint period = uint(2 * size - 2);
  const uint folded = uint(index + 16 * int(period)) % period;
  return folded < uint(size) ? int(folded) : int(period - folded);
}

// The estimate of green minus the native color at the center of `samples` (index kReach), a red
// or a blue site, from the samples of one row or one column, and the variance of its error.
// Equations (2-2) to (2-6), (3-4) to (3-11), and (2-12) of the paper.
static float2 DirectionalEstimate(float samples[kTaps]) {
  // The observation y of the difference at the 17 inner samples. The second-order interpolation
  // of the missing color minus the sample is the filter (1, -2, 2, -2, 1) / 4 of the sample row,
  // with the sign of the site: green minus native at a green sample, and its negative at the
  // other samples, which have the parity of the center.
  float observation[17];
  for (int k = 0; k < 17; ++k) {
    const float second = 0.25f * (samples[k] + samples[k + 4]) -
                         0.5f * (samples[k + 1] + samples[k + 3]) + 0.5f * samples[k + 2];
    observation[k] = (k & 1) == 0 ? -second : second;
  }
  // The low-pass observation at the nine samples of the statistics window.
  float smooth[9];
  float mean = 0.0f;
  for (int k = 0; k < 9; ++k) {
    smooth[k] = kLowPass0 * observation[k + 4] +
                kLowPass1 * (observation[k + 3] + observation[k + 5]) +
                kLowPass2 * (observation[k + 2] + observation[k + 6]) +
                kLowPass3 * (observation[k + 1] + observation[k + 7]) +
                kLowPass4 * (observation[k] + observation[k + 8]);
    mean += smooth[k];
  }
  mean *= (1.0f / 9.0f);
  float signal_variance = 0.0f;
  float noise_variance  = 0.0f;
  for (int k = 0; k < 9; ++k) {
    const float signal = smooth[k] - mean;
    const float noise  = smooth[k] - observation[k + 4];
    signal_variance += signal * signal;
    noise_variance += noise * noise;
  }
  signal_variance *= (1.0f / 9.0f);
  noise_variance *= (1.0f / 9.0f);
  const float total    = signal_variance + noise_variance + kVarianceFloor;
  const float estimate = mean + signal_variance / total * (observation[8] - mean);
  return float2(estimate, signal_variance * noise_variance / total);
}

// The fused estimate of green minus the native color at the red or blue site (x, y): the two
// directional estimates with the weights of equation (4-7). The site can be one row or one column
// outside the CFA (the last cell of an odd size); the reflection gives its samples.
static float FusedDifference(uint64_t cfa, int x, int y, int width, int height) {
  float row[kTaps];
  if (x >= kReach && x + kReach < width && y < height) {
    // Inside: the 21 samples are in 11 words.
    const uint first = uint(y * width + x - kReach);
    const uint odd   = first & 1u;
    uint       pairs[11];
    for (int k = 0; k < 11; ++k) {
      pairs[k] = LoadPair(cfa, first + uint(2 * k));
    }
    for (int k = 0; k < kTaps; ++k) {
      const uint position = uint(k) + odd;
      row[k] = CodeUnit((pairs[position >> 1] >> ((position & 1u) * 16u)) & 0xFFFFu);
    }
  } else {
    const uint base = uint(Reflect(y, height) * width);
    for (int k = 0; k < kTaps; ++k) {
      row[k] = LoadUnit(cfa, base + uint(Reflect(x + k - kReach, width)));
    }
  }
  float column[kTaps];
  if (y >= kReach && y + kReach < height && x < width) {
    const uint first = uint((y - kReach) * width + x);
    for (int k = 0; k < kTaps; ++k) {
      column[k] = LoadUnit(cfa, first + uint(k * width));
    }
  } else {
    const uint base = uint(Reflect(x, width));
    for (int k = 0; k < kTaps; ++k) {
      column[k] = LoadUnit(cfa, uint(Reflect(y + k - kReach, height) * width) + base);
    }
  }
  const float2 horizontal = DirectionalEstimate(row);
  const float2 vertical   = DirectionalEstimate(column);
  // Each estimate has the weight of the error variance of the other one. With two errors of zero
  // the floor gives the mean of the two estimates.
  const float floor_half = 0.5f * kVarianceFloor;
  return ((vertical.y + floor_half) * horizontal.x + (horizontal.y + floor_half) * vertical.x) /
         (horizontal.y + vertical.y + kVarianceFloor);
}

static uint DifferenceCode(float difference) {
  const float scaled = clamp(difference, -1.0f, 1.0f) * 32767.0f;
  return uint(int(floor(scaled + 0.5f))) & 0xFFFFu;
}

// One invocation for each 2 x 2 cell: the fused differences of its red site and its blue site.
[shader("compute")]
[numthreads(16, 16, 1)]
void lmmse_estimate_difference(uint3 id: SV_DispatchThreadID,
                               uniform LmmseDifferencePushConstants push) {
  const uint cells_x = (push.width + 1u) / 2u;
  const uint cells_y = (push.height + 1u) / 2u;
  if (id.x >= cells_x || id.y >= cells_y) {
    return;
  }
  const int   width  = int(push.width);
  const int   height = int(push.height);
  const int   x      = int(id.x * 2u);
  const int   y      = int(id.y * 2u);
  const int   red_x  = int(push.red_x);
  const int   red_y  = int(push.red_y);
  const float red    = FusedDifference(push.cfa, x + red_x, y + red_y, width, height);
  const float blue   = FusedDifference(push.cfa, x + 1 - red_x, y + 1 - red_y, width, height);
  push.difference[id.y * cells_x + id.x] = DifferenceCode(red) | (DifferenceCode(blue) << 16);
}

// ---- Red, green, and blue of a texel ------------------------------------------------------------

struct LmmseSource {
  uint64_t cfa;
  uint*    difference;
  int      width;
  int      height;
  int      red_x;
  int      red_y;
};

// The difference of the color at the cell offset (offset_x, offset_y) at the site (x, y) of that
// color: red for the red offset (the low half of the word), blue for the other one. A site
// outside the CFA uses the nearest cell.
static float DifferenceAt(LmmseSource source, int x, int y, int offset_x, int offset_y) {
  const int  cells_x = (source.width + 1) / 2;
  const int  cells_y = (source.height + 1) / 2;
  const int  cell_x  = clamp((x - offset_x) >> 1, 0, cells_x - 1);
  const int  cell_y  = clamp((y - offset_y) >> 1, 0, cells_y - 1);
  const uint word    = source.difference[uint(cell_y * cells_x + cell_x)];
  const uint shift   = offset_x == source.red_x ? 16u : 0u;
  // The half moves to the upper 16 bits; the arithmetic shift then gives its sign.
  return float(int(word << shift) >> 16) * (1.0f / 32767.0f);
}

// Section V-A: the difference of the other color at a red or blue site is the mean of the four
// diagonal sites of that color.
static float DiagonalDifference(LmmseSource source, int x, int y, int offset_x, int offset_y) {
  return 0.25f * (DifferenceAt(source, x - 1, y - 1, offset_x, offset_y) +
                  DifferenceAt(source, x + 1, y - 1, offset_x, offset_y) +
                  DifferenceAt(source, x - 1, y + 1, offset_x, offset_y) +
                  DifferenceAt(source, x + 1, y + 1, offset_x, offset_y));
}

// Section V-B: the difference of a color at a green site is the mean of its four neighbors. Two
// neighbors, on the axis (axis_x, axis_y), are sites of the color. The other two are sites of the
// other color, where the difference is the diagonal mean; the two diagonal means together are the
// two near sites once more and the four sites two rows or columns away.
static float AxialDifference(LmmseSource source, int x, int y, int axis_x, int axis_y,
                             int offset_x, int offset_y) {
  const int   far_x = 2 * axis_y;
  const int   far_y = 2 * axis_x;
  const float near  = DifferenceAt(source, x - axis_x, y - axis_y, offset_x, offset_y) +
                      DifferenceAt(source, x + axis_x, y + axis_y, offset_x, offset_y);
  const float far =
      DifferenceAt(source, x - axis_x - far_x, y - axis_y - far_y, offset_x, offset_y) +
      DifferenceAt(source, x - axis_x + far_x, y - axis_y + far_y, offset_x, offset_y) +
      DifferenceAt(source, x + axis_x - far_x, y + axis_y - far_y, offset_x, offset_y) +
      DifferenceAt(source, x + axis_x + far_x, y + axis_y + far_y, offset_x, offset_y);
  return 0.375f * near + 0.0625f * far;
}

// Red, green, and blue of the texel (x, y) in the unit u of the CFA code.
static float3 UnitRgbAt(LmmseSource source, int x, int y) {
  const float native = LoadUnit(source.cfa, uint(y * source.width + x));
  const int   blue_x = 1 - source.red_x;
  const int   blue_y = 1 - source.red_y;
  const bool  red_column = (x & 1) == source.red_x;
  const bool  red_row    = (y & 1) == source.red_y;
  if (red_column && red_row) {
    const float green = native + DifferenceAt(source, x, y, source.red_x, source.red_y);
    return float3(native, green, green - DiagonalDifference(source, x, y, blue_x, blue_y));
  }
  if (!red_column && !red_row) {
    const float green = native + DifferenceAt(source, x, y, blue_x, blue_y);
    return float3(green - DiagonalDifference(source, x, y, source.red_x, source.red_y), green,
                  native);
  }
  // Green: in a red row the red sites are left and right and the blue sites are above and below.
  const int   red_axis_x = red_row ? 1 : 0;
  const int   red_axis_y = 1 - red_axis_x;
  const float red  = native - AxialDifference(source, x, y, red_axis_x, red_axis_y, source.red_x,
                                              source.red_y);
  const float blue = native - AxialDifference(source, x, y, red_axis_y, red_axis_x, blue_x,
                                              blue_y);
  return float3(red, native, blue);
}

// The linear value of the unit value `unit`: the inverse of the companding curve. An estimate
// below zero is zero.
static float3 UnitToLinear(float3 unit, float toe, float range) {
  const float3 companded = max(unit, float3(0.0f, 0.0f, 0.0f)) * range;
  return companded * (companded + 2.0f * toe);
}

// The crop of the demosaic result into the image of the graph, with the inverse white balance and
// the orientation of the pack kernels of raw_pack.slang.
[shader("compute")]
[numthreads(16, 16, 1)]
void lmmse_pack_crop_inverse_orient(uint3 id: SV_DispatchThreadID,
                                    uniform LmmsePackPushConstants push) {
  const PackOrientParams params = push.params;
  if (id.x >= params.src_width || id.y >= params.src_height) {
    return;
  }
  LmmseSource source;
  source.cfa        = push.cfa;
  source.difference = push.difference;
  source.width      = int(push.width);
  source.height     = int(push.height);
  source.red_x      = int(push.red_x);
  source.red_y      = int(push.red_y);
  const float3 unit = UnitRgbAt(source, int(params.src_x + id.x), int(params.src_y + id.y));
  const float3 rgb  = UnitToLinear(unit, push.toe, push.range);
  destination[OrientedCoord(id.x, id.y, params)] =
      float4(rgb.x * params.scale_r, rgb.y * params.scale_g, rgb.z * params.scale_b, 1.0f);
}

// The demosaic result as R, G, B planes of the CFA size, for the highlight reconstruction.
[shader("compute")]
[numthreads(16, 16, 1)]
void lmmse_rgb_planes(uint3 id: SV_DispatchThreadID, uniform LmmsePlanesPushConstants push) {
  if (id.x >= push.width || id.y >= push.height) {
    return;
  }
  LmmseSource source;
  source.cfa        = push.cfa;
  source.difference = push.difference;
  source.width      = int(push.width);
  source.height     = int(push.height);
  source.red_x      = int(push.red_x);
  source.red_y      = int(push.red_y);
  const float3 unit  = UnitRgbAt(source, int(id.x), int(id.y));
  const float3 rgb   = UnitToLinear(unit, push.toe, push.range);
  const uint   index = id.y * push.width + id.x;
  push.r[index] = rgb.x;
  push.g[index] = rgb.y;
  push.b[index] = rgb.z;
}
