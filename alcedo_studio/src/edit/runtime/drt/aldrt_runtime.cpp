//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "edit/runtime/drt/aldrt_runtime.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

#include "edit/runtime/drt/aldrt_constants.hpp"

namespace alcedo::aldrt {
namespace {

using Vec3 = std::array<double, 3>;
using Mat3 = std::array<double, 9>;

constexpr double kPi = 3.14159265358979323846;

auto Multiply(const Mat3& m, const Vec3& v) -> Vec3 {
  return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
          m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
}

auto Dot(const Vec3& a, const Vec3& b) -> double { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

auto Max3(const Vec3& v) -> double { return std::max({v[0], v[1], v[2]}); }

auto Min3(const Vec3& v) -> double { return std::min({v[0], v[1], v[2]}); }

/// x / (1 + (x / limit)^n)^(1/n) for x >= 0; a negative x counts as 0.
auto SoftCap(double x, double limit, int power) -> double {
  x = std::max(x, 0.0);
  return x / std::pow(1.0 + std::pow(x / limit, power), 1.0 / power);
}

/// Power mean of the channels: equals g on (g, g, g), tends to the largest channel.
auto SmoothMax(const Vec3& v, int power) -> double {
  const double m   = std::max(Max3(v), kEpsilon);
  double       sum = 0.0;
  for (const double c : v) {
    sum += std::pow(std::max(c, 0.0) / m, power);
  }
  return m * std::pow(sum / 3.0, 1.0 / power);
}

/// Power mean of the reciprocal ratios: tends to the smallest channel.
auto SmoothMin(const Vec3& v, int power) -> double {
  const double m   = std::max(Min3(v), kEpsilon);
  double       sum = 0.0;
  for (const double c : v) {
    sum += std::pow(m / std::max(c, kEpsilon), power);
  }
  return m * std::pow(sum / 3.0, -1.0 / power);
}

/// p-norm of non-negative values: at least their largest value.
auto SmoothMaxPositive(const Vec3& v, int power) -> double {
  const double m   = std::max(Max3(v), kEpsilon);
  double       sum = 0.0;
  for (const double c : v) {
    sum += std::pow(c / m, power);
  }
  return m * std::pow(sum, 1.0 / power);
}

auto Brilliance(const ColorUtils::AldrtParams& runtime, const Vec3& render) -> double {
  return SmoothMax(Multiply(runtime.render_to_norm, render), kNormPower);
}

/// The display primaries of @p space.
auto RenderToDisplay(ColorUtils::ColorSpace space) -> const Mat3& {
  switch (space) {
    case ColorUtils::ColorSpace::REC709:
      return kRenderToRec709;
    case ColorUtils::ColorSpace::P3_D65:
      return kRenderToP3D65;
    case ColorUtils::ColorSpace::REC2020:
      return kRenderToRec2020;
    default:
      throw std::runtime_error("ALDRT: no display primaries for the encoding space " +
                               ColorUtils::ColorSpaceToString(space) + ".");
  }
}

auto IsSdr(ColorUtils::EOTF eotf) -> bool {
  return eotf != ColorUtils::EOTF::ST2084 && eotf != ColorUtils::EOTF::HLG &&
         eotf != ColorUtils::EOTF::LINEAR;
}

auto Headroom(ColorUtils::EOTF eotf, double peak) -> double {
  switch (eotf) {
    case ColorUtils::EOTF::ST2084:
    case ColorUtils::EOTF::HLG:
      return std::max(1.0, peak / kHdrReferenceWhiteNits);
    case ColorUtils::EOTF::LINEAR:
      return peak / kSdrReferenceWhiteNits;
    default:
      return 1.0;
  }
}

}  // namespace

auto ResolveRuntime(const alcedo::AldrtParams& params, ColorUtils::ColorSpace encoding_space,
                    ColorUtils::EOTF eotf, float peak_luminance) -> ColorUtils::AldrtParams {
  ColorUtils::AldrtParams runtime;
  runtime.render_to_display = RenderToDisplay(encoding_space);
  if (!IsSdr(eotf) && (!std::isfinite(peak_luminance) || peak_luminance <= 0.0f)) {
    throw std::runtime_error("ALDRT: the peak luminance " + std::to_string(peak_luminance) +
                             " is not a positive number.");
  }
  runtime.contrast       = params.contrast;
  runtime.mid_grey_out   = params.mid_grey_out;
  runtime.purity         = params.purity;
  runtime.rolloff        = params.rolloff;
  runtime.coupling       = params.coupling;
  runtime.hue_flow       = params.hue_flow;
  runtime.hue_flow_gamut = params.hue_flow_gamut;
  runtime.headroom       = Headroom(eotf, static_cast<double>(peak_luminance));
  if (!(runtime.mid_grey_out > 0.0 && runtime.mid_grey_out < runtime.headroom)) {
    throw std::runtime_error("ALDRT: mid_grey_out " + std::to_string(runtime.mid_grey_out) +
                             " is not below the headroom " + std::to_string(runtime.headroom) +
                             " of the display.");
  }
  // Two conditions: mid grey goes to mid_grey_out, and the asymptote is the peak.
  runtime.tone_a         = runtime.headroom;
  runtime.tone_b         = runtime.headroom / runtime.mid_grey_out - 1.0;
  runtime.ap1_to_render  = kAp1ToRender;
  runtime.render_to_norm = kRenderToBt2020;
  runtime.plane_yellow   = kPlaneYellow;
  runtime.plane_green    = kPlaneGreen;
  for (std::size_t i = 0; i < kHueFlowZerosDegrees.size(); ++i) {
    const double half          = 0.5 * kHueFlowZerosDegrees[i] * kPi / 180.0;
    runtime.half_zero_cos[i]   = std::cos(half);
    runtime.half_zero_sin[i]   = std::sin(half);
  }
  return runtime;
}

auto DisplayLinearScale(ColorUtils::EOTF eotf) -> float {
  switch (eotf) {
    case ColorUtils::EOTF::ST2084:
      return static_cast<float>(kHdrReferenceWhiteNits);
    case ColorUtils::EOTF::HLG:
      return static_cast<float>(kHdrReferenceWhiteNits / kHlgReferencePeakNits);
    default:
      return 1.0f;
  }
}

auto RenderPixel(const ColorUtils::AldrtParams& runtime, const Vec3& ap1) -> Vec3 {
  const double a = runtime.tone_a;
  const double b = runtime.tone_b;
  const double h = runtime.headroom;
  const double g = runtime.contrast;

  // 1. Reach: bring every colour into the rendering basis with a ratio floor.
  const Vec3   input = Multiply(runtime.ap1_to_render, ap1);
  if (Max3(input) <= 0.0) {
    return {0.0, 0.0, 0.0};
  }
  const double top = std::max(Max3(input), kEpsilon);
  Vec3         R{};
  for (std::size_t i = 0; i < 3; ++i) {
    const double dist = (top - input[i]) / top;
    R[i]              = top * (1.0 - SoftCap(dist, 1.0 - kReachFloor, kReachPower));
  }

  // 2. Brilliance and its tone curve.
  const double N = Brilliance(runtime, R);
  if (!(N > kEpsilon)) {
    return {0.0, 0.0, 0.0};
  }
  const double u     = std::pow(N / kMidGreyIn, g);
  const double N_out = a * u / (u + b);
  const double t     = u / (u + b);

  // 3. Purity: scale the log ratios by k, from the secant of the logarithm of the tone curve
  //    between the smallest channel and N.
  Vec3         c{};
  for (std::size_t i = 0; i < 3; ++i) {
    c[i] = std::log(std::max(R[i], kEpsilon) / N);
  }
  const double low    = SmoothMin(R, kSmoothMinPower);
  const double depth  = std::max(std::log(N / std::max(low, kEpsilon)), 1e-4);
  const double gd     = g * depth;
  const double secant = 1.0 - (std::log(u + b) - std::log(u * std::exp(-gd) + b)) / gd;
  const double k = runtime.purity * std::pow(1.0 - runtime.coupling * (1.0 - secant), runtime.rolloff);

  // 3b. Hue flow toward yellow and cyan-blue under shoulder compression.
  const double mean_c = (c[0] + c[1] + c[2]) / 3.0;
  const Vec3   cp     = {c[0] - mean_c, c[1] - mean_c, c[2] - mean_c};
  const double pa     = Dot(cp, runtime.plane_yellow);
  const double pb     = Dot(cp, runtime.plane_green);
  const double radius2 = pa * pa + pb * pb;
  const double theta   = std::atan2(pb, pa);
  double       field   = kHueFlowGain;
  for (const double zero : kHueFlowZerosDegrees) {
    field *= std::sin(0.5 * (theta - zero * kPi / 180.0));
  }
  double keep = std::pow(1.0 - t * t, runtime.hue_flow);
  if (runtime.hue_flow_gamut > 0.0) {
    // The display gamut stage will remove purity from a colour outside the gamut; that loss moves
    // the hue as the loss in the shoulder does.
    const Vec3   c0     = {k * cp[0], k * cp[1], k * cp[2]};
    const double c0_max = Max3(c0);
    const Vec3   r0     = {std::exp(c0[0] - c0_max), std::exp(c0[1] - c0_max),
                           std::exp(c0[2] - c0_max)};
    const double scale  = N_out / Brilliance(runtime, r0);
    const Vec3   d0 = Multiply(runtime.render_to_display, {scale * r0[0], scale * r0[1], scale * r0[2]});
    const double g0 = std::max(N_out, kEpsilon);
    Vec3         below0{};
    for (std::size_t i = 0; i < 3; ++i) {
      below0[i] = std::max((g0 - d0[i]) / g0, 0.0);
    }
    const double D0 = SmoothMaxPositive(below0, kDistancePower);
    keep *= std::pow(SoftCap(D0, 1.0, kGamutPower) / std::max(D0, kEpsilon), runtime.hue_flow_gamut);
  }
  const double shift = (1.0 - keep) * field * radius2 / (radius2 + kHueFlowFade * kHueFlowFade);
  const double cs    = std::cos(shift);
  const double sn    = std::sin(shift);
  const double qa    = pa * cs - pb * sn;
  const double qb    = pa * sn + pb * cs;
  Vec3         c2{};
  for (std::size_t i = 0; i < 3; ++i) {
    c2[i] = k * (qa * runtime.plane_yellow[i] + qb * runtime.plane_green[i]);
  }
  const double c2_max = Max3(c2);
  const Vec3   rho2   = {std::exp(c2[0] - c2_max), std::exp(c2[1] - c2_max),
                         std::exp(c2[2] - c2_max)};
  const double scale2 = N_out / Brilliance(runtime, rho2);
  const Vec3   R2     = {scale2 * rho2[0], scale2 * rho2[1], scale2 * rho2[2]};

  // 4. Display: each channel below the grey of equal brilliance takes the gamut cap, then the
  //    peak limiter.
  Vec3         d     = Multiply(runtime.render_to_display, R2);
  const double grey  = std::max(N_out, kEpsilon);
  Vec3         excess{};
  for (std::size_t i = 0; i < 3; ++i) {
    const double below = std::max((grey - d[i]) / grey, 0.0);
    d[i]      = grey * (1.0 - SoftCap(below, 1.0, kGamutPower)) + std::max(d[i] - grey, 0.0);
    excess[i] = std::max((d[i] - grey) / grey, 0.0);
  }
  const double E     = SmoothMaxPositive(excess, kDistancePower);
  const double room  = std::max(h / grey - 1.0, 0.0);
  const double phi   = SoftCap(room / std::max(E, kEpsilon), 1.0, kLimiterPower);
  const double limit = (1.0 + E * phi) / (1.0 + E);
  return {d[0] * limit, d[1] * limit, d[2] * limit};
}

auto NeutralResponse(const ColorUtils::AldrtParams& runtime, double scene) -> double {
  if (!(scene > 0.0)) {
    return 0.0;
  }
  const double u = std::pow(scene / kMidGreyIn, runtime.contrast);
  return runtime.tone_a * u / (u + runtime.tone_b);
}

auto InverseNeutralResponse(const ColorUtils::AldrtParams& runtime, double display) -> double {
  if (!(display >= 0.0 && display < runtime.tone_a)) {
    throw std::invalid_argument("ALDRT: display light " + std::to_string(display) +
                                " is outside [0, headroom)");
  }
  const double u = runtime.tone_b * display / (runtime.tone_a - display);
  return kMidGreyIn * std::pow(u, 1.0 / runtime.contrast);
}

}  // namespace alcedo::aldrt
