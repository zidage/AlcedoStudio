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

/// sigma_r = 0.5 * 2^(5 (1 - edge protection)) stops: 0.5 at 100, 1.19 at the default 75, and 16
/// at 0, where the remap is close to a plain gain over the whole range.
constexpr float kMinSigmaStops       = 0.5f;
constexpr float kSigmaOctaves        = 5.0f;
/// The reference values are 0.5 sigma_r apart, between 0.3 and 2 stops. Between two values the
/// interpolated gain of small detail stays above 0.9 of the gain at a reference value.
constexpr float kStepPerSigma        = 0.5f;
constexpr float kMinStepStops        = 0.3f;
constexpr float kMaxStepStops        = 2.0f;
/// The gain of a positive amount of 1. The remap stays monotonic below 1 / (2 e^(-3/2)) = 2.24.
constexpr float kPositiveGain        = 1.5f;

/// The scene reference range in stops from 0.18. With full midtone emphasis the weight is below
/// 0.006 beyond 8 stops, so the narrow range is enough; otherwise the range reaches the floor of
/// the signal (2^-16, -13.5 stops) and 10 stops above middle gray.
constexpr float kSceneNarrowLow      = -8.0f;
constexpr float kSceneNarrowHigh     = 8.0f;
constexpr float kSceneWideLow        = -14.0f;
constexpr float kSceneWideHigh       = 10.0f;
constexpr float kNarrowEmphasis      = 0.99f;
/// The display reference range in code values.
constexpr float kDisplayLow          = -0.1f;
constexpr float kDisplayHigh         = 1.1f;

/// The midtone bell: 2.5 stops wide, at middle gray (scene) or mid code value (display).
constexpr float kMidtoneWidthStops   = 2.5f;
constexpr float kDisplayMidtone      = 0.5f;
/// The scene fade near black, in stops from 0.18, as for Grade Sharpen.
constexpr float kBlackFadeLow        = -12.0f;
constexpr float kBlackFadeHigh       = -9.0f;

}  // namespace

auto ClarityLevelExtent(std::uint32_t extent, int level) -> std::uint32_t {
  for (int index = 0; index < level; ++index) {
    extent = std::max<std::uint32_t>(1U, (extent + 1U) / 2U);
  }
  return extent;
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
  plan.scene              = params.signal == static_cast<std::uint32_t>(DetailSignal::SceneAcescc);
  const float amount      = std::clamp(params.amount, -1.0f, 1.0f);
  plan.gain               = amount > 0.0f ? kPositiveGain * amount : amount;

  // The Gaussian pyramid level j has sigma sqrt((4^j - 1) / 3) render pixels, so the band whose
  // coarse end has sigma s is the Laplacian level log4(3 s^2 + 1) - 1.
  const double scale      = params.sigma_x;
  const double level      = 0.5 * std::log2(3.0 * scale * scale + 1.0) - 1.0;
  const double clamped    = std::clamp(level, 0.0, static_cast<double>(kClarityMaxBandLevel));
  plan.band_level         = std::min(static_cast<int>(std::floor(clamped)), kClarityMaxBandLevel);
  plan.band_position      = static_cast<float>(clamped - plan.band_level);
  plan.level_weights      = {std::min(1.0f, 2.0f * (1.0f - plan.band_position)),
                             std::min(1.0f, 2.0f * plan.band_position)};
  plan.level_count        = plan.band_level + 3;
  plan.support            = 1U << static_cast<std::uint32_t>(plan.band_level + 4);
  plan.alignment          = 1U << static_cast<std::uint32_t>(plan.band_level + 2);

  const float units       = plan.scene ? kSceneUnitsPerStop : kDisplayUnitsPerStop;
  const float protection  = std::clamp(params.edge_protection, 0.0f, 1.0f);
  const float sigma_stops = kMinSigmaStops * std::exp2(kSigmaOctaves * (1.0f - protection));
  plan.sigma_r            = sigma_stops * units;
  const float step_stops  = std::clamp(kStepPerSigma * sigma_stops, kMinStepStops, kMaxStepStops);

  plan.midtone_emphasis   = std::clamp(params.midtone_emphasis, 0.0f, 1.0f);
  plan.midtone_width      = kMidtoneWidthStops * units;
  float low               = kDisplayLow;
  float high              = kDisplayHigh;
  if (plan.scene) {
    const bool narrow    = plan.midtone_emphasis > kNarrowEmphasis;
    low                  = narrow ? kSceneNarrowLow : kSceneWideLow;
    high                 = narrow ? kSceneNarrowHigh : kSceneWideHigh;
    plan.midtone_center  = 0.0f;
    plan.black_fade      = true;
    plan.black_fade_low  = kBlackFadeLow;
    plan.black_fade_high = kBlackFadeHigh;
  } else {
    plan.midtone_center = kDisplayMidtone;
  }
  // At least two reference values cover the span; the count rounds up to whole passes, which
  // only makes the step smaller.
  const float span  = high - low;
  const int   count = std::max(2, static_cast<int>(std::ceil(span / (step_stops * units))) + 1);
  plan.sample_count =
      (count + kClaritySamplesPerPass - 1) / kClaritySamplesPerPass * kClaritySamplesPerPass;
  plan.gamma_first  = low;
  plan.gamma_step   = span / static_cast<float>(plan.sample_count - 1);
  return plan;
}

}  // namespace alcedo
