//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <string_view>

#include "json.hpp"

namespace alcedo::test {

/**
 * The DRT params of a document written by Alcedo Studio 0.3.8, before ALDRT: method `open_drt`,
 * look Arriba, tonescale Custom with a changed contrast `tn_con`, and Rec.2020 with ST 2084 at
 * 1000 nits. The numbers have the text that 0.3.8 wrote: the decimal text of each float.
 * ALDRT plan, section 2.3: this object reads as ALDRT and writes back to these bytes.
 */
inline constexpr std::string_view kStoredOpenDrtParamsText          = R"({
  "encoding_eotf": "st2084", "encoding_space": "rec2020", "limiting_space": "rec709",
  "method": "open_drt",
  "open_drt": {
    "creative_white": "use_look_preset", "creative_white_limit": 0.25,
    "display_grey_luminance": 10.0, "hdr_grey_boost": 0.12999999523162842, "hdr_purity": 0.5,
    "look_preset": "arriba",
    "parameters": {
      "brl": 0.0, "brl_b": -1.5, "brl_g": -1.5, "brl_r": -2.5, "brl_rng": 0.5,
      "brl_st": 0.3499999940395355, "brlp": -0.5, "brlp_b": -0.25, "brlp_g": -1.25,
      "brlp_r": -1.25, "cwp_lm": 0.25, "hc_r": 1.0, "hc_r_rng": 0.30000001192092896,
      "hs_b": 0.6600000262260437, "hs_b_rng": 1.0, "hs_c": 0.25, "hs_c_rng": 1.0,
      "hs_g": 0.3499999940395355, "hs_g_rng": 1.0, "hs_m": 0.0, "hs_m_rng": 1.0,
      "hs_r": 0.6000000238418579, "hs_r_rng": 0.6000000238418579, "hs_y": 0.0, "hs_y_rng": 1.0,
      "pt_lmh": 0.25, "pt_lmh_b": 0.0, "pt_lmh_r": 0.5, "pt_lml": 0.25,
      "pt_lml_b": 0.10000000149011612, "pt_lml_g": 0.0, "pt_lml_r": 0.5,
      "ptl_c": 0.05999999865889549, "ptl_m": 0.07999999821186066, "ptl_y": 0.05999999865889549,
      "ptm_high": -0.800000011920929, "ptm_high_rng": 0.3499999940395355,
      "ptm_high_st": 0.4000000059604645, "ptm_low": 0.4000000059604645, "ptm_low_rng": 0.25,
      "ptm_low_st": 0.5, "rs_bw": 0.550000011920929, "rs_rw": 0.25, "rs_sa": 0.3499999940395355,
      "tn_con": 1.2999999523162842, "tn_hcon": 0.0, "tn_hcon_pv": 1.0, "tn_hcon_st": 4.0,
      "tn_lcon": 0.0, "tn_lcon_w": 0.5, "tn_off": 0.004999999888241291, "tn_sh": 0.5,
      "tn_toe": 0.003000000026077032
    },
    "tonescale_preset": "custom"
  },
  "peak_luminance": 1000.0
})";

/**
 * The DRT params of a new RAW document before ALDRT (the product default of 0.3.8 and before):
 * method `open_drt`, look Standard, Rec.709 with Gamma 2.2. A test that rebuilds a stored
 * document of before applies them to the default document of today, whose method is ALDRT.
 */
inline constexpr std::string_view kDefaultOpenDrtParamsOfBeforeText = R"({
  "encoding_eotf": "gamma_2_2", "encoding_space": "rec709", "limiting_space": "rec709",
  "method": "open_drt",
  "open_drt": {
    "creative_white": "use_look_preset", "creative_white_limit": 0.25,
    "display_grey_luminance": 10.0, "hdr_grey_boost": 0.12999999523162842, "hdr_purity": 0.5,
    "look_preset": "standard",
    "parameters": {
      "brl": 0.0, "brl_b": -1.5, "brl_g": -1.5, "brl_r": -2.5, "brl_rng": 0.5,
      "brl_st": 0.3499999940395355, "brlp": -0.5, "brlp_b": -0.25, "brlp_g": -1.25,
      "brlp_r": -1.25, "cwp_lm": 0.25, "hc_r": 1.0, "hc_r_rng": 0.30000001192092896,
      "hs_b": 0.6600000262260437, "hs_b_rng": 1.0, "hs_c": 0.25, "hs_c_rng": 1.0,
      "hs_g": 0.3499999940395355, "hs_g_rng": 1.0, "hs_m": 0.0, "hs_m_rng": 1.0,
      "hs_r": 0.6000000238418579, "hs_r_rng": 0.6000000238418579, "hs_y": 0.0, "hs_y_rng": 1.0,
      "pt_lmh": 0.25, "pt_lmh_b": 0.0, "pt_lmh_r": 0.5, "pt_lml": 0.25,
      "pt_lml_b": 0.10000000149011612, "pt_lml_g": 0.0, "pt_lml_r": 0.5,
      "ptl_c": 0.05999999865889549, "ptl_m": 0.07999999821186066, "ptl_y": 0.05999999865889549,
      "ptm_high": -0.800000011920929, "ptm_high_rng": 0.3499999940395355,
      "ptm_high_st": 0.4000000059604645, "ptm_low": 0.4000000059604645, "ptm_low_rng": 0.25,
      "ptm_low_st": 0.5, "rs_bw": 0.550000011920929, "rs_rw": 0.25, "rs_sa": 0.3499999940395355,
      "tn_con": 1.659999966621399, "tn_hcon": 0.0, "tn_hcon_pv": 1.0, "tn_hcon_st": 4.0,
      "tn_lcon": 0.0, "tn_lcon_w": 0.5, "tn_off": 0.004999999888241291, "tn_sh": 0.5,
      "tn_toe": 0.003000000026077032
    },
    "tonescale_preset": "use_look_preset"
  },
  "peak_luminance": 100.0
})";

/// @ref kStoredOpenDrtParamsText as JSON.
[[nodiscard]] inline auto         StoredOpenDrtParamsJson() -> nlohmann::json {
  return nlohmann::json::parse(kStoredOpenDrtParamsText);
}

/// @ref kDefaultOpenDrtParamsOfBeforeText as JSON.
[[nodiscard]] inline auto DefaultOpenDrtParamsOfBeforeJson() -> nlohmann::json {
  return nlohmann::json::parse(kDefaultOpenDrtParamsOfBeforeText);
}

}  // namespace alcedo::test
