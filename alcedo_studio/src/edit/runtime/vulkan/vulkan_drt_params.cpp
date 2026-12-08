//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#ifdef HAVE_VULKAN

#include "edit/runtime/vulkan/vulkan_drt_params.hpp"

#include "edit/runtime/drt/aldrt_runtime.hpp"

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>

namespace alcedo {
namespace {

static_assert(ALCEDO_VK_DRT_TABLE_SIZE == TOTAL_TABLE_SIZE);
static_assert(ALCEDO_VK_DRT_ACES_END - ALCEDO_VK_DRT_ACES == 2680,
              "the ACES 2.0 words have 10 720 bytes");

void PutFloat(VulkanDrtParamBlock& block, int word, float value) {
  block[static_cast<std::size_t>(word)] = std::bit_cast<std::uint32_t>(value);
}

void PutInt(VulkanDrtParamBlock& block, int word, std::int32_t value) {
  block[static_cast<std::size_t>(word)] = static_cast<std::uint32_t>(value);
}

/// The nine values of @p matrix, row by row.
void PutMatrix(VulkanDrtParamBlock& block, int word, const cv::Matx33f& matrix) {
  for (int row = 0; row < 3; ++row) {
    for (int column = 0; column < 3; ++column) {
      PutFloat(block, word + row * 3 + column, matrix(row, column));
    }
  }
}

void PutJmh(VulkanDrtParamBlock& block, int word, const ColorUtils::JMhParams& source) {
  PutMatrix(block, word + ALCEDO_VK_DRT_JMH_RGB_TO_CAM16, source.MATRIX_RGB_to_CAM16_c_);
  PutMatrix(block, word + ALCEDO_VK_DRT_JMH_CAM16_TO_RGB, source.MATRIX_CAM16_c_to_RGB_);
  PutMatrix(block, word + ALCEDO_VK_DRT_JMH_CONE_TO_AAB, source.MATRIX_cone_response_to_Aab_);
  PutMatrix(block, word + ALCEDO_VK_DRT_JMH_AAB_TO_CONE, source.MATRIX_Aab_to_cone_response_);
  PutFloat(block, word + ALCEDO_VK_DRT_JMH_F_L_N, source.F_L_n_);
  PutFloat(block, word + ALCEDO_VK_DRT_JMH_CZ, source.cz_);
  PutFloat(block, word + ALCEDO_VK_DRT_JMH_INV_CZ, source.inv_cz_);
  PutFloat(block, word + ALCEDO_VK_DRT_JMH_A_W_J,
           source.inv_A_w_J_ != 0.0F ? 1.0F / source.inv_A_w_J_ : 0.0F);
  PutFloat(block, word + ALCEDO_VK_DRT_JMH_INV_A_W_J, source.inv_A_w_J_);
}

void PutAces(VulkanDrtParamBlock& block, const ColorUtils::ODTParams& source, bool tables) {
  PutFloat(block, ALCEDO_VK_DRT_ACES_PEAK_LUMINANCE, source.peak_luminance_);
  PutJmh(block, ALCEDO_VK_DRT_ACES_INPUT, source.input_params_);
  PutJmh(block, ALCEDO_VK_DRT_ACES_REACH, source.reach_params_);
  PutJmh(block, ALCEDO_VK_DRT_ACES_LIMIT, source.limit_params_);
  const auto& ts = source.ts_params_;
  PutFloat(block, ALCEDO_VK_DRT_ACES_TS + ALCEDO_VK_DRT_TS_N, ts.n_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_TS + ALCEDO_VK_DRT_TS_N_R, ts.n_r_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_TS + ALCEDO_VK_DRT_TS_G, ts.g_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_TS + ALCEDO_VK_DRT_TS_T_1, ts.t_1_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_TS + ALCEDO_VK_DRT_TS_C_T, ts.c_t_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_TS + ALCEDO_VK_DRT_TS_S_2, ts.s_2_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_TS + ALCEDO_VK_DRT_TS_U_2, ts.u_2_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_TS + ALCEDO_VK_DRT_TS_M_2, ts.m_2_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_TS + ALCEDO_VK_DRT_TS_FORWARD_LIMIT, ts.forward_limit_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_TS + ALCEDO_VK_DRT_TS_INVERSE_LIMIT, ts.inverse_limit_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_TS + ALCEDO_VK_DRT_TS_LOG_PEAK, ts.log_peak_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_LIMIT_J_MAX, source.limit_J_max_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_MODEL_GAMMA_INV, source.model_gamma_inv_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_MID_J, source.mid_J_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_FOCUS_DIST, source.focus_dist_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_LOWER_HULL_GAMMA_INV, source.lower_hull_gamma_inv_);
  PutInt(block, ALCEDO_VK_DRT_ACES_HUE_SEARCH_LO,
         static_cast<std::int32_t>(source.hue_linearity_search_range_(0)));
  PutInt(block, ALCEDO_VK_DRT_ACES_HUE_SEARCH_HI,
         static_cast<std::int32_t>(source.hue_linearity_search_range_(1)));
  PutFloat(block, ALCEDO_VK_DRT_ACES_SAT, source.sat_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_SAT_THR, source.sat_thr_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_COMPR, source.compr_);
  PutFloat(block, ALCEDO_VK_DRT_ACES_CHROMA_COMPRESS_SCALE, source.chroma_compress_scale_);
  if (!tables) {
    return;
  }
  if (!source.table_reach_M_ || !source.table_hues_ || !source.table_upper_hull_gammas_ ||
      !source.table_gamut_cusps_) {
    throw std::runtime_error("PackVulkanDrtParams: ACES 2.0 tables were not resolved");
  }
  for (int index = 0; index < ALCEDO_VK_DRT_TABLE_SIZE; ++index) {
    const auto at = static_cast<std::size_t>(index);
    PutFloat(block, ALCEDO_VK_DRT_ACES_TABLE_REACH_M + index, (*source.table_reach_M_)[at]);
    PutFloat(block, ALCEDO_VK_DRT_ACES_TABLE_HUES + index, (*source.table_hues_)[at]);
    PutFloat(block, ALCEDO_VK_DRT_ACES_TABLE_UPPER_HULL_GAMMA + index,
             (*source.table_upper_hull_gammas_)[at]);
    const auto& cusp = (*source.table_gamut_cusps_)[at];
    PutFloat(block, ALCEDO_VK_DRT_ACES_TABLE_GAMUT_CUSPS + 4 * index + 0, cusp(0));
    PutFloat(block, ALCEDO_VK_DRT_ACES_TABLE_GAMUT_CUSPS + 4 * index + 1, cusp(1));
    PutFloat(block, ALCEDO_VK_DRT_ACES_TABLE_GAMUT_CUSPS + 4 * index + 2, cusp(2));
    PutFloat(block, ALCEDO_VK_DRT_ACES_TABLE_GAMUT_CUSPS + 4 * index + 3, 0.0F);
  }
}

/// A row-major matrix of the ALDRT runtime (out = M in), as floats.
void PutRowMajor(VulkanDrtParamBlock& block, int word, const std::array<double, 9>& matrix) {
  for (int index = 0; index < 9; ++index) {
    PutFloat(block, word + index, static_cast<float>(matrix[static_cast<std::size_t>(index)]));
  }
}

template <std::size_t N>
void PutVector(VulkanDrtParamBlock& block, int word, const std::array<double, N>& values) {
  for (std::size_t index = 0; index < N; ++index) {
    PutFloat(block, word + static_cast<int>(index), static_cast<float>(values[index]));
  }
}

void PutAldrt(VulkanDrtParamBlock& block, const ColorUtils::AldrtParams& s) {
  PutRowMajor(block, ALCEDO_VK_DRT_ALDRT_AP1_TO_RENDER, s.ap1_to_render);
  PutRowMajor(block, ALCEDO_VK_DRT_ALDRT_RENDER_TO_NORM, s.render_to_norm);
  PutRowMajor(block, ALCEDO_VK_DRT_ALDRT_RENDER_TO_DISPLAY, s.render_to_display);
  PutVector(block, ALCEDO_VK_DRT_ALDRT_PLANE_YELLOW, s.plane_yellow);
  PutVector(block, ALCEDO_VK_DRT_ALDRT_PLANE_GREEN, s.plane_green);
  PutVector(block, ALCEDO_VK_DRT_ALDRT_HALF_ZERO_COS, s.half_zero_cos);
  PutVector(block, ALCEDO_VK_DRT_ALDRT_HALF_ZERO_SIN, s.half_zero_sin);
  PutFloat(block, ALCEDO_VK_DRT_ALDRT_CONTRAST, static_cast<float>(s.contrast));
  // u = (N / 0.18)^g = 2^(g log2 N + offset): the kernel takes one logarithm of N.
  PutFloat(block, ALCEDO_VK_DRT_ALDRT_TONE_OFFSET,
           static_cast<float>(-s.contrast * std::log2(aldrt::kMidGreyIn)));
  PutFloat(block, ALCEDO_VK_DRT_ALDRT_TONE_A, static_cast<float>(s.tone_a));
  PutFloat(block, ALCEDO_VK_DRT_ALDRT_TONE_B, static_cast<float>(s.tone_b));
  PutFloat(block, ALCEDO_VK_DRT_ALDRT_HEADROOM, static_cast<float>(s.headroom));
  PutFloat(block, ALCEDO_VK_DRT_ALDRT_PURITY, static_cast<float>(s.purity));
  PutFloat(block, ALCEDO_VK_DRT_ALDRT_ROLLOFF, static_cast<float>(s.rolloff));
  PutFloat(block, ALCEDO_VK_DRT_ALDRT_COUPLING, static_cast<float>(s.coupling));
  PutFloat(block, ALCEDO_VK_DRT_ALDRT_HUE_FLOW, static_cast<float>(s.hue_flow));
  PutFloat(block, ALCEDO_VK_DRT_ALDRT_HUE_FLOW_GAMUT, static_cast<float>(s.hue_flow_gamut));
}

}  // namespace

auto PackVulkanDrtParams(const ColorUtils::TO_OUTPUT_Params& resolved) -> VulkanDrtParamBlock {
  VulkanDrtParamBlock block{};
  PutInt(block, ALCEDO_VK_DRT_METHOD, static_cast<std::int32_t>(resolved.method_));
  PutInt(block, ALCEDO_VK_DRT_EOTF, static_cast<std::int32_t>(resolved.eotf_));
  PutAces(block, resolved.aces_params_, resolved.method_ == ColorUtils::ODTMethod::ACES_2_0);
  PutMatrix(block, ALCEDO_VK_DRT_LIMIT_TO_DISPLAY, resolved.limit_to_display_matx_);
  PutFloat(block, ALCEDO_VK_DRT_DISPLAY_LINEAR_SCALE, resolved.display_linear_scale_);
  if (resolved.method_ == ColorUtils::ODTMethod::ALDRT) {
    PutAldrt(block, resolved.aldrt_params_);
  }
  return block;
}

}  // namespace alcedo

#endif  // HAVE_VULKAN
