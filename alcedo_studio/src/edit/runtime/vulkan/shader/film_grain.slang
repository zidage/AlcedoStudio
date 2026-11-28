//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group film_grain (plan #1036, phase VK14): the DRT/Post Film Grain of ACES 2.0 and
// OpenDRT (film_grain_post_rgba32f of opencl/shader/film_grain_post.cl) and the grain in the
// negative of the film print alone (film_grain_negative_amounts of film_grain_negative.cl), with
// the steps of film_grain.slangh. The names, the bindings, and the push constant layouts are in
// include/vulkan/vulkan_film_grain_kernels.hpp.
//
// Each 16 x 16 workgroup makes the noise of the reference pixels of its tile with a halo of the
// largest blur radius in shared memory, so a viewport region has the grain of the same region of
// the full frame. The display images are a cached RGBA32F storage image or a scene-work member (an
// RGBA32F row-major buffer): a kernel reads or writes the buffer when its address is not 0, else
// the image of its binding.

#include "edit/runtime/vulkan/shader/film_grain.slangh"

[[vk::binding(0, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> source_image;
[[vk::binding(1, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> destination_image;

struct PostPush {  // 32 bytes
  uint64_t source;       // float4 row-major, or 0: source_image
  uint64_t destination;  // float4 row-major, or 0: destination_image
  uint64_t data;         // FilmGrainFieldParams, then FilmGrainPostParams
  uint     width;
  uint     height;
};

struct NegativeAmountsPush {  // 24 bytes
  uint64_t amounts;  // 3 floats per pixel, row by row, in place
  uint64_t data;     // FilmGrainFieldParams, then FilmGrainNegativeParams
  uint     width;
  uint     height;
};

static float4* Float4At(uint64_t address) { return (float4*)address; }

/// The DRT/Post Film Grain: one tile of 16 x 16 pixels per workgroup.
[shader("compute")]
[numthreads(16, 16, 1)]
void film_grain_post_rgba32f(uint3 group: SV_GroupID, uint3 local: SV_GroupThreadID,
                             uniform PostPush push) {
  const int lane = int(local.y) * ALCEDO_VK_FG_TILE + int(local.x);
  GrainCopyWords(push.data, ALCEDO_VK_FG_FIELD_WORDS + ALCEDO_VK_FG_POST_WORDS, lane);
  const int halo = GrainHalo();
  GrainTileAcross(halo, ALCEDO_VK_FG_POST_TILE_ROWS, int(group.x), int(group.y), lane);

  const uint x = group.x * ALCEDO_VK_FG_TILE + local.x;
  const uint y = group.y * ALCEDO_VK_FG_TILE + local.y;
  if (x >= push.width || y >= push.height) return;
  const float3 grain =
      GrainTileGrain(halo, ALCEDO_VK_FG_POST_TILE_ROWS, int(local.y), int(local.x));
  const uint   index = y * push.width + x;
  const float4 pixel = push.source != 0u ? Float4At(push.source)[index] : source_image[uint2(x, y)];
  const float4 output = float4(GrainPostPixel(pixel.xyz, grain), pixel.w);
  if (push.destination != 0u) {
    Float4At(push.destination)[index] = output;
  } else {
    destination_image[uint2(x, y)] = output;
  }
}

/// The grain in the negative alone: each workgroup covers 16 x 32 pixels, each lane the pixels of
/// rows r and r + 16 of its column. Each lane reads and writes only its own pixels.
[shader("compute")]
[numthreads(16, 16, 1)]
void film_grain_negative_amounts(uint3 group: SV_GroupID, uint3 local: SV_GroupThreadID,
                                 uniform NegativeAmountsPush push) {
  const int lane = int(local.y) * ALCEDO_VK_FG_TILE + int(local.x);
  GrainCopyWords(push.data, ALCEDO_VK_FG_FIELD_WORDS + ALCEDO_VK_FG_NEGATIVE_WORDS, lane);
  const int halo = GrainHalo();
  GrainTileAcross(halo, ALCEDO_VK_FG_NEGATIVE_TILE_ROWS, int(group.x), int(group.y), lane);

  const uint x = group.x * ALCEDO_VK_FG_TILE + local.x;
  if (x >= push.width) return;
  for (int half_index = 0; half_index < ALCEDO_VK_FG_NEGATIVE_TILE_ROWS / ALCEDO_VK_FG_TILE;
       ++half_index) {
    const int  tile_row = int(local.y) + half_index * ALCEDO_VK_FG_TILE;
    const uint y        = group.y * ALCEDO_VK_FG_NEGATIVE_TILE_ROWS + uint(tile_row);
    if (y >= push.height) return;
    const float3 grain =
        GrainTileGrain(halo, ALCEDO_VK_FG_NEGATIVE_TILE_ROWS, tile_row, int(local.x));
    float* texel  = (float*)(push.amounts + uint64_t(y * push.width + x) * 12u);
    const float3 result = GrainNegativeRecord(float3(texel[0], texel[1], texel[2]), grain);
    texel[0]      = result.x;
    texel[1]      = result.y;
    texel[2]      = result.z;
  }
}
