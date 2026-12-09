//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The named HSL bands (EY4, #1460): the layout of a new HLS, the panel bands of a stored HLS, the
// stored bytes of an older HLS, the kernel hue and the band shares of both band formulas (#1465),
// and the display colors of the panel (the mapping between the kernel hue on ACEScc AP1 and the
// Rec.709 display hue).

#include "edit/operators/models/hls_model.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "edit/operators/models/hls_band_display.hpp"

namespace alcedo {
namespace {

/// Stored HLS JSON of the versions before EY4: the eight bands 45 degrees apart.
auto StoredUniformJson() -> nlohmann::json {
  return nlohmann::json::parse(R"({
    "hue_bins": [0.0, 45.0, 90.0, 135.0, 180.0, 225.0, 270.0, 315.0],
    "hls_adj_table": [[0.0, 0.0, 0.0], [0.0, 0.0, 0.0], [0.0, 0.0, 0.0], [0.0, 0.0, 0.0],
                      [0.0, 0.0, 0.0], [0.0, 0.0, 0.0], [0.0, 0.0, 0.0], [0.0, 0.0, 0.0]],
    "h_range_table": [45.0, 45.0, 45.0, 45.0, 45.0, 45.0, 45.0, 45.0],
    "target_hls": [0.0, 0.5, 0.5],
    "hls_adj": [0.0, 0.0, 0.0],
    "h_range": 45.0,
    "l_range": 1.0,
    "s_range": 1.0
  })");
}

auto Chroma(const HlsRgb& c) -> float {
  return std::max({c[0], c[1], c[2]}) - std::min({c[0], c[1], c[2]});
}

auto MaxDifference(const HlsRgb& a, const HlsRgb& b) -> float {
  return std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])});
}

auto HueDistance(float a, float b) -> float {
  const float d = std::abs(std::fmod(a - b + 720.0f, 360.0f));
  return std::min(d, 360.0f - d);
}

TEST(HlsModelTest, NewHlsHasNamedCentersAndWidths) {
  const HlsModel model;
  EXPECT_EQ(model.HueBins(), kHlsNamedBandHues);
  EXPECT_EQ(model.HueRangeTable(), kHlsNamedBandWidths);
  EXPECT_TRUE(model.IsDefault());
  const auto bands = model.PanelBands();
  EXPECT_EQ(bands.layout, HlsBandLayout::Named);
  EXPECT_EQ(bands.centers, kHlsNamedBandHues);
  EXPECT_EQ(bands.widths, kHlsNamedBandWidths);
  // The default target and width are the values of the panel write of the first band.
  EXPECT_FLOAT_EQ(model.TargetHls().h, kHlsNamedBandHues[0]);
  EXPECT_FLOAT_EQ(model.HueRange(), kHlsNamedBandWidths[0]);
  EXPECT_EQ(model.BandFormula(), HlsBandFormula::Reach);
  EXPECT_EQ(bands.formula, HlsBandFormula::Reach);
  EXPECT_EQ(model.ToJson().at("band_formula"), 2);
}

TEST(HlsModelTest, NamedBandWidthIsTheLargerDistanceToANeighbor) {
  for (std::size_t i = 0; i < kHlsNamedBandHues.size(); ++i) {
    const float previous = kHlsNamedBandHues[(i + kHlsNamedBandHues.size() - 1) % 8];
    const float next     = kHlsNamedBandHues[(i + 1) % 8];
    const float expected = std::max(HueDistance(kHlsNamedBandHues[i], previous),
                                    HueDistance(kHlsNamedBandHues[i], next));
    EXPECT_FLOAT_EQ(kHlsNamedBandWidths[i], expected) << "band " << i;
  }
}

TEST(HlsModelTest, StoredJsonWithoutFormulaLoadsTheWeightedMeanAndKeepsItsBytes) {
  const auto json = StoredUniformJson();
  HlsModel   model;
  model.LoadJson(json);
  EXPECT_EQ(model.BandFormula(), HlsBandFormula::WeightedMean);
  EXPECT_FALSE(model.ToJson().contains("band_formula"));
  auto with_reach            = json;
  with_reach["band_formula"] = 2;
  model.LoadJson(with_reach);
  EXPECT_EQ(model.BandFormula(), HlsBandFormula::Reach);
  EXPECT_EQ(model.ToJson().dump(), with_reach.dump());
  model.LoadJson(json);
  EXPECT_EQ(model.BandFormula(), HlsBandFormula::WeightedMean);
}

TEST(HlsModelTest, StoredUniformHlsWithAdjustmentKeepsBytesAndUniformPanelBands) {
  auto json                = StoredUniformJson();
  json["hls_adj_table"][1] = {4.0, 0.0, -0.03125};
  json["target_hls"][0]    = 45.0;
  HlsModel model;
  model.LoadJson(json);
  EXPECT_EQ(model.ToJson().dump(), json.dump());
  const auto bands = model.PanelBands();
  EXPECT_EQ(bands.layout, HlsBandLayout::Uniform);
  EXPECT_EQ(bands.centers, kHlsUniformBandHues);
  EXPECT_EQ(bands.widths, kHlsUniformBandWidths);
  EXPECT_EQ(bands.formula, HlsBandFormula::WeightedMean);
}

TEST(HlsModelTest, UnchangedUniformHlsKeepsBytesAndShowsNamedPanelBands) {
  const auto json = StoredUniformJson();
  HlsModel   model;
  model.LoadJson(json);
  EXPECT_EQ(model.ToJson().dump(), json.dump());
  const auto bands = model.PanelBands();
  EXPECT_EQ(bands.layout, HlsBandLayout::Named);
  EXPECT_EQ(bands.centers, kHlsNamedBandHues);
  EXPECT_EQ(bands.widths, kHlsNamedBandWidths);
  // The first panel write stores the formula of #1465 with the named bands.
  EXPECT_EQ(bands.formula, HlsBandFormula::Reach);
}

TEST(HlsModelTest, UniformHlsWithChangedWidthShowsUniformPanelBands) {
  auto json                = StoredUniformJson();
  json["h_range_table"][3] = 60.0;
  HlsModel model;
  model.LoadJson(json);
  EXPECT_EQ(model.ToJson().dump(), json.dump());
  const auto bands = model.PanelBands();
  EXPECT_EQ(bands.layout, HlsBandLayout::Uniform);
  EXPECT_EQ(bands.centers, kHlsUniformBandHues);
  EXPECT_FLOAT_EQ(bands.widths[3], 60.0f);
}

TEST(HlsModelTest, NamedHlsKeepsItsStoredWidths) {
  HlsModel  model;
  HlsUpdate update;
  auto      widths     = kHlsNamedBandWidths;
  widths[1]            = 33.0f;
  update.h_range_table = widths;
  model.ApplyUpdate(update);
  const auto bands = model.PanelBands();
  EXPECT_EQ(bands.layout, HlsBandLayout::Named);
  EXPECT_EQ(bands.widths, widths);
}

TEST(HlsModelTest, HueDegreesFollowsTheHexconeSectorsAndTheWrap) {
  // One color in each 60 degree sector of the hexcone, and a value below 0 that wraps.
  struct Case {
    float r, g, b, hue;
  };
  const std::array<Case, 7> cases = {{{0.6f, 0.3f, 0.3f, 0.0f},
                                      {0.6f, 0.45f, 0.3f, 30.0f},
                                      {0.3f, 0.6f, 0.45f, 150.0f},
                                      {0.3f, 0.45f, 0.6f, 210.0f},
                                      {0.45f, 0.3f, 0.6f, 270.0f},
                                      {0.6f, 0.3f, 0.45f, 330.0f},
                                      {0.6f, 0.3f, 0.33f, 354.0f}}};
  for (const auto& c : cases) {
    const auto hue = HlsHueDegrees(c.r, c.g, c.b);
    ASSERT_TRUE(hue.has_value());
    EXPECT_NEAR(*hue, c.hue, 1.0e-3f) << c.r << " " << c.g << " " << c.b;
  }
}

TEST(HlsModelTest, AchromaticColorHasNoHue) {
  EXPECT_FALSE(HlsHueDegrees(0.4f, 0.4f, 0.4f).has_value());
  EXPECT_FALSE(HlsHueDegrees(0.4f, 0.4f + 5.0e-7f, 0.4f).has_value());
}

TEST(HlsModelTest, DominantBandUsesWidthsNotOnlyDistance) {
  // Hue 50 is nearer to the center 40 (Orange) than to 61 (Yellow). With the weighted mean and a
  // Yellow width of 45 against an Orange width of 21, Yellow has the larger share.
  HlsBandValues widths = {30.0f, 21.0f, 21.0f, 34.0f, 45.0f, 22.0f, 22.0f, 22.0f};
  EXPECT_EQ(HlsDominantBandIndex(50.0f, kHlsNamedBandHues, widths, HlsBandFormula::WeightedMean),
            1);
  widths[2] = 45.0f;
  EXPECT_EQ(HlsDominantBandIndex(50.0f, kHlsNamedBandHues, widths, HlsBandFormula::WeightedMean),
            2);
  // Reach: an Orange that reaches 5 degrees leaves hue 50 to Yellow.
  widths = kHlsNamedBandWidths;
  EXPECT_EQ(HlsDominantBandIndex(50.0f, kHlsNamedBandHues, widths, HlsBandFormula::Reach), 1);
  widths[1] = 5.0f;
  EXPECT_EQ(HlsDominantBandIndex(50.0f, kHlsNamedBandHues, widths, HlsBandFormula::Reach), 2);
}

TEST(HlsModelTest, DominantBandOfAHueThatNoBandReachesIsTheNearestCenter) {
  HlsBandValues widths;
  widths.fill(1.0f);
  EXPECT_EQ(HlsDominantBandIndex(140.0f, kHlsNamedBandHues, widths, HlsBandFormula::Reach), 4);
  EXPECT_EQ(HlsDominantBandIndex(130.0f, kHlsNamedBandHues, widths, HlsBandFormula::Reach), 3);
}

TEST(HlsModelTest, WeightedMeanAppliesAboutHalfOfABandAtItsCenter) {
  // The formula of a stored HLS (#1465): the share of Orange at its own center, with the widths of
  // EY4, is near 0.46. The weighted mean stays for the HLS that older versions stored.
  const HlsBandValues widths = {30.0f, 21.0f, 21.0f, 34.0f, 45.0f, 22.0f, 22.0f, 22.0f};
  const auto          shares =
      HlsBandShares(kHlsNamedBandHues[1], kHlsNamedBandHues, widths, HlsBandFormula::WeightedMean);
  EXPECT_NEAR(shares[1], 0.46f, 0.01f);
}

TEST(HlsModelTest, ReachBandHasTheFullShareAtItsCenterAndNoneAtTheNeighborCenters) {
  // #1465: with the default widths each band applies its full value at its center.
  for (std::size_t band = 0; band < kHlsNamedBandHues.size(); ++band) {
    const auto shares = HlsBandShares(kHlsNamedBandHues[band], kHlsNamedBandHues,
                                      kHlsNamedBandWidths, HlsBandFormula::Reach);
    for (std::size_t i = 0; i < shares.size(); ++i) {
      EXPECT_FLOAT_EQ(shares[i], i == band ? 1.0f : 0.0f) << "center " << band << ", band " << i;
    }
  }
}

TEST(HlsModelTest, ReachSharesOfTheDefaultBandsSumToOneAtEveryHue) {
  // The same edit on every band changes every hue by that edit.
  for (int tenth = 0; tenth < 3600; ++tenth) {
    const float hue    = static_cast<float>(tenth) * 0.1f;
    const auto  shares = HlsBandShares(hue, kHlsNamedBandHues, kHlsNamedBandWidths,
                                       HlsBandFormula::Reach);
    float       sum    = 0.0f;
    for (const float share : shares) {
      sum += share;
    }
    EXPECT_NEAR(sum, 1.0f, 1.0e-5f) << "hue " << hue;
  }
}

TEST(HlsModelTest, ReachStopsAtTheCenterOfTheNeighborBand) {
  auto widths = kHlsNamedBandWidths;
  widths[1]   = 180.0f;
  const auto reach = HlsBandReaches(kHlsNamedBandHues, widths);
  EXPECT_FLOAT_EQ(reach.lower[1], 30.0f);
  EXPECT_FLOAT_EQ(reach.upper[1], 21.0f);
  // A wide Orange still leaves the Yellow center to Yellow.
  const auto shares =
      HlsBandShares(kHlsNamedBandHues[2], kHlsNamedBandHues, widths, HlsBandFormula::Reach);
  EXPECT_FLOAT_EQ(shares[1], 0.0f);
  EXPECT_FLOAT_EQ(shares[2], 1.0f);
  // A narrow Orange fades out before its neighbors: at hue 50 only its own weight is left.
  widths[1] = 10.0f;
  EXPECT_FLOAT_EQ(HlsBandShares(50.0f, kHlsNamedBandHues, widths, HlsBandFormula::Reach)[1], 0.0f);
  EXPECT_NEAR(HlsBandShares(45.0f, kHlsNamedBandHues, widths, HlsBandFormula::Reach)[1], 0.5f,
              1.0e-5f);
}

TEST(HlsModelTest, DominantBandOfUniformLayoutEqualsNearestCenter) {
  for (int hue = 0; hue < 360; hue += 7) {
    int   nearest  = 0;
    float distance = 360.0f;
    for (int i = 0; i < kHlsHueBinCount; ++i) {
      const float d = HueDistance(static_cast<float>(hue), kHlsUniformBandHues[i]);
      if (d < distance) {
        distance = d;
        nearest  = i;
      }
    }
    for (const auto formula : {HlsBandFormula::WeightedMean, HlsBandFormula::Reach}) {
      EXPECT_EQ(HlsDominantBandIndex(static_cast<float>(hue), kHlsUniformBandHues,
                                     kHlsUniformBandWidths, formula),
                nearest)
          << "hue " << hue;
    }
  }
}

TEST(HlsBandDisplayTest, DisplayHueOfKernelHueInvertsKernelHueOfDisplayHue) {
  for (int display = 0; display < 360; display += 5) {
    const float kernel = HlsKernelHueOfDisplayHue(static_cast<float>(display));
    EXPECT_LT(HueDistance(HlsDisplayHueOfKernelHue(kernel), static_cast<float>(display)), 0.05f)
        << "display hue " << display;
  }
}

TEST(HlsBandDisplayTest, KernelHueGrowsWithDisplayHue) {
  const float start    = HlsKernelHueOfDisplayHue(0.0f);
  float       previous = 0.0f;
  for (int display = 1; display < 360; ++display) {
    const float unwrapped =
        std::fmod(HlsKernelHueOfDisplayHue(static_cast<float>(display)) - start + 360.0f, 360.0f);
    EXPECT_GT(unwrapped, previous) << "display hue " << display;
    previous = unwrapped;
  }
}

TEST(HlsBandDisplayTest, NamedBandSwatchesShowTheirNamedDisplayHues) {
  // Red, Orange, Yellow, Green, Aqua, Blue, Purple, Magenta.
  constexpr std::array<float, 8> kNamedDisplayHues = {0, 30, 60, 120, 180, 240, 270, 300};
  for (std::size_t i = 0; i < kHlsNamedBandHues.size(); ++i) {
    const float display = HlsDisplayHueOfKernelHue(kHlsNamedBandHues[i]);
    EXPECT_LT(HueDistance(display, kNamedDisplayHues[i]), 8.0f) << "band " << i;
    // The swatch color has the display hue.
    EXPECT_LT(HueDistance(HlsHueOfDisplayColor(HlsDisplayColor(display)), display), 0.5f);
  }
}

TEST(HlsBandDisplayTest, OldBandAt45DegreesShowsOrange) {
  // The band of kernel hue 45 changes orange colors; its swatch is orange, not amber (#1460).
  EXPECT_LT(HueDistance(HlsDisplayHueOfKernelHue(45.0f), 35.0f), 5.0f);
}

TEST(HlsBandDisplayTest, HlsWithoutAdjustmentLeavesTheColor) {
  const HlsPayload payload;
  const auto       color = HlsDisplayHueToAcescc(30.0f);
  EXPECT_EQ(ApplyHlsToAcescc(color, payload), color);
}

TEST(HlsBandDisplayTest, OrangeChromaLowersOrangeAndLeavesBlue) {
  HlsPayload payload;
  payload.hls_adj_table[1].s = -0.1f;  // Orange, Chroma -100 in panel units.
  const auto orange          = HlsDisplayHueToAcescc(30.0f);
  const auto blue            = HlsDisplayHueToAcescc(240.0f);
  EXPECT_LT(Chroma(ApplyHlsToAcescc(orange, payload)), 0.9f * Chroma(orange));
  EXPECT_LT(MaxDifference(ApplyHlsToAcescc(blue, payload), blue), 1.0e-4f);
}

TEST(HlsBandDisplayTest, BandEditAtItsCenterEqualsTheSameEditOfEveryBand) {
  // #1465: Chroma -100 on Orange changes the color of the Orange center as Chroma -100 on every
  // band does.
  HlsPayload orange;
  orange.hls_adj_table[1].s = -0.1f;
  HlsPayload every;
  for (auto& row : every.hls_adj_table) {
    row.s = -0.1f;
  }
  const auto color = HlsDisplayHueToAcescc(HlsDisplayHueOfKernelHue(kHlsNamedBandHues[1]));
  EXPECT_LT(MaxDifference(ApplyHlsToAcescc(color, orange), ApplyHlsToAcescc(color, every)),
            1.0e-5f);
  EXPECT_LT(Chroma(ApplyHlsToAcescc(color, orange)), 0.7f * Chroma(color));
}

TEST(HlsBandDisplayTest, AcesccOfDisplayHueConvertsBackToTheDisplayColor) {
  for (int display = 0; display < 360; display += 15) {
    const auto shown = HlsAcesccToDisplay(HlsDisplayHueToAcescc(static_cast<float>(display)));
    EXPECT_LT(MaxDifference(shown, HlsDisplayColor(static_cast<float>(display))), 1.0e-3f)
        << "display hue " << display;
  }
}

}  // namespace
}  // namespace alcedo
