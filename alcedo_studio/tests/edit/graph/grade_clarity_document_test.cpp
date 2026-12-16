//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// Grade Clarity in the document (#1493, plan node_detail_and_inspection_plan.md phase 4): the type
// of each Color Grade, the JSON of a document written before it, the Clarity fields that the
// DRT/Post finish shares, and the Detail order of the Grade.

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <utility>

#include "edit/graph/adjustment_ownership.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_commands.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/clarity_model.hpp"
#include "json.hpp"

namespace alcedo {
namespace {

auto GradeClarityOf(ColorGradeNodeModel& grade) -> GradeClarityModel* {
  return dynamic_cast<GradeClarityModel*>(grade.FindAdjustmentByType(type_ids::GradeClarity()));
}

auto GradeClarityOf(const ColorGradeNodeModel& grade) -> const GradeClarityModel* {
  return dynamic_cast<const GradeClarityModel*>(
      grade.FindAdjustmentByType(type_ids::GradeClarity()));
}

auto CountType(const nlohmann::json& grade_json, const OperatorTypeId& type) -> int {
  int count = 0;
  for (const auto& item : grade_json.at("adjustments")) {
    if (item.at("type").get<std::string>() == type.Text()) {
      ++count;
    }
  }
  return count;
}

}  // namespace

TEST(GpuDagModelGraph, EveryNewColorGradeHasANeutralGradeClarityWithItsDeterministicId) {
  auto document = CreateDefaultPipelineDocument();
  ASSERT_TRUE(AddCleanColorGrade(document, NodeId{"drt"}, NodeId{"grade.b"}).empty());
  const auto* primary = std::as_const(document).PrimaryGrade();
  const auto* added =
      dynamic_cast<const ColorGradeNodeModel*>(document.Graph().FindNode(NodeId{"grade.b"}));
  ASSERT_NE(primary, nullptr);
  ASSERT_NE(added, nullptr);
  for (const auto* grade : {primary, added}) {
    const auto* clarity = GradeClarityOf(*grade);
    ASSERT_NE(clarity, nullptr) << grade->Id().Value();
    EXPECT_TRUE(clarity->IsDefault());
    const auto* id = grade->FindAdjustmentIdByType(type_ids::GradeClarity());
    ASSERT_NE(id, nullptr);
    EXPECT_EQ(*id, MakeAdjustmentInstanceId(grade->Id(), type_ids::GradeClarity()));
  }
  EXPECT_EQ(OwnerOfAdjustment(type_ids::GradeClarity()), AdjustmentParameterOwner::ColorGrade);
  EXPECT_EQ(
      std::string{MakeAdjustmentInstanceId(NodeId{"grade.b"}, type_ids::GradeClarity()).Value()},
      "grade.b.grade_clarity");
  // The DRT/Post finish keeps its own Clarity.
  EXPECT_NE(document.Drt()->FindAdjustmentByType(type_ids::Clarity()), nullptr);
  EXPECT_EQ(primary->FindAdjustmentByType(type_ids::Clarity()), nullptr);
}

TEST(GpuDagModelGraph, NeutralGradeClarityLeavesTheGradeJsonAsWrittenBeforeIt) {
  auto       document = CreateDefaultPipelineDocument();
  const auto json     = document.PrimaryGrade()->ToJson();
  EXPECT_EQ(CountType(json, type_ids::GradeClarity()), 0);
  EXPECT_EQ(json.at("adjustments").size(),
            kColorGradeAdjustmentTypeCount - ColorGradeSuppliedAdjustmentTypes().size());

  const auto restored = ColorGradeNodeModel::FromJson(json);
  ASSERT_NE(GradeClarityOf(*restored), nullptr);
  EXPECT_TRUE(GradeClarityOf(*restored)->IsDefault());
  EXPECT_EQ(restored->AdjustmentCount(), kColorGradeAdjustmentTypeCount);
  EXPECT_EQ(restored->ToJson().dump(), json.dump());
  const auto document_json = document.ToJson().dump();
  EXPECT_EQ(PipelineDocument::FromJson(document.ToJson()).ToJson().dump(), document_json);
}

TEST(GpuDagModelGraph, EditedGradeClarityRoundTripsItsSignedAmountAndFields) {
  auto  document = CreateDefaultPipelineDocument();
  auto* clarity  = GradeClarityOf(*document.PrimaryGrade());
  ASSERT_NE(clarity, nullptr);
  clarity->ApplyUpdate(ClarityUpdate{-45.0f, 40.0f, 30.0f, 90.0f});

  const auto json = document.PrimaryGrade()->ToJson();
  EXPECT_EQ(CountType(json, type_ids::GradeClarity()), 1);
  const auto  restored = ColorGradeNodeModel::FromJson(json);
  const auto* loaded   = GradeClarityOf(*restored);
  ASSERT_NE(loaded, nullptr);
  EXPECT_FLOAT_EQ(loaded->Value(), -45.0f);
  EXPECT_FLOAT_EQ(loaded->Scale(), 40.0f);
  EXPECT_FLOAT_EQ(loaded->MidtoneEmphasis(), 30.0f);
  EXPECT_FLOAT_EQ(loaded->EdgeProtection(), 90.0f);
  EXPECT_EQ(restored->ToJson().dump(), json.dump());

  clarity->ApplyUpdate(ClarityUpdate{0.0f, kClarityDefaultScale, kClarityDefaultMidtoneEmphasis,
                                     kClarityDefaultEdgeProtection});
  EXPECT_EQ(CountType(document.PrimaryGrade()->ToJson(), type_ids::GradeClarity()), 0);
}

TEST(GpuDagModelGraph, ColorGradeJsonWithTwoGradeClarityAdjustmentsIsRejected) {
  auto  document = CreateDefaultPipelineDocument();
  auto* clarity  = GradeClarityOf(*document.PrimaryGrade());
  ASSERT_NE(clarity, nullptr);
  clarity->SetValue(10.0f);
  auto json = document.PrimaryGrade()->ToJson();
  auto copy = json.at("adjustments").back();
  ASSERT_EQ(copy.at("type").get<std::string>(), type_ids::GradeClarity().Text());
  copy["id"] = "grade.primary.second_clarity";
  json["adjustments"].push_back(copy);
  EXPECT_THROW((void)ColorGradeNodeModel::FromJson(json), std::runtime_error);

  auto collision                    = CreateDefaultPipelineDocument().PrimaryGrade()->ToJson();
  collision["adjustments"][1]["id"] = "grade.primary.grade_clarity";
  EXPECT_THROW((void)ColorGradeNodeModel::FromJson(collision), std::runtime_error);
}

TEST(GpuDagModelGraph, ClarityJsonWrittenBeforeTheNewFieldsKeepsItsBytes) {
  const nlohmann::json legacy{{"clarity", 35.0f}};
  ClarityModel         post;
  post.LoadJson(legacy);
  EXPECT_FLOAT_EQ(post.Value(), 35.0f);
  EXPECT_FLOAT_EQ(post.Scale(), kClarityDefaultScale);
  EXPECT_FLOAT_EQ(post.MidtoneEmphasis(), kClarityDefaultMidtoneEmphasis);
  EXPECT_FLOAT_EQ(post.EdgeProtection(), kClarityDefaultEdgeProtection);
  EXPECT_EQ(post.ToJson().dump(), legacy.dump());

  post.SetScale(60.0f);
  EXPECT_FLOAT_EQ(post.ToJson().at("band_scale").get<float>(), 60.0f);
  EXPECT_FALSE(post.ToJson().contains("scale"));
  EXPECT_FALSE(post.ToJson().contains("edge_limit"));

  GradeClarityModel grade;
  grade.ApplyUpdate(ClarityUpdate{-250.0f, -5.0f, 140.0f, -5.0f});
  EXPECT_FLOAT_EQ(grade.Value(), -100.0f);
  EXPECT_FLOAT_EQ(grade.Scale(), kClarityMinScale);
  EXPECT_FLOAT_EQ(grade.MidtoneEmphasis(), 100.0f);
  EXPECT_FLOAT_EQ(grade.EdgeProtection(), 0.0f);
  grade.SetScale(500.0f);
  EXPECT_FLOAT_EQ(grade.Scale(), kClarityMaxScale);
  EXPECT_EQ(ReadClarityPayload(grade)->amount, -100.0f);
  EXPECT_TRUE(ReadClarityPayload(post).has_value());
}

TEST(GpuDagModelGraph, GradeClarityRunsFirstInTheDetailGroupBeforeGradeSharpen) {
  const auto order = ColorGradeCompileOrder();
  EXPECT_EQ(order[0], type_ids::GradeClarity());
  EXPECT_EQ(order[1], type_ids::GradeSharpen());
  EXPECT_EQ(ColorGradeCompileGroupOf(type_ids::GradeClarity()), ColorGradeCompileGroup::Detail);
  EXPECT_EQ(ColorGradeCompileGroupOf(type_ids::GradeSharpen()), ColorGradeCompileGroup::Detail);
  EXPECT_EQ(ColorGradeCompileGroupOf(type_ids::Cat02WhiteBalance()),
            ColorGradeCompileGroup::BasicTone);
}

// #1530: a Clarity record of v0.3.8-hotfix (`scale` in pixels, `edge_protection` of the local
// Laplacian remap) loads with those values at their defaults and the others as written. The record
// stays as written until a value changes, so the root id of a saved project stays the same.
TEST(GpuDagModelGraph, ClarityRecordOfTheHotfixReadsItsScaleAndEdgeProtectionAsDefaults) {
  const nlohmann::json legacy{{"clarity", 35.0f},
                              {"edge_protection", 75.0f},
                              {"midtone_emphasis", 40.0f},
                              {"scale", 15.0f}};
  EXPECT_TRUE(IsLegacyClarityJson(legacy));
  EXPECT_FALSE(IsLegacyClarityJson(nlohmann::json{{"clarity", 35.0f}, {"band_scale", 60.0f}}));
  GradeClarityModel grade;
  grade.LoadJson(legacy);
  EXPECT_FLOAT_EQ(grade.Value(), 35.0f);
  EXPECT_FLOAT_EQ(grade.Scale(), kClarityDefaultScale);
  EXPECT_FLOAT_EQ(grade.MidtoneEmphasis(), 40.0f);
  EXPECT_FLOAT_EQ(grade.EdgeProtection(), kClarityDefaultEdgeProtection);
  EXPECT_EQ(grade.ToJson().dump(), legacy.dump());
  EXPECT_FALSE(grade.IsDefault());

  // A write of the same values keeps the record; a changed value writes the new form.
  grade.SetMidtoneEmphasis(40.0f);
  EXPECT_EQ(grade.ToJson().dump(), legacy.dump());
  grade.SetValue(20.0f);
  EXPECT_EQ(grade.ToJson().dump(),
            (nlohmann::json{{"clarity", 20.0f}, {"midtone_emphasis", 40.0f}}).dump());

  // A record of the hotfix that differs only in its legacy values: default values, but it is kept
  // on save. In a Color Grade, the grade JSON keeps its bytes.
  auto  document = CreateDefaultPipelineDocument();
  auto* clarity  = GradeClarityOf(*document.PrimaryGrade());
  ASSERT_NE(clarity, nullptr);
  clarity->SetValue(10.0f);
  auto  json   = document.PrimaryGrade()->ToJson();
  auto& params = json.at("adjustments").back().at("params");
  ASSERT_TRUE(params.contains("clarity"));
  params               = nlohmann::json{{"clarity", 0.0f}, {"scale", 24.0f}};
  const auto  restored = ColorGradeNodeModel::FromJson(json);
  const auto* loaded   = GradeClarityOf(*restored);
  ASSERT_NE(loaded, nullptr);
  EXPECT_FLOAT_EQ(loaded->Value(), 0.0f);
  EXPECT_FLOAT_EQ(loaded->Scale(), kClarityDefaultScale);
  EXPECT_FALSE(loaded->IsDefault());
  EXPECT_EQ(restored->ToJson().dump(), json.dump());

  // The values of a record compare without its legacy keys.
  EXPECT_EQ(ClarityValuesJson(ClarityValuesFromJson(legacy)),
            ClarityValuesJson(ClarityValuesFromJson(
                nlohmann::json{{"clarity", 35.0f}, {"midtone_emphasis", 40.0f}})));
}

}  // namespace alcedo
