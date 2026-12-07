//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group demosaicnet (plan #1036, phase VK16): the structural kernels of the product tile
// of the DemosaicNet modules, the Slang forms of demosaicnet_pack_reflect_bayer_nhwc4_mono,
// demosaicnet_pack_reflect_xtrans_nhwc4_mono, demosaicnet_unpack_reflect_concat_nhwc4_mono, and of
// demosaicnet_output_rgb_hwc with demosaicnet_assemble_rgb_tile in one kernel
// (decoders/processor/operators/gpu/opencl_shader/demosaicnet_structural.cl). The convolution
// layers are the kernels of src/vulkan/nn/shader (phase VK15).
//
// Buffers are device addresses; the kernels have no binding. The push constant blocks are in
// include/vulkan/vulkan_demosaicnet_kernels.hpp.
//
// Coordinates: the aligned CFA lattice starts at (crop_x, crop_y) of the mono plane and has
// aligned_w x aligned_h samples (a multiple of the CFA period, phase aligned to the training
// origin). A tile starts at the signed lattice position (origin_x, origin_y); a sample outside the
// lattice is its reflect-101 image. The color of a lattice sample is the training-origin table at
// (aligned_y % period, aligned_x % period), 2 bits per entry in colors0..colors2.
//
// The signed gamma 2.2 of the network input and output uses AlcedoPow: GLSL.std.450 pow is not
// precise enough for the shared curves (VK3 record).

#include "vulkan/shader/math.slangh"
#include "../../operators/gpu/vulkan_shader/raw_pack.slangh"

static const float kDemosaicNetEncodeExponent = 1.0f / 2.2f;
static const float kDemosaicNetDecodeExponent = 2.2f;

/// DemosaicNetTilePushConstants (96 bytes): the pack and the unpack kernels.
struct DemosaicNetTilePush {
  uint64_t mono;      // the mono CFA plane: src_w x src_h floats, row-major
  uint64_t output;    // pack: the NHWC4 packed input; unpack: the NHWC4 C6 concat (2 blocks)
  uint64_t residual;  // unpack: the NHWC4 residual (residual_blocks blocks); pack: 0
  int      src_w;
  int      src_h;
  int      crop_x;
  int      crop_y;
  int      aligned_w;
  int      aligned_h;
  int      origin_x;
  int      origin_y;
  int      tile_w;
  int      tile_h;
  int      residual_w;
  int      residual_h;
  int      residual_blocks;
  int      period;
  uint     colors0;  // the colors of the entries 0..15 of the period table, 2 bits each
  uint     colors1;  // 16..31
  uint     colors2;  // 32..35
  uint     reserved;
};

/// DemosaicNetAssemblePushConstants (72 bytes): the tile assembly.
struct DemosaicNetAssemblePush {
  uint64_t input;   // the NHWC4 network output (logical 3 in 1 block): in_w x in_h
  uint64_t canvas;  // the aligned RGBA canvas: canvas_w x canvas_h float4
  int      in_w;
  int      in_h;
  int      crop_left;  // the owned tile starts at (crop_left, crop_top) of the network output
  int      crop_top;
  int      tile_out;   // the owned tile edge
  int      canvas_w;
  int      canvas_h;
  int      dst_x;
  int      dst_y;
  int      owned_w;
  int      owned_h;
  int      src_x0;  // the destination region starts at (src_x0, src_y0) of the owned tile
  int      src_y0;
  int      reserved;
};

/// DemosaicNetAssembleOrientedPushConstants (104 bytes): the tile assembly into the oriented
/// Develop output. The region fields are those of DemosaicNetAssemblePush; params are the crop,
/// the orientation, and the inverse white balance of copy_rgba_crop_inverse_orient (raw_pack.slang).
struct DemosaicNetAssembleOrientedPush {
  uint64_t         input;
  int              in_w;
  int              in_h;
  int              crop_left;
  int              crop_top;
  int              tile_out;
  int              dst_x;  // the region in the aligned lattice: owned_w x owned_h at (dst_x, dst_y)
  int              dst_y;
  int              owned_w;
  int              owned_h;
  int              src_x0;
  int              src_y0;
  int              reserved;
  PackOrientParams params;
};

[[vk::binding(0, 0)]] [vk::image_format("rgba32f")] RWTexture2D<float4> demosaicnet_output;

static int DemosaicNetReflect101(int coordinate, int limit) {
  if (limit <= 1) {
    return 0;
  }
  while (coordinate < 0 || coordinate >= limit) {
    coordinate = coordinate < 0 ? -coordinate : 2 * limit - coordinate - 2;
  }
  return coordinate;
}

static float DemosaicNetSignedPow(float v, float exponent) {
  const float g = AlcedoPow(abs(v), exponent);
  return v < 0.0f ? -g : g;
}

/// The mono sample at tile position (x, y) and its lattice position.
static float DemosaicNetSample(DemosaicNetTilePush p, int x, int y, out int ax, out int ay) {
  ax       = DemosaicNetReflect101(p.origin_x + x, p.aligned_w);
  ay       = DemosaicNetReflect101(p.origin_y + y, p.aligned_h);
  const int sx = p.crop_x + ax;
  const int sy = p.crop_y + ay;
  if (sx < 0 || sy < 0 || sx >= p.src_w || sy >= p.src_h) {
    return 0.0f;
  }
  return *((float*)(p.mono + (uint64_t(uint(sy)) * uint(p.src_w) + uint(sx)) * 4));
}

/// The training-origin color (0, 1, 2) of lattice position (ax, ay). The words are selected with
/// constant indices: a push constant array indexed by a variable gives wrong values on the Intel
/// driver (VK4 record).
static int DemosaicNetColor(DemosaicNetTilePush p, int ax, int ay) {
  const uint index = uint((ay % p.period) * p.period + (ax % p.period));
  const uint word  = index >> 4;
  const uint bits  = word == 0u ? p.colors0 : (word == 1u ? p.colors1 : p.colors2);
  return int((bits >> ((index & 15u) * 2u)) & 3u);
}

static float4* DemosaicNetFloat4At(uint64_t address, uint index) {
  return (float4*)(address + uint64_t(index) * 16);
}

/// Bayer collapse-colors pack: one block, lane py * 2 + px is the encoded sample of the 2 x 2 cell.
[shader("compute")]
[numthreads(16, 16, 1)]
void demosaicnet_pack_bayer_mono(uint3 id: SV_DispatchThreadID, uniform DemosaicNetTilePush push) {
  const int pw = push.tile_w / 2;
  const int ph = push.tile_h / 2;
  const int x  = int(id.x);
  const int y  = int(id.y);
  if (x >= pw || y >= ph) {
    return;
  }
  int         ax = 0;
  int         ay = 0;
  const float v0 = DemosaicNetSample(push, x * 2, y * 2, ax, ay);
  const float v1 = DemosaicNetSample(push, x * 2 + 1, y * 2, ax, ay);
  const float v2 = DemosaicNetSample(push, x * 2, y * 2 + 1, ax, ay);
  const float v3 = DemosaicNetSample(push, x * 2 + 1, y * 2 + 1, ax, ay);
  *DemosaicNetFloat4At(push.output, uint(y * pw + x)) =
      float4(DemosaicNetSignedPow(v0, kDemosaicNetEncodeExponent),
             DemosaicNetSignedPow(v1, kDemosaicNetEncodeExponent),
             DemosaicNetSignedPow(v2, kDemosaicNetEncodeExponent),
             DemosaicNetSignedPow(v3, kDemosaicNetEncodeExponent));
}

/// X-Trans space-to-depth pack: block c holds the encoded samples of color c of the 2 x 2 cell
/// (lane py * 2 + px), 0 for the other colors.
[shader("compute")]
[numthreads(16, 16, 1)]
void demosaicnet_pack_xtrans_mono(uint3 id: SV_DispatchThreadID, uniform DemosaicNetTilePush push) {
  const int pw = push.tile_w / 2;
  const int ph = push.tile_h / 2;
  const int x  = int(id.x);
  const int y  = int(id.y);
  if (x >= pw || y >= ph) {
    return;
  }
  float values[4];
  int   colors[4];
  [ForceUnroll]
  for (int lane = 0; lane < 4; ++lane) {
    int         ax = 0;
    int         ay = 0;
    const float v  = DemosaicNetSample(push, x * 2 + (lane & 1), y * 2 + (lane >> 1), ax, ay);
    values[lane]   = DemosaicNetSignedPow(v, kDemosaicNetEncodeExponent);
    colors[lane]   = DemosaicNetColor(push, ax, ay);
  }
  const uint base = uint(y * pw + x) * 3u;
  [ForceUnroll]
  for (int cb = 0; cb < 3; ++cb) {
    *DemosaicNetFloat4At(push.output, base + uint(cb)) =
        float4(colors[0] == cb ? values[0] : 0.0f, colors[1] == cb ? values[1] : 0.0f,
               colors[2] == cb ? values[2] : 0.0f, colors[3] == cb ? values[3] : 0.0f);
  }
}

/// The residual unpack and the mosaic concat: the C6 input of the post layer (2 blocks) at twice
/// the residual size, centered in the tile. Channels 0..2: the encoded sample in its color
/// channel; 3..5: the residual channels g * 4 + sub_y * 2 + sub_x; 6, 7: 0.
[shader("compute")]
[numthreads(16, 16, 1)]
void demosaicnet_unpack_concat_mono(uint3 id: SV_DispatchThreadID,
                                    uniform DemosaicNetTilePush push) {
  const int up_w = push.residual_w * 2;
  const int up_h = push.residual_h * 2;
  const int x    = int(id.x);
  const int y    = int(id.y);
  if (x >= up_w || y >= up_h) {
    return;
  }
  const int   crop_tx = (push.tile_w - up_w) / 2;
  const int   crop_ty = (push.tile_h - up_h) / 2;
  int         ax      = 0;
  int         ay      = 0;
  const float v       = DemosaicNetSample(push, x + crop_tx, y + crop_ty, ax, ay);
  const int   color   = DemosaicNetColor(push, ax, ay);
  const float encoded = DemosaicNetSignedPow(v, kDemosaicNetEncodeExponent);

  // Residual channel g * 4 + sub (sub = sub_y * 2 + sub_x) is lane sub of block g.
  const int  sub      = (y & 1) * 2 + (x & 1);
  const uint residual = uint((y >> 1) * push.residual_w + (x >> 1)) * uint(push.residual_blocks);
  float      r[3];
  [ForceUnroll]
  for (int g = 0; g < 3; ++g) {
    const float4 block = *DemosaicNetFloat4At(push.residual, residual + uint(g));
    r[g] = sub == 0 ? block.x : (sub == 1 ? block.y : (sub == 2 ? block.z : block.w));
  }
  const uint out = uint(y * up_w + x) * 2u;
  *DemosaicNetFloat4At(push.output, out) =
      float4(color == 0 ? encoded : 0.0f, color == 1 ? encoded : 0.0f,
             color == 2 ? encoded : 0.0f, r[0]);
  *DemosaicNetFloat4At(push.output, out + 1u) = float4(r[1], r[2], 0.0f, 0.0f);
}

/// The owned region of one tile into the RGBA canvas: the network output at the owned tile
/// position, gamma decoded, alpha 1 (the OpenCL output_rgb_hwc and assemble_rgb_tile in one).
[shader("compute")]
[numthreads(16, 16, 1)]
void demosaicnet_assemble_rgba(uint3 id: SV_DispatchThreadID,
                               uniform DemosaicNetAssemblePush push) {
  const int x = int(id.x);
  const int y = int(id.y);
  if (x >= push.owned_w || y >= push.owned_h) {
    return;
  }
  const int dx = push.dst_x + x;
  const int dy = push.dst_y + y;
  if (dx < 0 || dy < 0 || dx >= push.canvas_w || dy >= push.canvas_h) {
    return;
  }
  const int sx = push.src_x0 + x;
  const int sy = push.src_y0 + y;
  if (sx < 0 || sy < 0 || sx >= push.tile_out || sy >= push.tile_out) {
    return;
  }
  const int ix = sx + push.crop_left;
  const int iy = sy + push.crop_top;
  if (ix >= push.in_w || iy >= push.in_h) {
    return;
  }
  const float4 v = *DemosaicNetFloat4At(push.input, uint(iy * push.in_w + ix));
  *DemosaicNetFloat4At(push.canvas, uint(dy * push.canvas_w + dx)) =
      float4(DemosaicNetSignedPow(v.x, kDemosaicNetDecodeExponent),
             DemosaicNetSignedPow(v.y, kDemosaicNetDecodeExponent),
             DemosaicNetSignedPow(v.z, kDemosaicNetDecodeExponent), 1.0f);
}

/// The owned region of one tile into the Develop output (binding 0): the texels of the region
/// inside the crop of params, gamma decoded, scaled by the inverse white balance, at their
/// oriented position, alpha 1. The values are those of demosaicnet_assemble_rgba followed by
/// copy_rgba_crop_inverse_orient, without the aligned canvas.
[shader("compute")]
[numthreads(16, 16, 1)]
void demosaicnet_assemble_oriented(uint3 id: SV_DispatchThreadID,
                                   uniform DemosaicNetAssembleOrientedPush push) {
  const int x = int(id.x);
  const int y = int(id.y);
  if (x >= push.owned_w || y >= push.owned_h) {
    return;
  }
  const PackOrientParams params = push.params;
  const int cx = push.dst_x + x - int(params.src_x);
  const int cy = push.dst_y + y - int(params.src_y);
  if (cx < 0 || cy < 0 || cx >= int(params.src_width) || cy >= int(params.src_height)) {
    return;
  }
  const int sx = push.src_x0 + x;
  const int sy = push.src_y0 + y;
  if (sx < 0 || sy < 0 || sx >= push.tile_out || sy >= push.tile_out) {
    return;
  }
  const int ix = sx + push.crop_left;
  const int iy = sy + push.crop_top;
  if (ix >= push.in_w || iy >= push.in_h) {
    return;
  }
  const float4 v = *DemosaicNetFloat4At(push.input, uint(iy * push.in_w + ix));
  demosaicnet_output[OrientedCoord(uint(cx), uint(cy), params)] =
      float4(DemosaicNetSignedPow(v.x, kDemosaicNetDecodeExponent) * params.scale_r,
             DemosaicNetSignedPow(v.y, kDemosaicNetDecodeExponent) * params.scale_g,
             DemosaicNetSignedPow(v.z, kDemosaicNetDecodeExponent) * params.scale_b, 1.0f);
}
