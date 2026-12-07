//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "io/image/export_icc_profile_resolver.hpp"

#include <gtest/gtest.h>
#include <lcms2.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "color/color_encoding_catalog.hpp"
#include "color/color_encoding_math.h"
#include "icc_tone_curve_test_support.hpp"

namespace alcedo {
namespace {

using ColorSpace = ColorUtils::ColorSpace;
using EOTF = ColorUtils::EOTF;

TEST(ExportIccProfileResolverTests, SupportedProfilesResolveToBytes) {
  const std::array<ExportColorProfileConfig, 9> configs = {{
      {ColorSpace::REC709, EOTF::BT1886, 100.0f},
      {ColorSpace::REC709, EOTF::GAMMA_2_2, 100.0f},
      {ColorSpace::P3_D65, EOTF::GAMMA_2_2, 100.0f},
      {ColorSpace::P3_D65, EOTF::ST2084, 600.0f},
      {ColorSpace::P3_D60, EOTF::GAMMA_2_6, 100.0f},
      {ColorSpace::P3_DCI, EOTF::GAMMA_2_6, 100.0f},
      {ColorSpace::XYZ, EOTF::GAMMA_2_6, 100.0f},
      {ColorSpace::REC2020, EOTF::ST2084, 600.0f},
      {ColorSpace::REC2020, EOTF::HLG, 600.0f},
  }};

  for (const auto& config : configs) {
    const auto bytes = ExportIccProfileResolver::ResolveIccProfileBytes(config);
    EXPECT_FALSE(bytes.empty()) << ColorUtils::ColorSpaceToString(config.encoding_space) << "/"
                                << ColorUtils::EOTFToString(config.encoding_eotf);
  }
}

TEST(ExportIccProfileResolverTests, SupportedProfilesResolveToExistingFiles) {
  const std::array<ExportColorProfileConfig, 9> configs = {{
      {ColorSpace::REC709, EOTF::BT1886, 100.0f},
      {ColorSpace::REC709, EOTF::GAMMA_2_2, 100.0f},
      {ColorSpace::P3_D65, EOTF::GAMMA_2_2, 100.0f},
      {ColorSpace::P3_D65, EOTF::ST2084, 600.0f},
      {ColorSpace::P3_D60, EOTF::GAMMA_2_6, 100.0f},
      {ColorSpace::P3_DCI, EOTF::GAMMA_2_6, 100.0f},
      {ColorSpace::XYZ, EOTF::GAMMA_2_6, 100.0f},
      {ColorSpace::REC2020, EOTF::ST2084, 600.0f},
      {ColorSpace::REC2020, EOTF::HLG, 600.0f},
  }};

  for (const auto& config : configs) {
    const auto path = ExportIccProfileResolver::ResolveConfigProfilePath(config);
    ASSERT_TRUE(path.has_value()) << ColorUtils::ColorSpaceToString(config.encoding_space) << "/"
                                  << ColorUtils::EOTFToString(config.encoding_eotf);
    EXPECT_TRUE(std::filesystem::exists(*path));
    EXPECT_TRUE(std::filesystem::is_regular_file(*path));
  }
}

// The embedded profile must decode the exported code values with the curve that encoded them; a
// profile with another curve shifts the colors a color-managed viewer shows (issue #391).
TEST(ExportIccProfileResolverTests, SdrProfilesDeclareTheEncodingToneCurve) {
  const std::array<ExportColorProfileConfig, 8> configs = {{
      {ColorSpace::REC709, EOTF::BT1886, 100.0f},
      {ColorSpace::REC709, EOTF::GAMMA_2_2, 100.0f},
      {ColorSpace::REC709, EOTF::SRGB_PIECEWISE, 100.0f},
      {ColorSpace::P3_D65, EOTF::GAMMA_2_2, 100.0f},
      {ColorSpace::P3_D65, EOTF::SRGB_PIECEWISE, 100.0f},
      {ColorSpace::P3_D60, EOTF::GAMMA_2_6, 100.0f},
      {ColorSpace::P3_DCI, EOTF::GAMMA_2_6, 100.0f},
      {ColorSpace::XYZ, EOTF::GAMMA_2_6, 100.0f},
  }};

  for (const auto& config : configs) {
    const std::string label = ColorUtils::ColorSpaceToString(config.encoding_space) + "/" +
                              ColorUtils::EOTFToString(config.encoding_eotf);
    const auto bytes = ExportIccProfileResolver::ResolveIccProfileBytes(config);
    ASSERT_GE(bytes.size(), 20u) << label;
    EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(bytes.data() + 16), 4), "RGB ")
        << label;
    for (const std::string_view tag : {"rTRC", "gTRC", "bTRC"}) {
      const auto curve = icc_tone_curve_test::ReadIccToneCurve(bytes, tag);
      ASSERT_TRUE(curve.has_value()) << label << " " << tag;
      for (const double code : {0.02, 0.05, 0.1, 0.18, 0.25, 0.5, 0.75, 1.0}) {
        const double expected =
            CeDecode(static_cast<int>(config.encoding_eotf), static_cast<float>(code));
        EXPECT_NEAR(curve->Evaluate(code), expected, 5e-4)
            << label << " " << tag << " code value " << code;
      }
    }
  }
}

// ---- Each encoding space with each EOTF (ALDRT plan, section 2.4) ------------------------------

constexpr std::array kDisplaySpaces = {ColorSpace::REC709, ColorSpace::P3_D65, ColorSpace::REC2020};
constexpr std::array kDisplayEotfs  = {EOTF::SRGB_PIECEWISE, EOTF::GAMMA_2_2, EOTF::BT1886,
                                       EOTF::GAMMA_2_6,      EOTF::GAMMA_1_8, EOTF::ST2084,
                                       EOTF::HLG,            EOTF::LINEAR};

/// The 8 of the 24 pairs that have a bundled file of config/icc/, and that file.
const std::array<std::pair<ExportColorProfileConfig, std::string_view>, 8> kBundledPairs = {{
    {{ColorSpace::REC709, EOTF::BT1886, 100.0f}, "rec709_bt1886.icc"},
    {{ColorSpace::REC709, EOTF::GAMMA_2_2, 100.0f}, "rec709_gamma22.icc"},
    {{ColorSpace::REC709, EOTF::SRGB_PIECEWISE, 100.0f}, "srgb_piecewise.icc"},
    {{ColorSpace::P3_D65, EOTF::GAMMA_2_2, 100.0f}, "p3_d65_gamma22.icc"},
    {{ColorSpace::P3_D65, EOTF::ST2084, 1000.0f}, "p3_d65_pq.icc"},
    {{ColorSpace::P3_D65, EOTF::SRGB_PIECEWISE, 100.0f}, "upstream_displayp3_compat_v4.icc"},
    {{ColorSpace::REC2020, EOTF::ST2084, 1000.0f}, "rec2020_pq.icc"},
    {{ColorSpace::REC2020, EOTF::HLG, 1000.0f}, "rec2020_hlg.icc"},
}};

auto IsBundled(const ExportColorProfileConfig& config) -> bool {
  return std::any_of(kBundledPairs.begin(), kBundledPairs.end(), [&config](const auto& pair) {
    return pair.first.encoding_space == config.encoding_space &&
           pair.first.encoding_eotf == config.encoding_eotf;
  });
}

auto Label(const ExportColorProfileConfig& config) -> std::string {
  return ColorUtils::ColorSpaceToString(config.encoding_space) + " / " +
         ColorUtils::EOTFToString(config.encoding_eotf);
}

struct ProfileCloser {
  void operator()(void* profile) const { cmsCloseProfile(profile); }
};
using ProfileHandle = std::unique_ptr<void, ProfileCloser>;

auto OpenProfile(const std::vector<uint8_t>& bytes) -> ProfileHandle {
  return ProfileHandle(
      cmsOpenProfileFromMem(bytes.data(), static_cast<cmsUInt32Number>(bytes.size())));
}

/// Display light of code value @p code in the profile curve of @p eotf, 1 at code value 1.
auto ExpectedDisplayLight(EOTF eotf, double code) -> double {
  const auto value = static_cast<float>(code);
  if (eotf == EOTF::HLG) {
    return CeGammaDecode(CeHlgDecode(value), CE_HLG_OOTF_GAMMA);
  }
  return CeDecode(static_cast<int>(eotf), value);
}

TEST(ExportIccProfileResolverTests, EachEncodingPairResolvesToAnRgbDisplayProfile) {
  for (const auto space : kDisplaySpaces) {
    for (const auto eotf : kDisplayEotfs) {
      const ExportColorProfileConfig config{space, eotf, 1000.0f};
      std::vector<uint8_t>           bytes;
      ASSERT_NO_THROW(bytes = ExportIccProfileResolver::ResolveIccProfileBytes(config))
          << Label(config);
      const ProfileHandle profile = OpenProfile(bytes);
      ASSERT_NE(profile, nullptr) << Label(config);
      EXPECT_EQ(cmsGetColorSpace(profile.get()), cmsSigRgbData) << Label(config);
      EXPECT_EQ(cmsGetDeviceClass(profile.get()), cmsSigDisplayClass) << Label(config);
    }
  }
}

TEST(ExportIccProfileResolverTests, BundledIccProfileBytesStayForTheirPairs) {
#if defined(__APPLE__)
  GTEST_SKIP() << "macOS embeds a CoreGraphics named color space where one has the pair.";
#else
  for (const auto& [config, file_name] : kBundledPairs) {
    const auto path = ExportIccProfileResolver::ResolveConfigProfilePath(config);
    ASSERT_TRUE(path.has_value()) << Label(config);
    EXPECT_EQ(path->filename().string(), file_name) << Label(config);
    std::ifstream              input(*path, std::ios::binary);
    const std::vector<uint8_t> file_bytes(std::istreambuf_iterator<char>(input), {});
    ASSERT_FALSE(file_bytes.empty()) << Label(config);
    EXPECT_EQ(ExportIccProfileResolver::ResolveIccProfileBytes(config), file_bytes)
        << Label(config);
  }
#endif
}

TEST(ExportIccProfileResolverTests, BuiltIccProfileHasThePrimariesAndTheCurveOfItsPair) {
  // A bundled LittleCMS profile of each space: the colorants of a built profile equal its own.
  const std::array<std::pair<ColorSpace, ExportColorProfileConfig>, 3> colorant_references = {{
      {ColorSpace::REC709, {ColorSpace::REC709, EOTF::GAMMA_2_2, 100.0f}},
      {ColorSpace::P3_D65, {ColorSpace::P3_D65, EOTF::GAMMA_2_2, 100.0f}},
      {ColorSpace::REC2020, {ColorSpace::REC2020, EOTF::ST2084, 1000.0f}},
  }};
  int built_pairs = 0;
  for (const auto space : kDisplaySpaces) {
    const auto reference_config =
        std::find_if(colorant_references.begin(), colorant_references.end(),
                     [space](const auto& entry) { return entry.first == space; })
            ->second;
    const auto reference_path = ExportIccProfileResolver::ResolveConfigProfilePath(reference_config);
    ASSERT_TRUE(reference_path.has_value());
    std::ifstream              input(*reference_path, std::ios::binary);
    const std::vector<uint8_t> reference_bytes(std::istreambuf_iterator<char>(input), {});
    const ProfileHandle        reference = OpenProfile(reference_bytes);
    ASSERT_NE(reference, nullptr);

    for (const auto eotf : kDisplayEotfs) {
      const ExportColorProfileConfig config{space, eotf, 1000.0f};
      if (IsBundled(config)) {
        continue;
      }
      ++built_pairs;
      const std::string label = Label(config);
      const auto        bytes = ExportIccProfileResolver::BuildDisplayIccProfile(config);
      const ProfileHandle profile = OpenProfile(bytes);
      ASSERT_NE(profile, nullptr) << label;

      // Primaries and white point of the space.
      const auto* chromaticity =
          static_cast<const cmsCIExyYTRIPLE*>(cmsReadTag(profile.get(), cmsSigChromaticityTag));
      ASSERT_NE(chromaticity, nullptr) << label;
      const auto& xy = color::GamutPrimariesXy(ColorUtils::ColorSpaceToGamutId(space));
      EXPECT_NEAR(chromaticity->Red.x, xy[0], 1e-4) << label;
      EXPECT_NEAR(chromaticity->Red.y, xy[1], 1e-4) << label;
      EXPECT_NEAR(chromaticity->Green.x, xy[2], 1e-4) << label;
      EXPECT_NEAR(chromaticity->Green.y, xy[3], 1e-4) << label;
      EXPECT_NEAR(chromaticity->Blue.x, xy[4], 1e-4) << label;
      EXPECT_NEAR(chromaticity->Blue.y, xy[5], 1e-4) << label;
      for (const auto tag : {cmsSigRedColorantTag, cmsSigGreenColorantTag, cmsSigBlueColorantTag}) {
        const auto* built    = static_cast<const cmsCIEXYZ*>(cmsReadTag(profile.get(), tag));
        const auto* expected = static_cast<const cmsCIEXYZ*>(cmsReadTag(reference.get(), tag));
        ASSERT_NE(built, nullptr) << label;
        ASSERT_NE(expected, nullptr) << label;
        EXPECT_NEAR(built->X, expected->X, 2e-4) << label;
        EXPECT_NEAR(built->Y, expected->Y, 2e-4) << label;
        EXPECT_NEAR(built->Z, expected->Z, 2e-4) << label;
      }

      // The decode curve of the EOTF.
      for (const std::string_view tag : {"rTRC", "gTRC", "bTRC"}) {
        const auto curve = icc_tone_curve_test::ReadIccToneCurve(bytes, tag);
        ASSERT_TRUE(curve.has_value()) << label << " " << tag;
        for (const double code : {0.0, 0.02, 0.05, 0.1, 0.18, 0.25, 0.5, 0.75, 0.9, 1.0}) {
          EXPECT_NEAR(curve->Evaluate(code), ExpectedDisplayLight(eotf, code), 5e-4)
              << label << " " << tag << " code value " << code;
        }
      }
    }
  }
  EXPECT_EQ(built_pairs, 16);
}

TEST(ExportIccProfileResolverTests, HdrPairProfileHasTheCicpTag) {
  const std::array<std::pair<ColorSpace, int>, 3> primaries = {
      {{ColorSpace::REC709, 1}, {ColorSpace::P3_D65, 12}, {ColorSpace::REC2020, 9}}};
  for (const auto& [space, primaries_code] : primaries) {
    for (const auto eotf : kDisplayEotfs) {
      const ExportColorProfileConfig config{space, eotf, 1000.0f};
      const ProfileHandle            profile =
          OpenProfile(ExportIccProfileResolver::BuildDisplayIccProfile(config));
      ASSERT_NE(profile, nullptr) << Label(config);
      const auto* cicp =
          static_cast<const cmsVideoSignalType*>(cmsReadTag(profile.get(), cmsSigcicpTag));
      if (eotf != EOTF::ST2084 && eotf != EOTF::HLG) {
        EXPECT_EQ(cicp, nullptr) << Label(config);
        continue;
      }
      ASSERT_NE(cicp, nullptr) << Label(config);
      EXPECT_EQ(cicp->ColourPrimaries, primaries_code) << Label(config);
      EXPECT_EQ(cicp->TransferCharacteristics, eotf == EOTF::ST2084 ? 16 : 18) << Label(config);
      EXPECT_EQ(cicp->MatrixCoefficients, 0) << Label(config);
      EXPECT_EQ(cicp->VideoFullRangeFlag, 1) << Label(config);
      EXPECT_GE(cmsGetEncodedICCversion(profile.get()), 0x04400000u) << Label(config);
    }
  }
}

TEST(ExportIccProfileResolverTests, ExportWithNoProfileForItsPairFails) {
  // An HDR profile needs the cicp code of its primaries; the export space P3-D60 has none. The
  // resolver throws, so the writer does not write an untagged file.
  const ExportColorProfileConfig config{ColorSpace::P3_D60, EOTF::ST2084, 1000.0f};
  try {
    static_cast<void>(ExportIccProfileResolver::ResolveIccProfileBytes(config));
    FAIL() << "a pair with no profile resolved";
  } catch (const std::runtime_error& failure) {
    EXPECT_EQ(std::string(failure.what()),
              "No ICC profile for p3_d60 / st2084: the encoding space has no cicp colour "
              "primaries code");
  }
}

}  // namespace
}  // namespace alcedo
