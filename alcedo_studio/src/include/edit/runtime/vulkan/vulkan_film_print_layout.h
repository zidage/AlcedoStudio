// Copyright 2026 Yurun Zi
// SPDX-License-Identifier: GPL-3.0-only
// Additional permission under GPLv3 section 7 applies; see the LICENSE file.
#ifndef ALCEDO_VULKAN_FILM_PRINT_LAYOUT_H
#define ALCEDO_VULKAN_FILM_PRINT_LAYOUT_H

// The 32-bit word positions of the fixed values of the Vulkan film print (plan #1036, phase VK13):
// `FilmKernelParams` (film_print_math.h, 416 bytes), `FilmBlurKernel` (1552 bytes), and
// `FilmNarrowKernel` (76 bytes) of film_print_plan.hpp. The host uploads these structs with no
// change; the Slang kernels of the group `film_print` read each value by its word position from
// the device address of the struct (no buffer record with struct members: the Intel pipeline rule
// of phase VK4). vulkan_film_print_pass.cpp checks each position against `offsetof`.
//
// The host (C++) and Slang include this file. It has only macros.

// --- FilmKernelParams: floats ---
#define ALCEDO_VK_FP_AP1_TO_XYZ              0   // 9, row major
#define ALCEDO_VK_FP_LOCUS_WHITE             9   // 2
#define ALCEDO_VK_FP_LOCUS_KEEP              11
#define ALCEDO_VK_FP_LOCUS_INNER_SQUARED     12
#define ALCEDO_VK_FP_UV_SCALE                13  // 2
#define ALCEDO_VK_FP_LAYER_GAIN              15  // 3
#define ALCEDO_VK_FP_CURVE_OFFSET            18  // 3
#define ALCEDO_VK_FP_CURVE_STEP              21
#define ALCEDO_VK_FP_INHIBITION_K            22  // 9, row major
#define ALCEDO_VK_FP_INHIBITION_IMAGE_K      31  // 9, row major
#define ALCEDO_VK_FP_INHIBITION_POINT_K      40  // 9, row major
#define ALCEDO_VK_FP_INHIBITION_OFFSET       49  // 3
#define ALCEDO_VK_FP_INHIBITION_STEP         52
#define ALCEDO_VK_FP_PRINT_START             53  // 3
#define ALCEDO_VK_FP_PRINT_STEP              56  // 3
#define ALCEDO_VK_FP_XYZ_TO_DISPLAY          59  // 9, row major
#define ALCEDO_VK_FP_GAMUT_THRESHOLD         68  // 3
#define ALCEDO_VK_FP_GAMUT_SCALE             71  // 3
#define ALCEDO_VK_FP_GAMUT_POWER             74
#define ALCEDO_VK_FP_NEGATIVE_GRADE_GREY     75  // 3
#define ALCEDO_VK_FP_DISPLAY_LUMINANCE       78  // 3
#define ALCEDO_VK_FP_DISPLAY_SURROUND_POWER  81

// --- FilmKernelParams: 32-bit unsigned integers ---
#define ALCEDO_VK_FP_LOCUS_FACETS            82
#define ALCEDO_VK_FP_UV_NODES                83
#define ALCEDO_VK_FP_CURVE_STORED            84
#define ALCEDO_VK_FP_CURVE_LENGTHS           85  // 3
#define ALCEDO_VK_FP_INHIBITION_STORED       88
#define ALCEDO_VK_FP_INHIBITION_LENGTHS      89  // 3
#define ALCEDO_VK_FP_INHIBITION_HAS_IMAGE    92
#define ALCEDO_VK_FP_INHIBITION_HAS_POINT    93
#define ALCEDO_VK_FP_PRINT_EDGE              94
#define ALCEDO_VK_FP_CURVES_OFFSET           95
#define ALCEDO_VK_FP_INHIBITION_VALUES_OFFSET 96
#define ALCEDO_VK_FP_NORMALS_OFFSET          97
#define ALCEDO_VK_FP_ROOM_OFFSET             98
#define ALCEDO_VK_FP_DISPLAY_ENCODING        99
#define ALCEDO_VK_FP_CINEMA_LOOK             100
#define ALCEDO_VK_FP_NEGATIVE_GRADE          101
#define ALCEDO_VK_FP_LIGHT_TABLE             102
#define ALCEDO_VK_FP_SCAN                    103
#define ALCEDO_VK_FP_WORDS                   104

// --- FilmBlurKernel: radius, then weights[3][ALCEDO_VK_FP_BLUR_TAPS] ---
#define ALCEDO_VK_FP_BLUR_TAPS               129  // kFilmBlurMaxRadius + 1
#define ALCEDO_VK_FP_BLUR_RADIUS             0
#define ALCEDO_VK_FP_BLUR_WEIGHTS            1
#define ALCEDO_VK_FP_BLUR_WORDS              (1 + 3 * ALCEDO_VK_FP_BLUR_TAPS)

// --- FilmNarrowKernel: radius, then x[3][ALCEDO_VK_FP_NARROW_TAPS], y[3][...] ---
#define ALCEDO_VK_FP_NARROW_TAPS             3  // kFilmNarrowSpreadMaxRadius + 1
#define ALCEDO_VK_FP_NARROW_RADIUS           0
#define ALCEDO_VK_FP_NARROW_X                1
#define ALCEDO_VK_FP_NARROW_Y                (1 + 3 * ALCEDO_VK_FP_NARROW_TAPS)
#define ALCEDO_VK_FP_NARROW_WORDS            (1 + 6 * ALCEDO_VK_FP_NARROW_TAPS)

// The values of `mode` of film_print_canvas_reduce (FILM_CANVAS_* of film_print.cl).
#define ALCEDO_VK_FP_CANVAS_VALUE            0  // The exposure, for Halation
#define ALCEDO_VK_FP_CANVAS_TRANSMITTANCE    1  // 10^-a of the amounts, for the Enlarger flare
#define ALCEDO_VK_FP_CANVAS_DISPLAY_LIGHT    2  // Linear display light, for the loupe flare

#endif
