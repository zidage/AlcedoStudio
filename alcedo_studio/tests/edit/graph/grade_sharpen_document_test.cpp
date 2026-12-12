//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// Grade Sharpen in the document (#1492, plan node_detail_and_inspection_plan.md phase 1): the type
// of each Color Grade, the JSON of a document written before it, and the shared Sharpen fields.

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <utility>

#include "edit/graph/adjustment_ownership.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_commands.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/sharpen_model.hpp"
#include "json.hpp"

namespace alcedo {
namespace {

auto GradeSharpenOf(ColorGradeNodeModel& grade) -> GradeSharpenModel* {
  return dynamic_cast<GradeSharpenModel*>(grade.FindAdjustmentByType(type_ids::GradeSharpen()));
}

auto GradeSharpenOf(const ColorGradeNodeModel& grade) -> const GradeSharpenModel* {
  return dynamic_cast<const GradeSharpenModel*>(
      grade.FindAdjustmentByType(type_ids::GradeSharpen()));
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

TEST(GpuDagModelGraph, EveryNewColorGradeHasANeutralGradeSharpenWithItsDeterministicId) {
  auto document = CreateDefaultPipelineDocument();
  ASSERT_TRUE(AddCleanColorGrade(document, NodeId{"drt"}, NodeId{"grade.b"}).empty());
  const auto* primary = std::as_const(document).PrimaryGrade();
  const auto* added =
      dynamic_cast<const ColorGradeNodeModel*>(document.Graph().FindNode(NodeId{"grade.b"}));
  ASSERT_NE(primary, nullptr);
  ASSERT_NE(added, nullptr);
  for (const auto* grade : {primary, added}) {
    const auto* sharpen = GradeSharpenOf(*grade);
    ASSERT_NE(sharpen, nullptr) << grade->Id().Value();
    EXPECT_TRUE(sharpen->IsDefault());
    const auto* id = grade->FindAdjustmentIdByType(type_ids::GradeSharpen());
    ASSERT_NE(id, nullptr);
    EXPECT_EQ(*id, MakeAdjustmentInstanceId(grade->Id(), type_ids::GradeSharpen()));
    EXPECT_EQ(OwnerOfAdjustment(type_ids::GradeSharpen()), AdjustmentParameterOwner::ColorGrade);
  }
  EXPECT_EQ(
      std::string{MakeAdjustmentInstanceId(NodeId{"grade.b"}, type_ids::GradeSharpen()).Value()},
      "grade.b.grade_sharpen");
  // The DRT/Post finish keeps its own Sharpen; it applies once, whatever the number of Grades.
  EXPECT_NE(document.Drt()->FindAdjustmentByType(type_ids::Sharpen()), nullptr);
  EXPECT_EQ(primary->FindAdjustmentByType(type_ids::Sharpen()), nullptr);
}

TEST(GpuDagModelGraph, NeutralGradeSharpenLeavesTheGradeJsonAsWrittenBeforeIt) {
  auto       document = CreateDefaultPipelineDocument();
  const auto json     = document.PrimaryGrade()->ToJson();
  // The JSON has the 13 types of a Grade written before Grade Sharpen.
  EXPECT_EQ(CountType(json, type_ids::GradeSharpen()), 0);
  EXPECT_EQ(json.at("adjustments").size(),
            kColorGradeAdjustmentTypeCount - ColorGradeSuppliedAdjustmentTypes().size());

  const auto restored = ColorGradeNodeModel::FromJson(json);
  ASSERT_NE(GradeSharpenOf(*restored), nullptr);
  EXPECT_TRUE(GradeSharpenOf(*restored)->IsDefault());
  EXPECT_EQ(restored->AdjustmentCount(), kColorGradeAdjustmentTypeCount);
  EXPECT_EQ(restored->ToJson().dump(), json.dump());

  // The whole document, as the root id hashes it.
  const auto document_json = document.ToJson().dump();
  EXPECT_EQ(PipelineDocument::FromJson(document.ToJson()).ToJson().dump(), document_json);
}

TEST(GpuDagModelGraph, EditedGradeSharpenRoundTripsItsSignedAmountAndNewFields) {
  auto  document = CreateDefaultPipelineDocument();
  auto* sharpen  = GradeSharpenOf(*document.PrimaryGrade());
  ASSERT_NE(sharpen, nullptr);
  sharpen->SetAmount(-30.0f);
  sharpen->SetRadius(20.0f);
  sharpen->SetThreshold(0.05f);
  sharpen->SetDetail(70.0f);
  sharpen->SetEdgeMasking(40.0f);

  const auto json = document.PrimaryGrade()->ToJson();
  EXPECT_EQ(CountType(json, type_ids::GradeSharpen()), 1);
  const auto  restored = ColorGradeNodeModel::FromJson(json);
  const auto* loaded   = GradeSharpenOf(*restored);
  ASSERT_NE(loaded, nullptr);
  EXPECT_FLOAT_EQ(loaded->Amount(), -30.0f);
  EXPECT_FLOAT_EQ(loaded->Radius(), 20.0f);
  EXPECT_FLOAT_EQ(loaded->Threshold(), 0.05f);
  EXPECT_FLOAT_EQ(loaded->Detail(), 70.0f);
  EXPECT_FLOAT_EQ(loaded->EdgeMasking(), 40.0f);
  EXPECT_EQ(restored->ToJson().dump(), json.dump());

  // Back to neutral: the JSON leaves it out again.
  sharpen->ApplyUpdate(
      SharpenUpdate{0.0f, 3.0f, 0.0f, kSharpenDefaultDetail, kSharpenDefaultEdgeMasking});
  EXPECT_EQ(CountType(document.PrimaryGrade()->ToJson(), type_ids::GradeSharpen()), 0);
}

TEST(GpuDagModelGraph, ColorGradeJsonWithTwoGradeSharpenAdjustmentsIsRejected) {
  auto  document = CreateDefaultPipelineDocument();
  auto* sharpen  = GradeSharpenOf(*document.PrimaryGrade());
  ASSERT_NE(sharpen, nullptr);
  sharpen->SetAmount(10.0f);
  auto json = document.PrimaryGrade()->ToJson();
  auto copy = json.at("adjustments").back();
  ASSERT_EQ(copy.at("type").get<std::string>(), type_ids::GradeSharpen().Text());
  copy["id"] = "grade.primary.second_sharpen";
  json["adjustments"].push_back(copy);
  EXPECT_THROW((void)ColorGradeNodeModel::FromJson(json), std::runtime_error);
}

TEST(GpuDagModelGraph, ColorGradeJsonWhoseGradeSharpenIdHoldsAnotherTypeIsRejected) {
  auto json                    = CreateDefaultPipelineDocument().PrimaryGrade()->ToJson();
  json["adjustments"][1]["id"] = "grade.primary.grade_sharpen";
  EXPECT_THROW((void)ColorGradeNodeModel::FromJson(json), std::runtime_error);
}

TEST(GpuDagModelGraph, SharpenJsonWrittenBeforeDetailAndEdgeMaskingKeepsItsBytes) {
  const nlohmann::json legacy{{"amount", 25.0f}, {"radius", 1.5f}, {"threshold", 0.1f}};
  SharpenModel         post;
  post.LoadJson(legacy);
  EXPECT_FLOAT_EQ(post.Detail(), kSharpenDefaultDetail);
  EXPECT_FLOAT_EQ(post.EdgeMasking(), kSharpenDefaultEdgeMasking);
  EXPECT_EQ(post.ToJson().dump(), legacy.dump());

  post.SetDetail(80.0f);
  EXPECT_FLOAT_EQ(post.ToJson().at("detail").get<float>(), 80.0f);
  EXPECT_FALSE(post.ToJson().contains("edge_masking"));
}

TEST(GpuDagModelGraph, OnlyGradeSharpenTakesANegativeAmount) {
  SharpenModel      post;
  GradeSharpenModel grade;
  post.SetAmount(-40.0f);
  grade.SetAmount(-40.0f);
  EXPECT_FLOAT_EQ(post.Amount(), 0.0f);
  EXPECT_FLOAT_EQ(grade.Amount(), -40.0f);
  grade.SetAmount(-250.0f);
  EXPECT_FLOAT_EQ(grade.Amount(), -100.0f);
  grade.SetRadius(200.0f);
  EXPECT_FLOAT_EQ(grade.Radius(), 64.0f);
  grade.SetDetail(140.0f);
  grade.SetEdgeMasking(-5.0f);
  EXPECT_FLOAT_EQ(grade.Detail(), 100.0f);
  EXPECT_FLOAT_EQ(grade.EdgeMasking(), 0.0f);
  EXPECT_EQ(ReadSharpenPayload(grade)->amount, -100.0f);
  EXPECT_EQ(ReadSharpenPayload(post)->amount, 0.0f);
}

}  // namespace alcedo
