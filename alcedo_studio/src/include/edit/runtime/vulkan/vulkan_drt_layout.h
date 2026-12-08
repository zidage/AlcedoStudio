// Copyright 2026 Yurun Zi
// SPDX-License-Identifier: GPL-3.0-only
// Additional permission under GPLv3 section 7 applies; see the LICENSE file.
#ifndef ALCEDO_VULKAN_DRT_LAYOUT_H
#define ALCEDO_VULKAN_DRT_LAYOUT_H

// The 32-bit word positions of the DRT parameter block of the Vulkan display transform (plan
// #1036, phase VK12): the ACES 2.0 words, the display encoding words, and the ALDRT
// words (aldrt_display_transform_plan.md, phase AL1). The block has 2743 words (10 972
// bytes). `PackVulkanDrtParams` writes it, the Slang kernels of the group
// `drt` read it by device address. The kernels read each value by its word position (no buffer
// record with struct members: the Intel pipeline rule of phase VK4).
//
// The host (C++) and Slang include this file. It has only macros.

// Size of each ACES 2.0 table (TOTAL_TABLE_SIZE of color_utils.hpp).
#define ALCEDO_VK_DRT_TABLE_SIZE 362

// --- The words of one JMh parameter set, from its start ---
#define ALCEDO_VK_DRT_JMH_RGB_TO_CAM16    0
#define ALCEDO_VK_DRT_JMH_CAM16_TO_RGB    9
#define ALCEDO_VK_DRT_JMH_CONE_TO_AAB     18
#define ALCEDO_VK_DRT_JMH_AAB_TO_CONE     27
#define ALCEDO_VK_DRT_JMH_F_L_N           36
#define ALCEDO_VK_DRT_JMH_CZ              37
#define ALCEDO_VK_DRT_JMH_INV_CZ          38
#define ALCEDO_VK_DRT_JMH_A_W_J           39
#define ALCEDO_VK_DRT_JMH_INV_A_W_J       40
#define ALCEDO_VK_DRT_JMH_WORDS           41

// --- The words of the tone scale, from its start ---
#define ALCEDO_VK_DRT_TS_N                0
#define ALCEDO_VK_DRT_TS_N_R              1
#define ALCEDO_VK_DRT_TS_G                2
#define ALCEDO_VK_DRT_TS_T_1              3
#define ALCEDO_VK_DRT_TS_C_T              4
#define ALCEDO_VK_DRT_TS_S_2              5
#define ALCEDO_VK_DRT_TS_U_2              6
#define ALCEDO_VK_DRT_TS_M_2              7
#define ALCEDO_VK_DRT_TS_FORWARD_LIMIT    8
#define ALCEDO_VK_DRT_TS_INVERSE_LIMIT    9
#define ALCEDO_VK_DRT_TS_LOG_PEAK         10
#define ALCEDO_VK_DRT_TS_WORDS            11

// --- The block ---
#define ALCEDO_VK_DRT_METHOD              0  // int: 0 ACES 2.0, 3 ALDRT
#define ALCEDO_VK_DRT_EOTF                1  // int: CE_TF_* of the display encoding
#define ALCEDO_VK_DRT_ACES                2  // the ACES 2.0 parameters

// The ACES 2.0 parameters, from the block start.
#define ALCEDO_VK_DRT_ACES_PEAK_LUMINANCE (ALCEDO_VK_DRT_ACES + 0)
#define ALCEDO_VK_DRT_ACES_INPUT          (ALCEDO_VK_DRT_ACES + 1)
#define ALCEDO_VK_DRT_ACES_REACH          (ALCEDO_VK_DRT_ACES_INPUT + ALCEDO_VK_DRT_JMH_WORDS)
#define ALCEDO_VK_DRT_ACES_LIMIT          (ALCEDO_VK_DRT_ACES_REACH + ALCEDO_VK_DRT_JMH_WORDS)
#define ALCEDO_VK_DRT_ACES_TS             (ALCEDO_VK_DRT_ACES_LIMIT + ALCEDO_VK_DRT_JMH_WORDS)
#define ALCEDO_VK_DRT_ACES_LIMIT_J_MAX    (ALCEDO_VK_DRT_ACES_TS + ALCEDO_VK_DRT_TS_WORDS)
#define ALCEDO_VK_DRT_ACES_MODEL_GAMMA_INV (ALCEDO_VK_DRT_ACES_LIMIT_J_MAX + 1)
#define ALCEDO_VK_DRT_ACES_MID_J          (ALCEDO_VK_DRT_ACES_LIMIT_J_MAX + 2)
#define ALCEDO_VK_DRT_ACES_FOCUS_DIST     (ALCEDO_VK_DRT_ACES_LIMIT_J_MAX + 3)
#define ALCEDO_VK_DRT_ACES_LOWER_HULL_GAMMA_INV (ALCEDO_VK_DRT_ACES_LIMIT_J_MAX + 4)
#define ALCEDO_VK_DRT_ACES_HUE_SEARCH_LO  (ALCEDO_VK_DRT_ACES_LIMIT_J_MAX + 5)  // int
#define ALCEDO_VK_DRT_ACES_HUE_SEARCH_HI  (ALCEDO_VK_DRT_ACES_LIMIT_J_MAX + 6)  // int
#define ALCEDO_VK_DRT_ACES_SAT            (ALCEDO_VK_DRT_ACES_LIMIT_J_MAX + 7)
#define ALCEDO_VK_DRT_ACES_SAT_THR        (ALCEDO_VK_DRT_ACES_LIMIT_J_MAX + 8)
#define ALCEDO_VK_DRT_ACES_COMPR          (ALCEDO_VK_DRT_ACES_LIMIT_J_MAX + 9)
#define ALCEDO_VK_DRT_ACES_CHROMA_COMPRESS_SCALE (ALCEDO_VK_DRT_ACES_LIMIT_J_MAX + 10)
#define ALCEDO_VK_DRT_ACES_TABLE_REACH_M  (ALCEDO_VK_DRT_ACES_LIMIT_J_MAX + 11)
#define ALCEDO_VK_DRT_ACES_TABLE_HUES     (ALCEDO_VK_DRT_ACES_TABLE_REACH_M + ALCEDO_VK_DRT_TABLE_SIZE)
#define ALCEDO_VK_DRT_ACES_TABLE_UPPER_HULL_GAMMA \
  (ALCEDO_VK_DRT_ACES_TABLE_HUES + ALCEDO_VK_DRT_TABLE_SIZE)
// Four words per hue: J, M, h, 0.
#define ALCEDO_VK_DRT_ACES_TABLE_GAMUT_CUSPS \
  (ALCEDO_VK_DRT_ACES_TABLE_UPPER_HULL_GAMMA + ALCEDO_VK_DRT_TABLE_SIZE)
#define ALCEDO_VK_DRT_ACES_END \
  (ALCEDO_VK_DRT_ACES_TABLE_GAMUT_CUSPS + 4 * ALCEDO_VK_DRT_TABLE_SIZE)

// The display encoding, from the block start.
#define ALCEDO_VK_DRT_LIMIT_TO_DISPLAY    ALCEDO_VK_DRT_ACES_END  // 9 floats, row major
#define ALCEDO_VK_DRT_DISPLAY_LINEAR_SCALE (ALCEDO_VK_DRT_LIMIT_TO_DISPLAY + 9)
// The end of the display encoding words.
#define ALCEDO_VK_DRT_ENCODING_END        (ALCEDO_VK_DRT_DISPLAY_LINEAR_SCALE + 1)

// The ALDRT parameters (aldrt::ResolveRuntime), from the block start: floats. Each matrix is 9
// floats, row major, out = M in.
#define ALCEDO_VK_DRT_ALDRT               ALCEDO_VK_DRT_ENCODING_END
#define ALCEDO_VK_DRT_ALDRT_AP1_TO_RENDER (ALCEDO_VK_DRT_ALDRT + 0)
#define ALCEDO_VK_DRT_ALDRT_RENDER_TO_NORM (ALCEDO_VK_DRT_ALDRT + 9)
#define ALCEDO_VK_DRT_ALDRT_RENDER_TO_DISPLAY (ALCEDO_VK_DRT_ALDRT + 18)
#define ALCEDO_VK_DRT_ALDRT_PLANE_YELLOW  (ALCEDO_VK_DRT_ALDRT + 27)  // 3 floats
#define ALCEDO_VK_DRT_ALDRT_PLANE_GREEN   (ALCEDO_VK_DRT_ALDRT + 30)  // 3 floats
#define ALCEDO_VK_DRT_ALDRT_HALF_ZERO_COS (ALCEDO_VK_DRT_ALDRT + 33)  // 4 floats
#define ALCEDO_VK_DRT_ALDRT_HALF_ZERO_SIN (ALCEDO_VK_DRT_ALDRT + 37)  // 4 floats
#define ALCEDO_VK_DRT_ALDRT_CONTRAST      (ALCEDO_VK_DRT_ALDRT + 41)  // g
#define ALCEDO_VK_DRT_ALDRT_TONE_OFFSET   (ALCEDO_VK_DRT_ALDRT + 42)  // -g log2(0.18)
#define ALCEDO_VK_DRT_ALDRT_TONE_A        (ALCEDO_VK_DRT_ALDRT + 43)
#define ALCEDO_VK_DRT_ALDRT_TONE_B        (ALCEDO_VK_DRT_ALDRT + 44)
#define ALCEDO_VK_DRT_ALDRT_HEADROOM      (ALCEDO_VK_DRT_ALDRT + 45)
#define ALCEDO_VK_DRT_ALDRT_PURITY        (ALCEDO_VK_DRT_ALDRT + 46)
#define ALCEDO_VK_DRT_ALDRT_ROLLOFF       (ALCEDO_VK_DRT_ALDRT + 47)
#define ALCEDO_VK_DRT_ALDRT_COUPLING      (ALCEDO_VK_DRT_ALDRT + 48)
#define ALCEDO_VK_DRT_ALDRT_HUE_FLOW      (ALCEDO_VK_DRT_ALDRT + 49)
#define ALCEDO_VK_DRT_ALDRT_HUE_FLOW_GAMUT (ALCEDO_VK_DRT_ALDRT + 50)
#define ALCEDO_VK_DRT_ALDRT_END           (ALCEDO_VK_DRT_ALDRT + 51)

#define ALCEDO_VK_DRT_WORDS               ALCEDO_VK_DRT_ALDRT_END

#endif
