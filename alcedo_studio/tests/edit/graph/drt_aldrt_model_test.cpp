//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The ALDRT values of the DRT node (aldrt_display_transform_plan.md, section 2.2, phase AL1). The
// object `aldrt` holds each value that differs from its stored default, so a document made before
// the field keeps its bytes, and a new default of a value does not change a stored document.

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "json.hpp"

namespace alcedo {
namespace {

/// A value inside the range of @p spec that differs from its default.
auto OtherValue(const AldrtFieldSpec& spec) -> float {
  return spec.default_value == spec.maximum ? spec.minimum : spec.maximum;
}

TEST(DrtAldrtModel, NewDrtWritesOnlyTheValuesThatDifferFromTheStoredDefaults) {
  const auto document = CreateDefaultPipelineDocument();
  EXPECT_EQ(document.Drt()->Params().Aldrt(), AldrtParams{});
  // The roll-off of a new DRT (1.28) is not its stored default (1.90).
  EXPECT_EQ(document.Drt()->Params().ToJson().at("aldrt"), (nlohmann::json{{"rolloff", 1.28f}}));
  EXPECT_FALSE(document.Drt()->Params().OutputTransformJson().contains("aldrt"));
  EXPECT_TRUE(document.Drt()->Params().IsDefault());
  const auto restored = PipelineDocument::FromJson(document.ToJson());
  EXPECT_EQ(restored.Drt()->Params().Aldrt(), AldrtParams{});
  EXPECT_EQ(restored.ToJson().dump(), document.ToJson().dump());
  // The defaults of section 2.2 of the plan.
  const AldrtParams defaults;
  EXPECT_EQ(defaults.contrast, 1.20f);
  EXPECT_EQ(defaults.mid_grey_out, 0.100f);
  EXPECT_EQ(defaults.purity, 1.28f);
  EXPECT_EQ(defaults.rolloff, 1.28f);
  EXPECT_EQ(defaults.coupling, 1.00f);
  EXPECT_EQ(defaults.hue_flow, 0.80f);
  EXPECT_EQ(defaults.hue_flow_gamut, 0.70f);
  for (const auto& spec : kAldrtFieldSpecs) {
    EXPECT_EQ(AldrtFieldValue(defaults, spec.field), spec.default_value) << spec.key;
    EXPECT_EQ(&AldrtFieldSpecOf(spec.field), &spec) << spec.key;
  }
}

// The stored defaults are part of the stored format and do not change: a document stored with a
// value at its default of then has no key, and its history starts an edit of the value there.
TEST(DrtAldrtModel, MissingKeyReadsAsTheStoredDefault) {
  const auto stored = AldrtStoredDefaults();
  EXPECT_EQ(stored.contrast, 1.20f);
  EXPECT_EQ(stored.mid_grey_out, 0.100f);
  EXPECT_EQ(stored.purity, 1.28f);
  EXPECT_EQ(stored.rolloff, 1.90f);
  EXPECT_EQ(stored.coupling, 1.00f);
  EXPECT_EQ(stored.hue_flow, 0.80f);
  EXPECT_EQ(stored.hue_flow_gamut, 0.70f);

  DrtParamsModel model;
  auto           json = model.ToJson();
  json.erase("aldrt");
  model.LoadJson(json);
  EXPECT_EQ(model.Aldrt(), stored);
  EXPECT_FALSE(model.IsDefault());
  EXPECT_EQ(model.ToJson().dump(), json.dump());
}

TEST(DrtAldrtModel, EachAldrtValueWriteChangesOneJsonKeyAndReturnsToTheDefaultBytes) {
  for (const auto& spec : kAldrtFieldSpecs) {
    SCOPED_TRACE(std::string{spec.key});
    auto       document      = CreateDefaultPipelineDocument();
    auto&      params        = document.Drt()->Params();
    const auto default_bytes = document.ToJson().dump();
    const auto before        = params.Revision();
    params.ApplyAldrtValue(spec.field, OtherValue(spec));
    EXPECT_NE(params.Revision(), before);
    EXPECT_FALSE(params.IsDefault());
    const auto json = params.ToJson();
    ASSERT_TRUE(json.contains("aldrt"));
    // The other key is the roll-off of a new DRT.
    ASSERT_EQ(json.at("aldrt").size(), spec.field == AldrtField::Rolloff ? 1U : 2U);
    EXPECT_FLOAT_EQ(json.at("aldrt").at(std::string{spec.key}).get<float>(), OtherValue(spec));
    // The output transform field `odt` does not hold the ALDRT values.
    EXPECT_FALSE(params.OutputTransformJson().contains("aldrt"));

    const auto restored = PipelineDocument::FromJson(document.ToJson());
    EXPECT_EQ(restored.Drt()->Params().Aldrt(), params.Aldrt());
    EXPECT_EQ(restored.ToJson().dump(), document.ToJson().dump());

    params.ApplyAldrtValue(spec.field, spec.default_value);
    EXPECT_EQ(document.ToJson().dump(), default_bytes);
  }
}

TEST(DrtAldrtModel, AnEqualAldrtValueChangesNothing) {
  DrtParamsModel params;
  const auto     before = params.Revision();
  params.ApplyAldrtValue(AldrtField::Purity, 1.28f);
  EXPECT_EQ(params.Revision(), before);
  params.ApplyAldrtValue(AldrtField::Purity, 1.4f);
  const auto after = params.Revision();
  EXPECT_NE(after, before);
  params.ApplyAldrtValue(AldrtField::Purity, 1.4f);
  EXPECT_EQ(params.Revision(), after);
}

TEST(DrtAldrtModel, AldrtDocumentLoadsAndWritesTheSameBytes) {
  DrtParamsModel source;
  auto           json    = source.ToJson();
  json["method"]         = "aldrt";
  json["encoding_space"] = "rec2020";
  json["encoding_eotf"]  = "st2084";
  json["aldrt"]          = {{"contrast", 1.35f}, {"hue_flow_gamut", 0.0f}};
  DrtParamsModel model;
  model.LoadJson(json);
  EXPECT_EQ(model.Method(), DrtMethod::Aldrt);
  EXPECT_EQ(model.Aldrt().contrast, 1.35f);
  EXPECT_EQ(model.Aldrt().hue_flow_gamut, 0.0f);
  EXPECT_EQ(model.Aldrt().purity, 1.28f);
  EXPECT_EQ(model.ToJson().dump(), json.dump());
  EXPECT_EQ(model.OutputTransformJson().at("method"), "aldrt");
}

TEST(DrtAldrtModel, AldrtRangeEndsRoundTripThroughJson) {
  for (const auto& spec : kAldrtFieldSpecs) {
    for (const float value : {spec.minimum, spec.maximum}) {
      SCOPED_TRACE(std::string{spec.key} + " " + std::to_string(value));
      DrtParamsModel model;
      model.ApplyAldrtValue(spec.field, value);
      DrtParamsModel restored;
      restored.LoadJson(nlohmann::json::parse(model.ToJson().dump()));
      EXPECT_EQ(AldrtFieldValue(restored.Aldrt(), spec.field), value);
    }
  }
}

TEST(DrtAldrtModel, AldrtValueOutsideItsRangeIsRejected) {
  DrtParamsModel model;
  model.ApplyAldrtValue(AldrtField::Rolloff, 2.5f);
  const auto before          = model.ToJson().dump();
  const auto before_revision = model.Revision();

  auto json = model.ToJson();
  json["method"]               = "aces_2_0";
  json["aldrt"]["contrast"]    = 5.0;
  try {
    model.LoadJson(json);
    FAIL() << "a contrast of 5 was accepted";
  } catch (const std::runtime_error& error) {
    EXPECT_EQ(std::string{error.what()},
              "DRT params: aldrt.contrast is 5, outside [0.8, 1.8]");
  }
  // The model has no partial state: the method and the roll-off stay.
  EXPECT_EQ(model.ToJson().dump(), before);
  EXPECT_EQ(model.Revision(), before_revision);

  const auto rejects = [&model](const nlohmann::json& aldrt) {
    auto document     = model.ToJson();
    document["aldrt"] = aldrt;
    EXPECT_THROW(model.LoadJson(document), std::runtime_error) << aldrt.dump();
  };
  rejects({{"mid_grey_out", 0.0599}});
  rejects({{"purity", 2.01}});
  rejects({{"coupling", 0.79}});
  rejects({{"hue_flow", "0.8"}});
  rejects({{"tonescale", 1.0}});  // not a key of the object
  rejects(nlohmann::json::array({1.2}));
  EXPECT_EQ(model.ToJson().dump(), before);

  for (const float value : {9.0f, -0.5f, std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::infinity()}) {
    EXPECT_THROW(model.ApplyAldrtValue(AldrtField::Purity, value), std::invalid_argument) << value;
  }
  try {
    model.ApplyAldrtValue(AldrtField::HueFlow, 2.5f);
    FAIL() << "a hue flow of 2.5 was accepted";
  } catch (const std::invalid_argument& error) {
    EXPECT_EQ(std::string{error.what()}, "aldrt.hue_flow is 2.5, outside [0, 2]");
  }
  EXPECT_THROW(model.ApplyAldrtValue(static_cast<AldrtField>(7), 1.0f), std::invalid_argument);
  EXPECT_EQ(model.ToJson().dump(), before);
  EXPECT_EQ(model.Revision(), before_revision);
}

TEST(DrtAldrtModel, MethodAldrtKeepsTheOtherFieldsOfTheDocument) {
  // A method write does not change the ALDRT values, and an ALDRT write does not change the
  // method or the encoding.
  DrtParamsModel model;
  model.ApplyAldrtValue(AldrtField::MidGrey, 0.12f);
  DrtParameterUpdate update;
  update.method        = DrtMethod::Aldrt;
  update.encoding_eotf = DrtEotf::SrgbPiecewise;
  model.ApplyUpdate(update);
  EXPECT_EQ(model.Aldrt().mid_grey_out, 0.12f);
  model.ApplyAldrtValue(AldrtField::Contrast, 1.5f);
  EXPECT_EQ(model.Method(), DrtMethod::Aldrt);
  EXPECT_EQ(model.EncodingEotf(), DrtEotf::SrgbPiecewise);
  EXPECT_EQ(model.Aldrt().mid_grey_out, 0.12f);
}

}  // namespace
}  // namespace alcedo
