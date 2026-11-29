//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group film_print_scan (plan #1036, phase VK14): FP6 of print material Negative Scan,
// the kernels of opencl/shader/film_print_scan.cl (the scan density T of the scanner table, the
// point form of film_print_math.h to linear AP1, then the display transform of drt_display.slangh)
// and the two passes of the prescan of rule 'frame_auto_colour' of film_print.cl, with the same
// arithmetic in the same order. The names, the bindings, and the push constant layouts are in
// include/vulkan/vulkan_film_print_scan_kernels.hpp.
//
// The dye amounts after FP5 and the middle image of the prescan are row-major float arrays with 3
// floats per pixel in the transient arena of the render (a device address). The prescan is an
// RGBA32F storage image (a canonical result). The scene and the display output are a cached
// RGBA32F storage image or a scene-work member (an RGBA32F row-major buffer): a kernel reads or
// writes the buffer when its address is not 0, else the image of its binding.

#include "edit/runtime/vulkan/shader/drt_display.slangh"
#include "edit/runtime/vulkan/shader/film_grain.slangh"
#include "edit/runtime/vulkan/shader/film_print.slangh"

[[vk::binding(0, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> scene_image;
[[vk::binding(1, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> destination_image;
[[vk::binding(2, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> prescan_image;

/// Work items of one window of the horizontal prescan pass (FILM_PRESCAN_LANES of film_print.cl).
static const int kFilmPrescanLanes = 32;

struct PrescanRowsPush {  // 56 bytes
  uint64_t amounts;
  uint64_t table;    // the scanner table
  uint64_t windows;  // int32: first and count of each column window, then of each row window
  uint64_t middle;
  uint64_t params;
  int      width;
  int      height;
  int      columns;
  int      reserved;
};

struct PrescanColumnsPush {  // 32 bytes
  uint64_t middle;
  uint64_t windows;
  int      columns;
  int      height;
  int      rows;
  int      reserved;
};

struct ScanDisplayPush {  // 72 bytes
  uint64_t amounts;
  uint64_t scene;        // float4 row-major, or 0: scene_image (for alpha)
  uint64_t destination;  // float4 row-major, or 0: destination_image
  uint64_t table;        // the scanner table
  uint64_t params;       // FilmKernelParams
  uint64_t scan;         // FilmKernelNegativeScan (12 floats), then the DRT block
  uint64_t grain;        // FilmGrainFieldParams, then FilmGrainNegativeParams; 0 without grain
  int      width;
  int      height;
  int      linear_output;  // 1: the linear AP1 of the form, for a test of that form
  int      reserved;
};

/// The words of FilmKernelNegativeScan: slope[3], offset[3], scale[3], floor[3].
static const uint kScanSlope  = 0u;
static const uint kScanOffset = 3u;
static const uint kScanScale  = 6u;
static const uint kScanFloor  = 9u;
/// The DRT block follows the 48 bytes of the terms.
static const uint kScanDrtOffset = 48u;

static float4* Float4At(uint64_t address) { return (float4*)address; }
static int     WindowAt(uint64_t windows, int index) { return *((int*)(windows + uint64_t(index) * 4u)); }

// ---- Prescan -----------------------------------------------------------------------------------

groupshared float g_prescan_sums[3 * kFilmPrescanLanes];

/// The prescan of Negative Scan, horizontal pass (`film_negative_scan::ReduceFrame`): per row of the
/// render and output column, the mean of the scan density T over the window of the column. One
/// workgroup of 32 lanes covers one window (group j of dimension 0, row y of dimension 1), so the
/// reads of a group are adjacent; the group adds its sums in shared memory.
[shader("compute")]
[numthreads(32, 1, 1)]
void film_print_scan_prescan_rows(uint3 group: SV_GroupID, uint3 local: SV_GroupThreadID,
                                  uniform PrescanRowsPush push) {
  const int lane  = int(local.x);
  const int j     = int(group.x);
  const int y     = int(group.y);
  float     r     = 0.0f;
  float     g     = 0.0f;
  float     b     = 0.0f;
  int       count = 1;
  if (j < push.columns && y < push.height) {
    const int first = WindowAt(push.windows, j);
    count           = WindowAt(push.windows, push.columns + j);
    for (int x = first + lane; x < first + count; x += kFilmPrescanLanes) {
      const float3 t = FilmReadRecordTable(push.params, push.table,
                                           FilmLoad(push.amounts, uint(y * push.width + x)));
      r += t.x;
      g += t.y;
      b += t.z;
    }
  }
  g_prescan_sums[lane]                         = r;
  g_prescan_sums[kFilmPrescanLanes + lane]     = g;
  g_prescan_sums[2 * kFilmPrescanLanes + lane] = b;
  GroupMemoryBarrierWithGroupSync();
  for (int offset = kFilmPrescanLanes / 2; offset > 0; offset /= 2) {
    if (lane < offset) {
      g_prescan_sums[lane] += g_prescan_sums[lane + offset];
      g_prescan_sums[kFilmPrescanLanes + lane] += g_prescan_sums[kFilmPrescanLanes + lane + offset];
      g_prescan_sums[2 * kFilmPrescanLanes + lane] +=
          g_prescan_sums[2 * kFilmPrescanLanes + lane + offset];
    }
    GroupMemoryBarrierWithGroupSync();
  }
  if (lane == 0 && j < push.columns && y < push.height) {
    const float scale = 1.0f / float(count);
    FilmStore(push.middle, uint(y * push.columns + j),
              float3(g_prescan_sums[0] * scale, g_prescan_sums[kFilmPrescanLanes] * scale,
                     g_prescan_sums[2 * kFilmPrescanLanes] * scale));
  }
}

/// The vertical pass of the prescan: per output pixel, the mean of the middle image over the window
/// of the row, to the canonical result.
[shader("compute")]
[numthreads(16, 16, 1)]
void film_print_scan_prescan_columns(uint3 id: SV_DispatchThreadID,
                                     uniform PrescanColumnsPush push) {
  const int j = int(id.x);
  const int i = int(id.y);
  if (j >= push.columns || i >= push.rows) return;
  const int first = WindowAt(push.windows, 2 * push.columns + i);
  const int count = WindowAt(push.windows, 2 * push.columns + push.rows + i);
  float     r     = 0.0f;
  float     g     = 0.0f;
  float     b     = 0.0f;
  for (int y = first; y < first + count; ++y) {
    const float3 value = FilmLoad(push.middle, uint(y * push.columns + j));
    r += value.x;
    g += value.y;
    b += value.z;
  }
  const float scale = 1.0f / float(count);
  prescan_image[uint2(uint(j), uint(i))] = float4(r * scale, g * scale, b * scale, 1.0f);
}

// ---- FP6 ---------------------------------------------------------------------------------------

/// One channel of FilmKernelNegativeScanPixel.
static float FilmScanChannel(uint64_t scan, uint k, float t) {
  const float e = 0.18f * AlcedoExp(2.302585092994046f *
                                    (FilmF(scan, kScanSlope + k) * t + FilmF(scan, kScanOffset + k)));
  return FilmMax(FilmF(scan, kScanScale + k) * (e - FilmF(scan, kScanFloor + k)), 0.0f);
}

/// FP6 of Negative Scan at pixel (@p x, @p y) with the record @p record (FilmScanDisplayPixel of
/// film_print_scan.cl).
static void FilmScanDisplayPixel(ScanDisplayPush push, float3 record, int x, int y) {
  const uint   index  = uint(y * push.width + x);
  const uint2  texel  = uint2(uint(x), uint(y));
  const float3 t      = FilmReadRecordTable(push.params, push.table, record);
  const float3 linear = float3(FilmScanChannel(push.scan, 0u, t.x), FilmScanChannel(push.scan, 1u, t.y),
                               FilmScanChannel(push.scan, 2u, t.z));
  const float  alpha  = push.scene != 0u ? Float4At(push.scene)[index].w : scene_image[texel].w;
  float4       output = float4(linear, alpha);
  if (push.linear_output == 0) {
    output = float4(DrtDisplayPixel(linear, push.scan + kScanDrtOffset), alpha);
  }
  if (push.destination != 0u) {
    Float4At(push.destination)[index] = output;
  } else {
    destination_image[texel] = output;
  }
}

[shader("compute")]
[numthreads(16, 16, 1)]
void film_print_scan_display(uint3 id: SV_DispatchThreadID, uniform ScanDisplayPush push) {
  const int x = int(id.x);
  const int y = int(id.y);
  if (x >= push.width || y >= push.height) return;
  FilmScanDisplayPixel(push, FilmLoad(push.amounts, uint(y * push.width + x)), x, y);
}

/// FP6 of Negative Scan with the grain of the negative (film_print_scan_display_grain), in the
/// steps of film_grain.slangh, as film_print_display_grain: the grain goes into the record of each
/// pixel before the read of the scanner table.
[shader("compute")]
[numthreads(16, 16, 1)]
void film_print_scan_display_grain(uint3 group: SV_GroupID, uint3 local: SV_GroupThreadID,
                                   uniform ScanDisplayPush push) {
  const int lane = int(local.y) * ALCEDO_VK_FG_TILE + int(local.x);
  GrainCopyWords(push.grain, ALCEDO_VK_FG_FIELD_WORDS + ALCEDO_VK_FG_NEGATIVE_WORDS, lane);
  const int halo = GrainHalo();
  GrainTileAcross(halo, ALCEDO_VK_FG_NEGATIVE_TILE_ROWS, int(group.x), int(group.y), lane);

  const int x = int(group.x) * ALCEDO_VK_FG_TILE + int(local.x);
  if (x >= push.width) return;
  for (int half_index = 0; half_index < ALCEDO_VK_FG_NEGATIVE_TILE_ROWS / ALCEDO_VK_FG_TILE;
       ++half_index) {
    const int tile_row = int(local.y) + half_index * ALCEDO_VK_FG_TILE;
    const int y        = int(group.y) * ALCEDO_VK_FG_NEGATIVE_TILE_ROWS + tile_row;
    if (y >= push.height) return;
    const float3 grain =
        GrainTileGrain(halo, ALCEDO_VK_FG_NEGATIVE_TILE_ROWS, tile_row, int(local.x));
    const float3 record =
        GrainNegativeRecord(FilmLoad(push.amounts, uint(y * push.width + x)), grain);
    FilmScanDisplayPixel(push, record, x, y);
  }
}
