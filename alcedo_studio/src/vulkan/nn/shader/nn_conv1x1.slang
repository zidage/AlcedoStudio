//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group nn_conv1x1 (plan #1036, phase VK15): the 1x1 convolution of
// demosaicnet_conv1x1_nhwc4 (decoders/processor/operators/gpu/opencl_shader/demosaicnet_conv.cl).
// The push constant block is NnConv1x1Push of nn_conv.slangh; the weights are "IO4i4o" with the
// output blocks of the layer: float4 index (in_block * out_blocks + out_block) * 4 + in_lane.

// The 3x3 parameters of nn_conv.slangh; this group has no 3x3 kernel.
#define NN_OB 8
#define NN_PX 1
#define NN_PG 16
#define NN_CG 1
#include "nn_conv.slangh"

#define NN_1X1_MAX_OUT_BLOCKS 8

/// 1x1 convolution, bias, ReLU when apply_relu is not 0: at most 8 output blocks. One lane owns
/// one pixel and every output block, so it reads each input float4 once.
[shader("compute")]
[numthreads(16, 8, 1)]
void nn_conv1x1_nhwc4(uint3 id: SV_DispatchThreadID, uniform NnConv1x1Push push) {
  const int x = int(id.x);
  const int y = int(id.y);
  const int n = int(id.z);
  if (x >= push.width || y >= push.height || n >= push.batch) return;
  const uint pixel   = uint((n * push.height + y) * push.width + x);
  float4*    input   = NnFloat4At(push.input);
  float4*    weights = NnFloat4At(push.weights);

  float4 acc[NN_1X1_MAX_OUT_BLOCKS];
  [ForceUnroll]
  for (int ob = 0; ob < NN_1X1_MAX_OUT_BLOCKS; ++ob) {
    acc[ob] = float4(0.0);
  }
  for (int ib = 0; ib < push.in_blocks; ++ib) {
    const float4 v =
        NnMaskLanes(input[pixel * uint(push.in_blocks) + uint(ib)], ib, push.in_logical);
    [ForceUnroll]
    for (int ob = 0; ob < NN_1X1_MAX_OUT_BLOCKS; ++ob) {
      if (ob < push.out_blocks) {
        const uint w = uint((ib * push.out_blocks + ob) * 4);
        NnMultiplyAdd(acc[ob], v, weights[w + 0], weights[w + 1], weights[w + 2], weights[w + 3]);
      }
    }
  }
  float4* output = NnFloat4At(push.output);
  [ForceUnroll]
  for (int ob = 0; ob < NN_1X1_MAX_OUT_BLOCKS; ++ob) {
    if (ob < push.out_blocks) {
      float4 value = acc[ob] + NnBias(push.bias, ob, push.out_logical);
      if (push.apply_relu != 0) value = max(value, float4(0.0));
      output[pixel * uint(push.out_blocks) + uint(ob)] = NnMaskLanes(value, ob, push.out_logical);
    }
  }
}
