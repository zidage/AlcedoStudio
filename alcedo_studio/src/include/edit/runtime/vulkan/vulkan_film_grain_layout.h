// Copyright 2026 Yurun Zi
// SPDX-License-Identifier: GPL-3.0-only
// Additional permission under GPLv3 section 7 applies; see the LICENSE file.
#ifndef ALCEDO_VULKAN_FILM_GRAIN_LAYOUT_H
#define ALCEDO_VULKAN_FILM_GRAIN_LAYOUT_H

// The 32-bit word positions of the fixed values of the Vulkan film grain (plan #1036, phase VK14):
// `FilmGrainFieldParams` (film_grain_field.h, 388 bytes), then `FilmGrainPostParams`
// (film_grain_post.h, 612 bytes) or `FilmGrainNegativeParams` (film_grain_negative.h, 616 bytes),
// in one value buffer. The host uploads these structs with no change; each workgroup of a Slang
// grain kernel copies the words into shared memory and reads each value by its word position (no
// buffer record with struct members: the Intel pipeline rule of phase VK4).
// vulkan_film_grain_pass.cpp checks each position against `offsetof` and each tile constant against
// film_grain_tile.h.
//
// The host (C++) and Slang include this file. It has only macros.

// --- FilmGrainFieldParams ---
#define ALCEDO_VK_FG_RENDER_TO_REFERENCE   0  // 6: m00 m01 tx m10 m11 ty
#define ALCEDO_VK_FG_SEED                  6  // uint
#define ALCEDO_VK_FG_AGGREGATE             7  // uint
#define ALCEDO_VK_FG_INVERSE_AGGREGATE     8
#define ALCEDO_VK_FG_HALO                  9   // int
#define ALCEDO_VK_FG_RADIUS                10  // 3 ints
#define ALCEDO_VK_FG_WEIGHTS               13  // 3 x ALCEDO_VK_FG_TAPS
#define ALCEDO_VK_FG_INVERSE_WEIGHT_SQUARE 88  // 3
#define ALCEDO_VK_FG_MIX                   91  // 6: l00 l10 l11 l20 l21 l22
#define ALCEDO_VK_FG_FIELD_WORDS           97

// --- FilmGrainCurve (segment form), from its first word ---
#define ALCEDO_VK_FG_CURVE_FIRST_SIGMA     0
#define ALCEDO_VK_FG_CURVE_START           1   // ALCEDO_VK_FG_SEGMENTS
#define ALCEDO_VK_FG_CURVE_INVERSE_WIDTH   16  // ALCEDO_VK_FG_SEGMENTS
#define ALCEDO_VK_FG_CURVE_DELTA           31  // ALCEDO_VK_FG_SEGMENTS
#define ALCEDO_VK_FG_CURVE_WORDS           46

// --- FilmGrainPostParams, from the end of the field ---
#define ALCEDO_VK_FG_POST_STRENGTH         0
#define ALCEDO_VK_FG_POST_TRANSFER         1  // int
#define ALCEDO_VK_FG_POST_DECODE_SCALE     2
#define ALCEDO_VK_FG_POST_PIXEL_FACTOR     3   // 3
#define ALCEDO_VK_FG_POST_TONE_SCALE       6   // 3
#define ALCEDO_VK_FG_POST_LOW              9   // 3
#define ALCEDO_VK_FG_POST_HIGH             12  // 3
#define ALCEDO_VK_FG_POST_CURVES           15  // 3 x ALCEDO_VK_FG_CURVE_WORDS
#define ALCEDO_VK_FG_POST_WORDS            153

// --- FilmGrainNodeCurve, from its first word ---
#define ALCEDO_VK_FG_NODE_X                0   // ALCEDO_VK_FG_NODES
#define ALCEDO_VK_FG_NODE_SIGMA            16  // ALCEDO_VK_FG_NODES
#define ALCEDO_VK_FG_NODE_INVERSE_WIDTH    32  // ALCEDO_VK_FG_NODES
#define ALCEDO_VK_FG_NODE_LAST_SEGMENT     48  // int
#define ALCEDO_VK_FG_NODE_WORDS            49

// --- FilmGrainNegativeParams, from the end of the field ---
#define ALCEDO_VK_FG_NEGATIVE_SCALE        0  // 3
#define ALCEDO_VK_FG_NEGATIVE_DYE_MAX      3  // 3
#define ALCEDO_VK_FG_NEGATIVE_RECORD_SIGN  6
#define ALCEDO_VK_FG_NEGATIVE_CURVES       7  // 3 x ALCEDO_VK_FG_NODE_WORDS
#define ALCEDO_VK_FG_NEGATIVE_WORDS        154

/// The words that a workgroup copies into shared memory: the field and the larger apply block.
#define ALCEDO_VK_FG_SHARED_WORDS          (ALCEDO_VK_FG_FIELD_WORDS + ALCEDO_VK_FG_NEGATIVE_WORDS)

// --- The constants of film_grain_field.h and film_grain_tile.h ---
#define ALCEDO_VK_FG_NODES                 16     // FILM_GRAIN_CURVE_NODES
#define ALCEDO_VK_FG_SEGMENTS              15     // FILM_GRAIN_CURVE_SEGMENTS
#define ALCEDO_VK_FG_MAX_RADIUS            24     // FILM_GRAIN_MAX_BLUR_RADIUS
#define ALCEDO_VK_FG_TAPS                  25     // FILM_GRAIN_MAX_BLUR_RADIUS + 1
#define ALCEDO_VK_FG_TILE                  16     // FILM_GRAIN_TILE
#define ALCEDO_VK_FG_TILE_THREADS          256    // FILM_GRAIN_TILE_THREADS
#define ALCEDO_VK_FG_SHARED_LIMIT          28672  // FILM_GRAIN_TILE_SHARED_LIMIT, bytes
#define ALCEDO_VK_FG_POST_TILE_ROWS        16     // FILM_GRAIN_POST_TILE_ROWS
#define ALCEDO_VK_FG_NEGATIVE_TILE_ROWS    32     // FILM_GRAIN_NEGATIVE_TILE_ROWS
/// The floats of the shared tile: the largest `FilmGrainTileSharedFloats` is the limit itself (one
/// band that holds the whole tile, 7168 floats) or 6912 floats (bands of 16 rows at the radius 24).
#define ALCEDO_VK_FG_TILE_FLOATS           (ALCEDO_VK_FG_SHARED_LIMIT / 4)

#endif
