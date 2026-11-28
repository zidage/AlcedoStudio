//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group nn_conv_o8 (plan #1036, phase VK15): the convolution layers of nn_conv.slangh
// with 8 output channel blocks (32 channels, the X-Trans DemosaicNet width).

#define NN_OB 8
#define NN_PX 4
#define NN_LANES_Y 8
#define NN_PG 8
#define NN_CG 4
#include "nn_conv.slangh"

/// 3x3 stride-1 convolution, bias, ReLU: at most 8 output blocks, any number of input blocks.
[shader("compute")]
[numthreads(NN_LANES_X, NN_LANES_Y, 1)]
void nn_conv3x3_nhwc4_o8(uint3 group: SV_GroupID, uint3 local: SV_GroupThreadID,
                         uniform NnConv3x3Push push) {
  NnConv3x3(push, push.in_blocks, push.in_logical, group, local);
}

/// The post 3x3 of DemosaicNet: logical 6 in exactly 2 input blocks (the host checks). The block
/// count is the push constant value: as a compile-time 2 the Apple M4 (MoltenVK) ran the layer 20
/// times slower (VK16 record).
[shader("compute")]
[numthreads(NN_LANES_X, NN_LANES_Y, 1)]
void nn_conv3x3_c6_nhwc4_o8(uint3 group: SV_GroupID, uint3 local: SV_GroupThreadID,
                            uniform NnConv3x3Push push) {
  NnConv3x3(push, push.in_blocks, push.in_logical, group, local);
}

/// The post 3x3 and the output 1x1 of DemosaicNet in one kernel.
[shader("compute")]
[numthreads(NN_LANES_X, NN_LANES_Y, 1)]
void nn_post_output_nhwc4_o8(uint3 group: SV_GroupID, uint3 local: SV_GroupThreadID,
                             uniform NnPostOutputPush push) {
  NnPostOutput(push, group, local);
}

/// The output 1x1 of DemosaicNet: 8 input blocks to logical 3 in one block.
[shader("compute")]
[numthreads(16, 8, 1)]
void nn_conv1x1_out3_nhwc4_i8(uint3 id: SV_DispatchThreadID, uniform NnConv1x1Push push) {
  NnConv1x1Out3(push, id);
}

/// The residual 1x1 of DemosaicNet: 8 input blocks to 12 channels (3 blocks).
[shader("compute")]
[numthreads(NN_1X1_PIXELS * 3, 1, 1)]
void nn_conv1x1_residual_nhwc4_i8(uint3 group: SV_GroupID, uint lane: SV_GroupIndex,
                                     uniform NnConv1x1Push push) {
  NnConv1x1Staged<8, 3>(push, group, lane);
}
