// Copyright 2026 Yurun Zi
// SPDX-License-Identifier: GPL-3.0-only
// Additional permission under GPLv3 section 7 applies; see the LICENSE file.
//
// The OpenDRT neutral response is a port of the achromatic path of OpenDRT v1.1.0 by Jed Smith
// (https://github.com/jedypod/open-display-transform), as open_drt_funcs.cuh holds it.
#include "edit/runtime/profile_tone_reference.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <stdexcept>
#include <string>

#include "color/color_encoding_catalog.hpp"
#include "edit/runtime/aces2_reference_math.h"
#include "edit/runtime/drt/aldrt_runtime.hpp"
#include "edit/runtime/drt/drt_output_resolver.hpp"

namespace alcedo {
namespace {

constexpr int    kBisectionSteps = 64;
/// Upper end of the search for the scene value at the peak (2^20). Both default responses reach
/// the peak near scene 128.
constexpr double kSceneSearchMax = 1048576.0;
/// The scene value of display light 1 of ALDRT, whose tone curve has the peak as its asymptote:
/// the largest value of the half-float domain of ACEScc, so that the profile curve point of the
/// peak stays finite.
constexpr float  kAldrtSceneAtPeak = 65504.0f;

/// `odrt_spowf`: the power of a positive value; other values pass through.
auto             SafePow(float a, float b) -> float { return a <= 0.0f ? a : std::pow(a, b); }

/// Achromatic path of OpenDRTTransform_fwd for an AP1 neutral of value @p scene.
///
/// On a neutral the normalized RGB is (1, 1, 1): the opponent distance `ach_d` is 0, so the
/// brilliance, hue contrast, hue shift, purity, and post brilliance terms leave it unchanged, the
/// purity mix returns 1, and softplus keeps 1 (its width is below 0.1). The creative white D65 on a
/// Rec.709 display maps it to (1, 1, 1). What remains is the tone scale on the norm `tsn`.
auto             OpenDrtNeutral(const ColorUtils::OpenDRTParams& p, float scene) -> float {
  float tsn = scene + p.tn_off_;
  if (tsn <= 0.0f) return 0.0f;
  tsn = SafePow(tsn / (tsn + p.ts_s_), p.ts_p_);
  tsn *= p.ts_m2_;
  if (p.tn_toe_ != 0.0f) tsn = SafePow(tsn, 2.0f) / (tsn + p.tn_toe_);
  tsn *= p.ts_dsc_;
  return tsn;
}

auto Aces2Neutral(const Aces2ReferenceRuntime& runtime, float scene) -> float {
  if (scene <= 0.0f) return 0.0f;
  const A2rFloat3 display = A2rAp0ToDisplay(A2rMake3(scene, scene, scene), runtime.packed_.data());
  return 0.2126f * display.x + 0.7152f * display.y + 0.0722f * display.z;
}

auto DefaultOpenDrtParams() -> ColorUtils::OpenDRTParams {
  DrtPayload payload;
  payload.method         = DrtMethod::OpenDrt;
  payload.peak_luminance = kProfileToneReferencePeakNits;
  ColorUtils::TO_OUTPUT_Params resolved;
  std::string                  error;
  if (!DrtOutputResolver::Resolve(payload, nullptr, &resolved, &error)) {
    throw std::runtime_error("Profile tone: OpenDRT defaults do not resolve: " + error);
  }
  const auto& p = resolved.open_drt_params_;
  if (p.tn_lcon_enable_ != 0 || p.tn_hcon_enable_ != 0 || p.creative_white_ != 2 ||
      p.display_gamut_ != 0) {
    throw std::runtime_error(
        "Profile tone: the OpenDRT default parameters leave the achromatic port (local or high "
        "contrast enabled, creative white other than D65, or a display other than Rec.709)");
  }
  return p;
}

auto DefaultAldrtRuntime() -> ColorUtils::AldrtParams {
  DrtPayload payload;
  payload.method         = DrtMethod::Aldrt;
  payload.peak_luminance = kProfileToneReferencePeakNits;
  ColorUtils::TO_OUTPUT_Params resolved;
  std::string                  error;
  if (!DrtOutputResolver::Resolve(payload, nullptr, &resolved, &error)) {
    throw std::runtime_error("Profile tone: ALDRT defaults do not resolve: " + error);
  }
  return resolved.aldrt_params_;
}

}  // namespace

auto ProfileToneNeutralResponse::Resolve(DrtMethod method)
    -> std::shared_ptr<const ProfileToneNeutralResponse> {
  if (method != DrtMethod::Aces20 && method != DrtMethod::OpenDrt && method != DrtMethod::Aldrt) {
    throw std::invalid_argument("Profile tone: DRT method " +
                                std::to_string(static_cast<int>(method)) +
                                " has no neutral response");
  }
  static std::mutex                                        mutex;
  static std::shared_ptr<const ProfileToneNeutralResponse> responses[3];
  const int slot = method == DrtMethod::Aces20 ? 0 : (method == DrtMethod::OpenDrt ? 1 : 2);
  std::lock_guard<std::mutex> lock(mutex);
  if (!responses[slot]) {
    std::shared_ptr<ProfileToneNeutralResponse> response(new ProfileToneNeutralResponse());
    response->method_ = method;
    if (method == DrtMethod::Aces20) {
      response->aces_ = ResolveAces2ReferenceRuntime(
          color::GamutPrimariesXy(color::ColorGamutId::Rec709), kProfileToneReferencePeakNits);
      response->scene_at_black_ = 0.0f;
    } else if (method == DrtMethod::Aldrt) {
      response->aldrt_          = DefaultAldrtRuntime();
      response->scene_at_black_ = 0.0f;
    } else {
      response->open_drt_       = DefaultOpenDrtParams();
      response->scene_at_black_ = -response->open_drt_.tn_off_;
    }
    response->BuildInverseTable();
    responses[slot] = std::move(response);
  }
  return responses[slot];
}

auto ProfileToneNeutralResponse::Forward(float scene) const -> float {
  switch (method_) {
    case DrtMethod::Aces20:
      return Aces2Neutral(*aces_, scene);
    case DrtMethod::Aldrt:
      return static_cast<float>(aldrt::NeutralResponse(aldrt_, scene));
    default:
      return OpenDrtNeutral(open_drt_, scene);
  }
}

void ProfileToneNeutralResponse::BuildInverseTable() {
  if (method_ == DrtMethod::Aldrt) {
    BuildAldrtInverseTable();
    return;
  }
  // The scene value at the peak: the first power of two at or above it, then bisection.
  double high = 1.0;
  while (Forward(static_cast<float>(high)) < 1.0f) {
    high *= 2.0;
    if (high > kSceneSearchMax) {
      throw std::runtime_error("Profile tone: the neutral response does not reach the peak");
    }
  }
  const auto solve = [&](double display, double low, double up) {
    for (int step = 0; step < kBisectionSteps; ++step) {
      const double mid = 0.5 * (low + up);
      if (Forward(static_cast<float>(mid)) < display) {
        low = mid;
      } else {
        up = mid;
      }
    }
    return 0.5 * (low + up);
  };
  const double black = scene_at_black_;
  const double peak  = solve(1.0, black, high);
  scene_at_peak_     = static_cast<float>(peak);
  inverse_table_.resize(kProfileToneInverseTableEntries);
  inverse_table_.front() = scene_at_black_;
  inverse_table_.back()  = scene_at_peak_;
  const double intervals = static_cast<double>(kProfileToneInverseTableEntries - 1);
  for (std::size_t i = 1; i + 1 < kProfileToneInverseTableEntries; ++i) {
    const double display =
        std::pow(static_cast<double>(i) / intervals, kProfileToneInverseTableExponent);
    inverse_table_[i] = static_cast<float>(solve(display, black, peak));
  }
}

void ProfileToneNeutralResponse::BuildAldrtInverseTable() {
  // The tone curve of ALDRT has a closed form inverse below the peak, its asymptote.
  scene_at_peak_ = kAldrtSceneAtPeak;
  inverse_table_.resize(kProfileToneInverseTableEntries);
  const double intervals = static_cast<double>(kProfileToneInverseTableEntries - 1);
  for (std::size_t i = 0; i + 1 < kProfileToneInverseTableEntries; ++i) {
    const double display =
        std::pow(static_cast<double>(i) / intervals, kProfileToneInverseTableExponent);
    inverse_table_[i] = static_cast<float>(aldrt::InverseNeutralResponse(aldrt_, display));
  }
  inverse_table_.back() = scene_at_peak_;
}

auto ProfileToneNeutralResponse::Inverse(float display) const -> float {
  const float coordinate =
      std::pow(std::clamp(display, 0.0f, 1.0f), 1.0f / kProfileToneInverseTableExponent) *
      static_cast<float>(kProfileToneInverseTableEntries - 1);
  const auto index = static_cast<std::size_t>(coordinate);
  if (index >= kProfileToneInverseTableEntries - 1) return inverse_table_.back();
  const float fract = coordinate - static_cast<float>(index);
  return inverse_table_[index] * (1.0f - fract) + inverse_table_[index + 1] * fract;
}

auto ProfileToneHighlightShoulder(float x) -> float {
  constexpr float k = kProfileToneHighlightKnee;
  if (x <= k) return std::max(x, 0.0f);
  return 1.0f - (1.0f - k) * (1.0f - k) / (x + 1.0f - 2.0f * k);
}

}  // namespace alcedo
