//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "edit/runtime/drt/drt_output_resolver.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>

#include "../../support/stored_open_drt_params.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/runtime/drt/aldrt_constants.hpp"
#include "edit/runtime/drt/aldrt_runtime.hpp"
#include "json.hpp"

namespace alcedo {
namespace {

// A resolved value that no valid resolution produces, so an untouched output is visible.
auto SentinelOutput() -> ColorUtils::TO_OUTPUT_Params {
  ColorUtils::TO_OUTPUT_Params output;
  output.peak_luminance_       = -7.0f;
  output.display_linear_scale_ = -7.0f;
  return output;
}

void ExpectUnchanged(const ColorUtils::TO_OUTPUT_Params& output) {
  EXPECT_EQ(output.peak_luminance_, -7.0f);
  EXPECT_EQ(output.display_linear_scale_, -7.0f);
  EXPECT_EQ(output.aces_params_.table_hues_, nullptr);
}

TEST(DrtOutputResolver, DrtOutputResolverRejectsUnknownEncodingEotf) {
  DrtPayload payload;
  payload.encoding_eotf = static_cast<DrtEotf>(42);
  auto        output    = SentinelOutput();
  std::string error;
  EXPECT_FALSE(DrtOutputResolver::Resolve(payload, nullptr, &output, &error));
  EXPECT_EQ(error, "DrtOutputResolver: unsupported DRT encoding EOTF 42.");
  ExpectUnchanged(output);
}

TEST(DrtOutputResolver, DrtOutputResolverRejectsUnknownMethodAndColorSpaces) {
  auto        output = SentinelOutput();
  std::string error;

  DrtPayload  method;
  method.method = static_cast<DrtMethod>(9);
  EXPECT_FALSE(DrtOutputResolver::Resolve(method, nullptr, &output, &error));
  EXPECT_EQ(error, "DrtOutputResolver: unsupported DRT method 9.");

  DrtPayload encoding;
  encoding.encoding_space = static_cast<DrtColorSpace>(7);
  EXPECT_FALSE(DrtOutputResolver::Resolve(encoding, nullptr, &output, &error));
  EXPECT_EQ(error, "DrtOutputResolver: unsupported DRT encoding space 7.");

  DrtPayload limiting;
  limiting.method         = DrtMethod::Aces20;
  limiting.limiting_space = static_cast<DrtColorSpace>(5);
  EXPECT_FALSE(DrtOutputResolver::Resolve(limiting, nullptr, &output, &error));
  EXPECT_EQ(error, "DrtOutputResolver: unsupported DRT limiting space 5.");
  ExpectUnchanged(output);
}

TEST(DrtOutputResolver, DrtOutputResolverRejectsNonPositivePeakLuminance) {
  DrtPayload payload;
  payload.encoding_eotf  = DrtEotf::St2084;
  payload.peak_luminance = 0.0f;
  auto        output     = SentinelOutput();
  std::string error;
  EXPECT_FALSE(DrtOutputResolver::Resolve(payload, nullptr, &output, &error));
  EXPECT_EQ(error, "DrtOutputResolver: peak_luminance must be positive.");
  ExpectUnchanged(output);

  ExportColorProfileConfig export_encoding{ColorUtils::ColorSpace::REC2020, ColorUtils::EOTF::HLG,
                                           -1.0f};
  payload.peak_luminance = 100.0f;
  EXPECT_FALSE(DrtOutputResolver::Resolve(payload, &export_encoding, &output, &error));
  ExpectUnchanged(output);
}

constexpr std::array kDrtSpaces = {DrtColorSpace::Rec709, DrtColorSpace::P3D65,
                                   DrtColorSpace::Rec2020};
constexpr std::array kDrtEotfs  = {DrtEotf::SrgbPiecewise, DrtEotf::Gamma22, DrtEotf::Bt1886,
                                   DrtEotf::Gamma26,       DrtEotf::Gamma18, DrtEotf::St2084,
                                   DrtEotf::Hlg,           DrtEotf::Linear};

auto ToColorUtilsSpace(DrtColorSpace space) -> ColorUtils::ColorSpace {
  switch (space) {
    case DrtColorSpace::P3D65:
      return ColorUtils::ColorSpace::P3_D65;
    case DrtColorSpace::Rec2020:
      return ColorUtils::ColorSpace::REC2020;
    default:
      return ColorUtils::ColorSpace::REC709;
  }
}

auto PairLabel(DrtColorSpace space, DrtEotf eotf) -> std::string {
  return std::to_string(static_cast<int>(space)) + "/" + std::to_string(static_cast<int>(eotf));
}

/// The display-linear scale of each EOTF, in its output units: ST 2084 takes cd/m^2 of reference
/// white, HLG takes 1.0 at the 1000-nit peak of the HLG reference display, each other EOTF takes
/// the output as it is.
auto ExpectedAcesScale(ColorUtils::EOTF eotf) -> float {
  switch (eotf) {
    case ColorUtils::EOTF::ST2084:
      return 100.0f;
    case ColorUtils::EOTF::HLG:
      return 0.1f;
    default:
      return 1.0f;
  }
}

TEST(DrtOutputResolver, EachEncodingSpaceResolvesWithEachEotfForAldrtAndAces) {
  for (const auto method : {DrtMethod::Aldrt, DrtMethod::Aces20}) {
    for (const auto space : kDrtSpaces) {
      for (const auto eotf : kDrtEotfs) {
        const std::string label = std::to_string(static_cast<int>(method)) + " " +
                                  PairLabel(space, eotf);
        DrtPayload        payload;
        payload.method         = method;
        payload.encoding_space = space;
        payload.encoding_eotf  = eotf;
        payload.peak_luminance = 1000.0f;
        auto        output     = SentinelOutput();
        std::string error;
        ASSERT_TRUE(DrtOutputResolver::Resolve(payload, nullptr, &output, &error))
            << label << ": " << error;
        EXPECT_EQ(output.encoding_space_, ToColorUtilsSpace(space)) << label;
        EXPECT_EQ(static_cast<int>(output.eotf_), static_cast<int>(eotf)) << label;
        const bool hdr = ColorUtils::IsHdrDisplayEotf(output.eotf_);
        EXPECT_EQ(output.peak_luminance_, hdr ? 1000.0f : 100.0f) << label;
        if (method == DrtMethod::Aldrt) {
          EXPECT_EQ(output.method_, ColorUtils::ODTMethod::ALDRT) << label;
          EXPECT_EQ(output.display_linear_scale_, aldrt::DisplayLinearScale(output.eotf_)) << label;
          EXPECT_GT(output.aldrt_params_.headroom, output.aldrt_params_.mid_grey_out) << label;
        } else {
          EXPECT_EQ(output.method_, ColorUtils::ODTMethod::ACES_2_0) << label;
          EXPECT_FLOAT_EQ(output.display_linear_scale_, ExpectedAcesScale(output.eotf_)) << label;
          EXPECT_NE(output.aces_params_.table_hues_, nullptr) << label;
        }
      }
    }
  }
}

TEST(DrtOutputResolver, EachEncodingSpaceResolvesWithEachEotfForOpenDrt) {
  // OpenDRT stays until AL5; its gamut follows the space and its tone intent follows the EOTF.
  for (const auto [space, display_gamut] :
       {std::pair{DrtColorSpace::Rec709, 0}, std::pair{DrtColorSpace::P3D65, 1},
        std::pair{DrtColorSpace::Rec2020, 2}}) {
    for (const auto eotf : kDrtEotfs) {
      const std::string label = PairLabel(space, eotf);
      DrtPayload        payload;
      payload.method         = DrtMethod::OpenDrt;
      payload.encoding_space = space;
      payload.encoding_eotf  = eotf;
      payload.peak_luminance = 1000.0f;
      ColorUtils::TO_OUTPUT_Params output;
      std::string                  error;
      ASSERT_TRUE(DrtOutputResolver::Resolve(payload, nullptr, &output, &error))
          << label << ": " << error;
      EXPECT_EQ(output.open_drt_params_.display_gamut_, display_gamut) << label;
      // Display light 1.0 is 100 nits for SDR (rendered for 100 nits) and Linear, and 1000 nits
      // for HLG; ST 2084 takes units of 100 nits.
      const float expected_dsc = eotf == DrtEotf::St2084 ? 0.01f
                                 : eotf == DrtEotf::Hlg  ? 0.1f
                                                         : 1.0f;
      EXPECT_FLOAT_EQ(output.open_drt_params_.ts_dsc_, expected_dsc) << label;
    }
  }
}

TEST(DrtOutputResolver, PeakLuminanceIsNotReadForAnSdrEotf) {
  for (const auto method : {DrtMethod::Aldrt, DrtMethod::Aces20, DrtMethod::OpenDrt}) {
    for (const auto eotf : {DrtEotf::SrgbPiecewise, DrtEotf::Gamma22, DrtEotf::Bt1886,
                            DrtEotf::Gamma26, DrtEotf::Gamma18}) {
      const std::string label = std::to_string(static_cast<int>(method)) + " " +
                                std::to_string(static_cast<int>(eotf));
      DrtPayload        sdr;
      sdr.method         = method;
      sdr.encoding_space = DrtColorSpace::Rec2020;
      sdr.encoding_eotf  = eotf;
      sdr.peak_luminance = 100.0f;
      DrtPayload stored_peak     = sdr;
      // The stored value of the disabled control, and a value that no peak can have.
      ColorUtils::TO_OUTPUT_Params reference;
      std::string                  error;
      ASSERT_TRUE(DrtOutputResolver::Resolve(sdr, nullptr, &reference, &error)) << label << error;
      for (const float peak : {1000.0f, 0.0f}) {
        stored_peak.peak_luminance = peak;
        ColorUtils::TO_OUTPUT_Params output;
        ASSERT_TRUE(DrtOutputResolver::Resolve(stored_peak, nullptr, &output, &error))
            << label << " peak " << peak << ": " << error;
        EXPECT_EQ(output.peak_luminance_, 100.0f) << label;
        EXPECT_EQ(output.display_linear_scale_, reference.display_linear_scale_) << label;
        EXPECT_EQ(output.aldrt_params_.headroom, reference.aldrt_params_.headroom) << label;
        EXPECT_EQ(output.aces_params_.ts_params_.forward_limit_,
                  reference.aces_params_.ts_params_.forward_limit_)
            << label;
        EXPECT_EQ(output.open_drt_params_.ts_s1_, reference.open_drt_params_.ts_s1_) << label;
        EXPECT_EQ(output.open_drt_params_.ts_dsc_, reference.open_drt_params_.ts_dsc_) << label;
      }
    }
  }
}

TEST(DrtOutputResolver, HlgDisplayScaleIsTheSt2084ScaleOverTheHlgReferencePeak) {
  // ST 2084 takes the output in cd/m^2; HLG takes the same light with 1.0 at the 1000-nit peak of
  // the HLG reference display. Before AL2 the ACES HLG scale was 1, which clipped HLG at 100 nits.
  for (const auto method : {DrtMethod::Aces20, DrtMethod::Aldrt}) {
    DrtPayload payload;
    payload.method         = method;
    payload.encoding_space = DrtColorSpace::Rec709;
    payload.peak_luminance = 1000.0f;
    payload.encoding_eotf  = DrtEotf::St2084;
    ColorUtils::TO_OUTPUT_Params pq;
    std::string                  error;
    ASSERT_TRUE(DrtOutputResolver::Resolve(payload, nullptr, &pq, &error)) << error;
    payload.encoding_eotf = DrtEotf::Hlg;
    ColorUtils::TO_OUTPUT_Params hlg;
    ASSERT_TRUE(DrtOutputResolver::Resolve(payload, nullptr, &hlg, &error)) << error;
    EXPECT_FLOAT_EQ(hlg.display_linear_scale_,
                    pq.display_linear_scale_ / ColorUtils::kHlgReferenceDisplayPeakNits)
        << static_cast<int>(method);
  }
}

TEST(DrtOutputResolver, OpenDrtResolvesSrgbPiecewiseForRec709AndP3D65) {
  for (const auto [space, encoding_space, display_gamut] :
       {std::tuple{DrtColorSpace::Rec709, ColorUtils::ColorSpace::REC709, 0},
        std::tuple{DrtColorSpace::P3D65, ColorUtils::ColorSpace::P3_D65, 1}}) {
    DrtPayload payload;
    payload.method         = DrtMethod::OpenDrt;
    payload.encoding_space = space;
    payload.encoding_eotf  = DrtEotf::SrgbPiecewise;
    ColorUtils::TO_OUTPUT_Params output;
    std::string                  error;
    ASSERT_TRUE(DrtOutputResolver::Resolve(payload, nullptr, &output, &error)) << error;
    EXPECT_EQ(output.method_, ColorUtils::ODTMethod::OPEN_DRT);
    EXPECT_EQ(output.encoding_space_, encoding_space);
    EXPECT_EQ(output.eotf_, ColorUtils::EOTF::SRGB_PIECEWISE);
    EXPECT_EQ(output.display_linear_scale_, 1.0f);
    EXPECT_EQ(output.open_drt_params_.display_gamut_, display_gamut);
    EXPECT_EQ(output.open_drt_params_.surround_, 2);
    EXPECT_EQ(output.open_drt_params_.display_eotf_, 1);

    // The sRGB display shares the gamma 2.2 tonescale; only the encoding curve differs.
    DrtPayload gamma_payload    = payload;
    gamma_payload.encoding_eotf = DrtEotf::Gamma22;
    ColorUtils::TO_OUTPUT_Params gamma_output;
    ASSERT_TRUE(DrtOutputResolver::Resolve(gamma_payload, nullptr, &gamma_output, &error)) << error;
    EXPECT_EQ(output.open_drt_params_.ts_s1_, gamma_output.open_drt_params_.ts_s1_);
    EXPECT_EQ(output.open_drt_params_.ts_dsc_, gamma_output.open_drt_params_.ts_dsc_);
  }

  // Export to an sRGB file with OpenDRT resolves through the same display encoding.
  DrtPayload payload;
  payload.method = DrtMethod::OpenDrt;
  ExportColorProfileConfig     export_encoding{ColorUtils::ColorSpace::REC709,
                                           ColorUtils::EOTF::SRGB_PIECEWISE, 100.0f};
  ColorUtils::TO_OUTPUT_Params output;
  std::string                  error;
  ASSERT_TRUE(DrtOutputResolver::Resolve(payload, &export_encoding, &output, &error)) << error;
  EXPECT_EQ(output.eotf_, ColorUtils::EOTF::SRGB_PIECEWISE);
}

TEST(DrtOutputResolver, AcesResolutionFillsTablesAndPqDisplayScale) {
  DrtPayload payload;
  payload.method         = DrtMethod::Aces20;
  payload.encoding_space = DrtColorSpace::Rec2020;
  payload.encoding_eotf  = DrtEotf::St2084;
  payload.limiting_space = DrtColorSpace::Rec2020;
  payload.peak_luminance = 1000.0f;
  ColorUtils::TO_OUTPUT_Params output;
  std::string                  error;
  ASSERT_TRUE(DrtOutputResolver::Resolve(payload, nullptr, &output, &error)) << error;
  EXPECT_EQ(output.method_, ColorUtils::ODTMethod::ACES_2_0);
  EXPECT_EQ(output.encoding_space_, ColorUtils::ColorSpace::REC2020);
  EXPECT_EQ(output.eotf_, ColorUtils::EOTF::ST2084);
  EXPECT_EQ(output.peak_luminance_, 1000.0f);
  EXPECT_EQ(output.display_linear_scale_, ColorUtils::ref_lum);
  EXPECT_NE(output.aces_params_.table_reach_M_, nullptr);
  EXPECT_NE(output.aces_params_.table_hues_, nullptr);
  EXPECT_NE(output.aces_params_.table_upper_hull_gammas_, nullptr);
  EXPECT_NE(output.aces_params_.table_gamut_cusps_, nullptr);
}

TEST(DrtOutputResolver, ExportEncodingReplacesPayloadEncodingButNotLimitingSpace) {
  DrtPayload payload;
  payload.method         = DrtMethod::Aces20;
  payload.limiting_space = DrtColorSpace::P3D65;
  ExportColorProfileConfig export_encoding{ColorUtils::ColorSpace::REC2020, ColorUtils::EOTF::HLG,
                                           1000.0f};
  ColorUtils::TO_OUTPUT_Params output;
  std::string                  error;
  ASSERT_TRUE(DrtOutputResolver::Resolve(payload, &export_encoding, &output, &error)) << error;
  EXPECT_EQ(output.encoding_space_, ColorUtils::ColorSpace::REC2020);
  EXPECT_EQ(output.eotf_, ColorUtils::EOTF::HLG);
  EXPECT_EQ(output.peak_luminance_, 1000.0f);
  const cv::Matx33f p3_to_2020 = ColorUtils::RGB_TO_XYZ_f33(ColorUtils::ColorSpace::P3_D65) *
                                 ColorUtils::XYZ_TO_RGB_f33(ColorUtils::ColorSpace::REC2020);
  for (int i = 0; i < 9; ++i) {
    EXPECT_EQ(output.limit_to_display_matx_.val[i], p3_to_2020.val[i]) << i;
  }

  // Export spaces outside the DRT encoding domain encode as Rec.709, as the export path did
  // before G10.5.
  export_encoding.encoding_space = ColorUtils::ColorSpace::PROPHOTO;
  ASSERT_TRUE(DrtOutputResolver::Resolve(payload, &export_encoding, &output, &error)) << error;
  EXPECT_EQ(output.encoding_space_, ColorUtils::ColorSpace::REC709);
}

auto FilmPrintPayload() -> DrtPayload {
  DrtPayload payload;
  payload.method         = DrtMethod::FilmPrint;
  payload.encoding_space = DrtColorSpace::Rec709;
  payload.encoding_eotf  = DrtEotf::Gamma22;
  return payload;
}

TEST(DrtOutputResolver, FilmPrintResolvesRec709SdrEncodings) {
  for (const auto [eotf, resolved_eotf] :
       {std::tuple{DrtEotf::Gamma22, ColorUtils::EOTF::GAMMA_2_2},
        std::tuple{DrtEotf::SrgbPiecewise, ColorUtils::EOTF::SRGB_PIECEWISE},
        std::tuple{DrtEotf::Bt1886, ColorUtils::EOTF::BT1886},
        std::tuple{DrtEotf::Gamma26, ColorUtils::EOTF::GAMMA_2_6},
        std::tuple{DrtEotf::Gamma18, ColorUtils::EOTF::GAMMA_1_8}}) {
    auto payload          = FilmPrintPayload();
    payload.encoding_eotf = eotf;
    ColorUtils::TO_OUTPUT_Params output;
    std::string                  error;
    ASSERT_TRUE(DrtOutputResolver::Resolve(payload, nullptr, &output, &error)) << error;
    EXPECT_EQ(output.method_, ColorUtils::ODTMethod::FILM_PRINT);
    EXPECT_EQ(output.encoding_space_, ColorUtils::ColorSpace::REC709);
    EXPECT_EQ(output.eotf_, resolved_eotf);
    EXPECT_EQ(output.display_linear_scale_, 1.0f);
  }
}

TEST(DrtOutputResolver, FilmPrintRejectsHdrAndLinearEncodings) {
  for (const auto [eotf, name] :
       {std::tuple{DrtEotf::St2084, "st2084"}, std::tuple{DrtEotf::Hlg, "hlg"},
        std::tuple{DrtEotf::Linear, "linear"}}) {
    auto payload          = FilmPrintPayload();
    payload.encoding_eotf = eotf;
    auto        output    = SentinelOutput();
    std::string error;
    EXPECT_FALSE(DrtOutputResolver::Resolve(payload, nullptr, &output, &error));
    EXPECT_EQ(error, std::string{"DrtOutputResolver: the film print encodes only SDR display "
                                 "curves, not "} +
                         name + ".");
    ExpectUnchanged(output);
  }
}

TEST(DrtOutputResolver, FilmPrintRejectsAnEncodingSpaceOtherThanRec709) {
  for (const auto [space, name] : {std::tuple{DrtColorSpace::Rec2020, "rec2020"},
                                   std::tuple{DrtColorSpace::P3D65, "p3_d65"}}) {
    auto payload           = FilmPrintPayload();
    payload.encoding_space = space;
    auto        output     = SentinelOutput();
    std::string error;
    EXPECT_FALSE(DrtOutputResolver::Resolve(payload, nullptr, &output, &error));
    EXPECT_EQ(error, std::string{"DrtOutputResolver: the film print encodes only Rec. 709, not "} +
                         name + ".");
    ExpectUnchanged(output);
  }
}

TEST(DrtOutputResolver, FilmPrintExportOverrideFollowsTheSameRule) {
  const auto                   payload = FilmPrintPayload();
  std::string                  error;

  ExportColorProfileConfig     sdr{ColorUtils::ColorSpace::REC709, ColorUtils::EOTF::SRGB_PIECEWISE,
                               100.0f};
  ColorUtils::TO_OUTPUT_Params output;
  ASSERT_TRUE(DrtOutputResolver::Resolve(payload, &sdr, &output, &error)) << error;
  EXPECT_EQ(output.eotf_, ColorUtils::EOTF::SRGB_PIECEWISE);

  const ExportColorProfileConfig rejected[] = {
      {ColorUtils::ColorSpace::REC709, ColorUtils::EOTF::ST2084, 1000.0f},
      {ColorUtils::ColorSpace::REC709, ColorUtils::EOTF::HLG, 1000.0f},
      {ColorUtils::ColorSpace::REC709, ColorUtils::EOTF::LINEAR, 100.0f},
      {ColorUtils::ColorSpace::REC2020, ColorUtils::EOTF::GAMMA_2_2, 100.0f},
      {ColorUtils::ColorSpace::P3_D65, ColorUtils::EOTF::GAMMA_2_2, 100.0f},
      // Other methods encode this space as Rec. 709. The film print stops.
      {ColorUtils::ColorSpace::PROPHOTO, ColorUtils::EOTF::GAMMA_2_2, 100.0f},
  };
  for (const auto& config : rejected) {
    auto refused = SentinelOutput();
    EXPECT_FALSE(DrtOutputResolver::Resolve(payload, &config, &refused, &error));
    EXPECT_NE(error.find("the film print encodes only"), std::string::npos) << error;
    ExpectUnchanged(refused);
  }

  // The override replaces the stored encoding: a stored HDR encoding does not stop an SDR export.
  auto stored_hdr           = payload;
  stored_hdr.encoding_space = DrtColorSpace::Rec2020;
  stored_hdr.encoding_eotf  = DrtEotf::St2084;
  EXPECT_TRUE(DrtOutputResolver::Resolve(stored_hdr, &sdr, &output, &error)) << error;
}

TEST(DrtOutputResolver, FilmPrintHdrThrowsFromResolveNode) {
  auto node             = DrtNodeModel::MakeDefault(NodeId{"drt"});
  auto payload          = FilmPrintPayload();
  payload.encoding_eotf = DrtEotf::St2084;
  node->Params().ReplaceParams(payload);
  try {
    (void)DrtOutputResolver::ResolveNode(*node, std::nullopt, "ExecuteTestDrt");
    FAIL() << "ResolveNode accepted a film print with HDR";
  } catch (const std::runtime_error& error) {
    EXPECT_EQ(std::string(error.what()),
              "ExecuteTestDrt: DrtOutputResolver: the film print encodes only SDR display curves, "
              "not st2084.");
  }
}

TEST(DrtOutputResolver, ResolveNodeThrowsWithCallerPrefixAndReadsNodeParameters) {
  auto node             = DrtNodeModel::MakeDefault(NodeId{"drt"});
  auto payload          = node->Params().Params();
  payload.encoding_eotf = static_cast<DrtEotf>(42);
  node->Params().ReplaceParams(payload);
  try {
    (void)DrtOutputResolver::ResolveNode(*node, std::nullopt, "ExecuteTestDrt");
    FAIL() << "ResolveNode accepted an unknown EOTF";
  } catch (const std::runtime_error& error) {
    EXPECT_EQ(std::string(error.what()),
              "ExecuteTestDrt: DrtOutputResolver: unsupported DRT encoding EOTF 42.");
  }

  payload.encoding_space = DrtColorSpace::Rec2020;
  payload.encoding_eotf  = DrtEotf::Hlg;
  payload.peak_luminance = 400.0f;
  node->Params().ReplaceParams(payload);
  const auto resolved = DrtOutputResolver::ResolveNode(*node, std::nullopt, "ExecuteTestDrt");
  // ALDRT is the method of the default node (ALDRT plan, phase AL4).
  EXPECT_EQ(resolved.method_, ColorUtils::ODTMethod::ALDRT);
  EXPECT_EQ(resolved.eotf_, ColorUtils::EOTF::HLG);
  EXPECT_EQ(resolved.peak_luminance_, 400.0f);
}

TEST(DrtOutputResolver, ResolveFillsTheAldrtRuntimeInThePrimariesOfTheEncodingSpace) {
  DrtPayload payload;
  payload.method         = DrtMethod::Aldrt;
  payload.encoding_space = DrtColorSpace::P3D65;
  payload.encoding_eotf  = DrtEotf::St2084;
  // The limiting space is for ACES 2.0 only.
  payload.limiting_space = DrtColorSpace::Rec709;
  payload.peak_luminance = 1000.0f;
  payload.aldrt.contrast = 1.5f;
  ColorUtils::TO_OUTPUT_Params resolved;
  std::string                  error;
  ASSERT_TRUE(DrtOutputResolver::Resolve(payload, nullptr, &resolved, &error)) << error;
  EXPECT_EQ(resolved.method_, ColorUtils::ODTMethod::ALDRT);
  EXPECT_EQ(resolved.encoding_space_, ColorUtils::ColorSpace::P3_D65);
  EXPECT_EQ(resolved.display_linear_scale_, 203.0f);
  EXPECT_EQ(resolved.limit_to_display_matx_, cv::Matx33f::eye());
  const auto& aldrt = resolved.aldrt_params_;
  EXPECT_EQ(aldrt.render_to_display, aldrt::kRenderToP3D65);
  EXPECT_EQ(aldrt.ap1_to_render, aldrt::kAp1ToRender);
  EXPECT_EQ(aldrt.render_to_norm, aldrt::kRenderToBt2020);
  EXPECT_DOUBLE_EQ(aldrt.contrast, 1.5);
  EXPECT_DOUBLE_EQ(aldrt.headroom, 1000.0 / 203.0);

  // An export override replaces the encoding: Rec.709 sRGB is SDR.
  const ExportColorProfileConfig srgb{ColorUtils::ColorSpace::REC709,
                                      ColorUtils::EOTF::SRGB_PIECEWISE, 100.0f};
  ASSERT_TRUE(DrtOutputResolver::Resolve(payload, &srgb, &resolved, &error)) << error;
  EXPECT_EQ(resolved.aldrt_params_.render_to_display, aldrt::kRenderToRec709);
  EXPECT_DOUBLE_EQ(resolved.aldrt_params_.headroom, 1.0);
  EXPECT_EQ(resolved.display_linear_scale_, 1.0f);
}

TEST(DrtOutputResolver, AldrtWithoutRoomForMidGreyFailsAndKeepsTheOutput) {
  DrtPayload payload;
  payload.method         = DrtMethod::Aldrt;
  payload.encoding_eotf  = DrtEotf::Linear;
  payload.peak_luminance = 5.0f;
  auto        output     = SentinelOutput();
  std::string error;
  EXPECT_FALSE(DrtOutputResolver::Resolve(payload, nullptr, &output, &error));
  EXPECT_NE(error.find("ALDRT: mid_grey_out"), std::string::npos) << error;
  ExpectUnchanged(output);
}

TEST(DrtOutputResolver, ResolveNodeMethodGivesTheMethodOfTheDisplayTransform) {
  auto node    = DrtNodeModel::MakeDefault(NodeId{"drt"});
  auto payload = node->Params().Params();
  for (const auto& [method, expected] :
       {std::pair{DrtMethod::Aldrt, ColorUtils::ODTMethod::ALDRT},
        std::pair{DrtMethod::Aces20, ColorUtils::ODTMethod::ACES_2_0},
        std::pair{DrtMethod::OpenDrt, ColorUtils::ODTMethod::OPEN_DRT},
        std::pair{DrtMethod::FilmPrint, ColorUtils::ODTMethod::FILM_PRINT}}) {
    payload.method = method;
    node->Params().ReplaceParams(payload);
    EXPECT_EQ(DrtOutputResolver::ResolveNodeMethod(*node, "test"), expected);
    EXPECT_EQ(DrtOutputResolver::ResolveNodeMethod(*node, "test"),
              DrtOutputResolver::ResolveNode(*node, std::nullopt, "test").method_);
  }
  // Negative Scan shows its linear AP1 with ALDRT, the display transform of the resolver.
  payload.method                    = DrtMethod::FilmPrint;
  payload.film_print.print_material = "negative_scan";
  node->Params().ReplaceParams(payload);
  EXPECT_EQ(DrtOutputResolver::ResolveNodeMethod(*node, "test"), ColorUtils::ODTMethod::ALDRT);
  EXPECT_EQ(DrtOutputResolver::ResolveNodeMethod(*node, "test"),
            DrtOutputResolver::ResolveNode(*node, std::nullopt, "test").method_);

  payload.method = static_cast<DrtMethod>(9);
  node->Params().ReplaceParams(payload);
  EXPECT_THROW((void)DrtOutputResolver::ResolveNodeMethod(*node, "test"), std::runtime_error);
}

/// Each resolved value that the ALDRT display pass reads.
void ExpectEqualAldrtOutput(const ColorUtils::TO_OUTPUT_Params& lhs,
                            const ColorUtils::TO_OUTPUT_Params& rhs) {
  EXPECT_EQ(lhs.method_, rhs.method_);
  EXPECT_EQ(lhs.encoding_space_, rhs.encoding_space_);
  EXPECT_EQ(lhs.eotf_, rhs.eotf_);
  EXPECT_EQ(lhs.peak_luminance_, rhs.peak_luminance_);
  EXPECT_EQ(lhs.display_linear_scale_, rhs.display_linear_scale_);
  EXPECT_EQ(lhs.limit_to_display_matx_, rhs.limit_to_display_matx_);
  const auto& a = lhs.aldrt_params_;
  const auto& b = rhs.aldrt_params_;
  EXPECT_EQ(std::tie(a.contrast, a.mid_grey_out, a.purity, a.rolloff, a.coupling, a.hue_flow,
                     a.hue_flow_gamut, a.headroom, a.tone_a, a.tone_b),
            std::tie(b.contrast, b.mid_grey_out, b.purity, b.rolloff, b.coupling, b.hue_flow,
                     b.hue_flow_gamut, b.headroom, b.tone_a, b.tone_b));
  EXPECT_EQ(a.ap1_to_render, b.ap1_to_render);
  EXPECT_EQ(a.render_to_norm, b.render_to_norm);
  EXPECT_EQ(a.render_to_display, b.render_to_display);
  EXPECT_EQ(a.plane_yellow, b.plane_yellow);
  EXPECT_EQ(a.plane_green, b.plane_green);
  EXPECT_EQ(a.half_zero_cos, b.half_zero_cos);
  EXPECT_EQ(a.half_zero_sin, b.half_zero_sin);
}

// The stored OpenDRT object has no effect on the rendering (ALDRT plan, section 2.3, rule 3): two
// documents that differ only in it, and a document with the same encoding and no object, resolve
// to equal ALDRT output.
TEST(DrtOutputResolver, StoredOpenDrtParametersDoNotChangeTheResolvedTransform) {
  const auto stored                         = test::StoredOpenDrtParamsJson();
  auto       other                          = stored;
  other["open_drt"]["look_preset"]          = "umbra";
  other["open_drt"]["tonescale_preset"]     = "high_contrast";
  other["open_drt"]["parameters"]["tn_con"] = 2.0;
  other["open_drt"]["creative_white"]       = "d50";
  auto without_object                       = stored;
  without_object.erase("open_drt");
  without_object["method"] = "aldrt";

  std::array<ColorUtils::TO_OUTPUT_Params, 3> outputs;
  std::size_t                                 index = 0;
  for (const nlohmann::json* json :
       std::array<const nlohmann::json*, 3>{&stored, &other, &without_object}) {
    auto node = DrtNodeModel::MakeDefault(NodeId{"drt"});
    node->Params().LoadJson(*json);
    outputs[index++] = DrtOutputResolver::ResolveNode(*node, std::nullopt, "test");
  }
  EXPECT_EQ(outputs[0].method_, ColorUtils::ODTMethod::ALDRT);
  EXPECT_EQ(outputs[0].encoding_space_, ColorUtils::ColorSpace::REC2020);
  EXPECT_EQ(outputs[0].eotf_, ColorUtils::EOTF::ST2084);
  EXPECT_EQ(outputs[0].peak_luminance_, 1000.0f);
  EXPECT_DOUBLE_EQ(outputs[0].aldrt_params_.contrast, static_cast<double>(AldrtParams{}.contrast));
  EXPECT_DOUBLE_EQ(outputs[0].aldrt_params_.headroom, 1000.0 / 203.0);
  ExpectEqualAldrtOutput(outputs[0], outputs[1]);
  ExpectEqualAldrtOutput(outputs[0], outputs[2]);
}

TEST(DrtOutputResolver, NegativeScanResolvesAsAldrtWithTheDocumentEncoding) {
  // The Negative Scan form of Film Print: its linear AP1 shows through ALDRT with the ALDRT values
  // and the encoding of the document (ALDRT plan, phase AL3), as method ALDRT resolves them.
  DrtPayload scan;
  scan.method                    = DrtMethod::FilmPrint;
  scan.film_print.print_material = "negative_scan";
  scan.encoding_space            = DrtColorSpace::Rec2020;
  scan.encoding_eotf             = DrtEotf::St2084;
  scan.peak_luminance            = 1000.0f;
  scan.aldrt.purity              = 1.5f;
  scan.aldrt.mid_grey_out        = 0.12f;
  ColorUtils::TO_OUTPUT_Params resolved;
  std::string                  error;
  ASSERT_TRUE(DrtOutputResolver::Resolve(scan, nullptr, &resolved, &error)) << error;

  DrtPayload aldrt = scan;
  aldrt.method     = DrtMethod::Aldrt;
  ColorUtils::TO_OUTPUT_Params expected;
  ASSERT_TRUE(DrtOutputResolver::Resolve(aldrt, nullptr, &expected, &error)) << error;

  EXPECT_EQ(resolved.method_, ColorUtils::ODTMethod::ALDRT);
  EXPECT_EQ(resolved.encoding_space_, ColorUtils::ColorSpace::REC2020);
  EXPECT_EQ(resolved.eotf_, ColorUtils::EOTF::ST2084);
  EXPECT_EQ(resolved.peak_luminance_, 1000.0f);
  EXPECT_EQ(resolved.display_linear_scale_, expected.display_linear_scale_);
  const auto& got  = resolved.aldrt_params_;
  const auto& want = expected.aldrt_params_;
  EXPECT_DOUBLE_EQ(got.purity, static_cast<double>(1.5f));
  EXPECT_DOUBLE_EQ(got.mid_grey_out, static_cast<double>(0.12f));
  EXPECT_DOUBLE_EQ(got.headroom, 1000.0 / 203.0);
  EXPECT_EQ(got.tone_a, want.tone_a);
  EXPECT_EQ(got.tone_b, want.tone_b);
  EXPECT_EQ(got.render_to_display, want.render_to_display);
  EXPECT_EQ(got.render_to_display, aldrt::kRenderToRec2020);

  // A print form keeps its own method and the Rec. 709 SDR rule.
  DrtPayload print                = scan;
  print.film_print.print_material = "kodak_2383";
  print.encoding_space            = DrtColorSpace::Rec709;
  print.encoding_eotf             = DrtEotf::Gamma22;
  ASSERT_TRUE(DrtOutputResolver::Resolve(print, nullptr, &resolved, &error)) << error;
  EXPECT_EQ(resolved.method_, ColorUtils::ODTMethod::FILM_PRINT);
}

}  // namespace
}  // namespace alcedo
