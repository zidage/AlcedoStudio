//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "edit/runtime/clarity_pyramid_plan.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

namespace alcedo {
namespace {

/// Signal units of one stop: the scene signal is in stops; one code value of the display signal
/// counts as 6 stops, as for the Sharpen threshold (#1492).
constexpr float kSceneUnitsPerStop   = 1.0f;
constexpr float kDisplayUnitsPerStop = 1.0f / 6.0f;

/// The bound of the correction at Edge Protection 0, in stops. Trentacoste et al. (Eurographics
/// 2012, eq. 2) give the just-objectionable magnitude lambda of a countershading profile in
/// complex images, for an edge template of log10 contrast 1, so the profile peaks at
/// lambda / 2 log10 units = 1.66 lambda stops. The first band level is a profile of Gaussian sigma
/// about 1/110 of the long edge; with the long edge across 40 visual degrees that is 0.36 degrees,
/// where lambda = 0.48 and the peak is 0.8 stops. Wider levels tolerate more.
constexpr float kObjectionableStops      = 0.8f;
/// Edge Protection p divides the bound by 2^(10 p / 3): 4 at the default 60 (0.2 stops, below the
/// 0.3 stops at which the prototype brightened the sky around a tree visibly), 10 at 100.
constexpr float kBoundOctaves            = 10.0f / 3.0f;
/// The gain of weak structure at Amount +100, and of the softening at -100.
constexpr float kPositiveGain            = 1.5f;
constexpr float kNegativeGain            = 1.0f;
constexpr float kSnapRatio               = 3.0f;

/// Scale 50: the first band level has a period of 1/64 of the long edge; 25 of Scale is an octave.
constexpr float kDefaultPeriodOfLongEdge = 1.0f / 64.0f;
constexpr float kScaleMiddle             = 50.0f;
constexpr float kScalePerOctave          = 25.0f;

/// The midtone bell: 2.5 stops wide, at middle gray (scene) or mid code value (display).
constexpr float kMidtoneWidthStops   = 2.5f;
constexpr float kDisplayMidtone      = 0.5f;
/// The scene fade near black, in stops from 0.18, as for Grade Sharpen.
constexpr float kBlackFadeLow        = -12.0f;
constexpr float kBlackFadeHigh       = -9.0f;

auto            Saturate(float value) -> float { return std::clamp(value, 0.0f, 1.0f); }

}  // namespace

auto ClarityLevelExtent(std::uint32_t extent, int level) -> std::uint32_t {
  for (int index = 0; index < level; ++index) {
    extent = std::max<std::uint32_t>(1U, (extent + 1U) / 2U);
  }
  return extent;
}

auto ClarityBandPeriod(float scale, float long_edge) -> float {
  const float octaves = (std::clamp(scale, 0.0f, 100.0f) - kScaleMiddle) / kScalePerOctave;
  return std::max(long_edge, 1.0f) * kDefaultPeriodOfLongEdge * std::exp2(octaves);
}

auto MakeClarityPyramidPlan(const GradeNeighborParams& params) -> ClarityPyramidPlan {
  if (static_cast<AdjustmentBehavior>(params.behavior) != AdjustmentBehavior::Clarity) {
    throw std::invalid_argument("MakeClarityPyramidPlan: behavior " +
                                std::to_string(params.behavior) + " is not Clarity");
  }
  if (!std::isfinite(params.sigma_x) || !(params.sigma_x > 0.0f)) {
    throw std::invalid_argument("MakeClarityPyramidPlan: the scale is not positive and finite");
  }
  ClarityPyramidPlan plan;
  plan.scene = params.signal == static_cast<std::uint32_t>(DetailSignal::SceneAcescc);

  // A period of four samples on the grid of a level moves up one level per octave. The start is
  // rounded to 1/1024 of a level, so the float rounding of the render scale of a region render
  // gives the same weights as the full render.
  constexpr float kLastStart  = static_cast<float>(kClarityMaxLevel - kClarityBandLevels - 1);
  constexpr float kStartSteps = 1024.0f;
  const float     start       = std::round(std::log2(params.sigma_x / 4.0f) * kStartSteps);
  plan.band_start             = std::clamp(start / kStartSteps, 0.0f, kLastStart);
  plan.band_low               = static_cast<int>(std::floor(plan.band_start));
  const float t               = plan.band_start - static_cast<float>(plan.band_low);
  plan.band_high              = plan.band_low + kClarityBandLevels - (t > 0.0f ? 0 : 1);
  plan.gain_level             = plan.band_low + 1;
  plan.deepest_level          = plan.band_high + 1;

  const float amount          = std::clamp(params.amount, -1.0f, 1.0f);
  const bool  snap            = amount > 0.0f;
  plan.snap_low               = plan.band_low + 1;
  for (int level = 0; level <= kClarityMaxLevel; ++level) {
    const auto l = static_cast<float>(level);
    // 1 from band_start + 1 to band_start + 3, and the fractional parts at both ends.
    plan.band_weights[level] =
        Saturate(l - plan.band_start + 1.0f) *
        Saturate(plan.band_start + static_cast<float>(kClarityBandLevels) - l);
    const float snap_weight =
        snap ? Saturate(l - plan.band_start + static_cast<float>(kClaritySnapLevels) + 1.0f) *
                   Saturate(plan.band_start - l)
             : 0.0f;
    plan.snap_weights[level] = snap_weight;
    if (snap_weight > 0.0f) {
      plan.snap_low = std::min(plan.snap_low, level);
    }
  }

  const float units       = plan.scene ? kSceneUnitsPerStop : kDisplayUnitsPerStop;
  const float protection  = Saturate(params.edge_protection);
  plan.bound_stops        = kObjectionableStops * std::exp2(-kBoundOctaves * protection);
  const float bound       = plan.bound_stops * units;
  plan.gain_scale         = amount * bound;
  plan.gain_rate          = (amount > 0.0f ? kPositiveGain : kNegativeGain) / bound;
  plan.snap_ratio         = kSnapRatio;

  plan.midtone_emphasis   = Saturate(params.midtone_emphasis);
  plan.midtone_width      = kMidtoneWidthStops * units;
  if (plan.scene) {
    plan.midtone_center  = 0.0f;
    plan.black_fade      = true;
    plan.black_fade_low  = kBlackFadeLow;
    plan.black_fade_high = kBlackFadeHigh;
  } else {
    plan.midtone_center = kDisplayMidtone;
  }

  // Reach in level-0 pixels: G_{h+1} (2^(h+2)), the pool of B_h and its expand to the gain level
  // (2^(h+3) in all), the blur of the activity, and the expands down to level 0 (2^(l+2)), with
  // h = band_high and l = band_low. The pooled texture levels of the snap stay below that.
  const auto high = static_cast<std::uint32_t>(plan.band_high);
  const auto low  = static_cast<std::uint32_t>(plan.band_low);
  plan.support    = (12U << high) + (4U << low) + 8U;
  plan.alignment  = 1U << static_cast<std::uint32_t>(plan.deepest_level);
  return plan;
}

}  // namespace alcedo
