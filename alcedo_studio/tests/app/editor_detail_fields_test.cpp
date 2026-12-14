//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The Clarity and Sharpen fields of the editor (#1494, node_detail_and_inspection_plan.md section
// 5): one scalar field for each value of the DRT/Post finish and of each Color Grade. The cases go
// through the production chain catalog -> parse -> owner target -> apply -> projection, and through
// history (undo and redo), copy and paste, and a document written before Grade Clarity.

#include "app/editor_detail_fields.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "app/adjustment_transfer_package_builder.hpp"
#include "app/document_transfer_planner.hpp"
#include "app/editor_adjustment_context.hpp"
#include "app/editor_adjustment_pipeline.hpp"
#include "app/editor_panel_projection.hpp"
#include "app/editor_parameter_catalog.hpp"
#include "app/editor_parameter_write.hpp"
#include "app/editor_pipeline_command_service.hpp"
#include "app/pipeline_document_history.hpp"
#include "app/pipeline_history_applier.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_commands.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/clarity_model.hpp"
#include "edit/operators/models/sharpen_model.hpp"
#include "json.hpp"

namespace alcedo {
namespace {

const NodeId kPrimary{"grade.primary"};
const NodeId kSecond{"grade.b"};
const NodeId kDrt{"drt"};

/// The default document with a second Color Grade `grade.b` after the primary grade.
auto         TwoGradeDocument() -> PipelineDocument {
  auto document = CreateDefaultPipelineDocument();
  EXPECT_TRUE(AddCleanColorGrade(document, kDrt, kSecond).empty());
  return document;
}

auto GradeOf(const PipelineDocument& document, const NodeId& id) -> const ColorGradeNodeModel* {
  return dynamic_cast<const ColorGradeNodeModel*>(document.Graph().FindNode(id));
}

auto GradeSharpenOf(const PipelineDocument& document, const NodeId& id) -> SharpenPayload {
  const auto* grade = GradeOf(document, id);
  EXPECT_NE(grade, nullptr) << id.Value();
  return *ReadSharpenPayload(*grade->FindAdjustmentByType(type_ids::GradeSharpen()));
}

auto GradeClarityOf(const PipelineDocument& document, const NodeId& id) -> ClarityPayload {
  const auto* grade = GradeOf(document, id);
  EXPECT_NE(grade, nullptr) << id.Value();
  return *ReadClarityPayload(*grade->FindAdjustmentByType(type_ids::GradeClarity()));
}

auto PostSharpenOf(const PipelineDocument& document) -> SharpenPayload {
  return *ReadSharpenPayload(*document.Drt()->FindAdjustmentByType(type_ids::Sharpen()));
}

auto PostClarityOf(const PipelineDocument& document) -> ClarityPayload {
  return *ReadClarityPayload(*document.Drt()->FindAdjustmentByType(type_ids::Clarity()));
}

/// The owner target of @p field with @p selected selected, as the panel write path resolves it.
auto SelectedTarget(const PipelineDocument& document, const NodeId& selected, std::string field)
    -> EditorParameterTarget {
  std::string error;
  auto target = CompleteSelectedNodeParameterTarget(document, selected, std::move(field), &error);
  EXPECT_TRUE(target.has_value()) << error;
  return target.value_or(EditorParameterTarget{});
}

/// A slider write of the UI value @p ui_value: catalog conversion, then the parser of the history
/// and automation boundary. Fails the test when either rejects it.
auto CatalogWrite(std::string_view field, double ui_value) -> EditorParameterWrite {
  std::string error;
  const auto  model =
      EditorParameterCatalog::ToModelJson(field, nlohmann::json(ui_value), nullptr, &error);
  EXPECT_TRUE(model.has_value()) << field << ": " << error;
  auto write = ParseEditorParameterWrite(field, model.value_or(nlohmann::json::object()), &error);
  EXPECT_TRUE(write.has_value()) << field << ": " << error;
  return write.value_or(EditorScalarWrite{});
}

/// Applies the UI value @p ui_value of @p field to the owner that @p selected gives it, records
/// the change as one history batch, and returns the batch.
auto EditAndRecord(PipelineDocument* document, const NodeId& selected, std::string field,
                   double ui_value) -> PipelineEditBatch {
  const auto     target = SelectedTarget(*document, selected, field);
  nlohmann::json before;
  nlohmann::json after;
  std::string    error;
  EXPECT_TRUE(ReadEditorParameterJson(*document, target, &before, &error)) << error;
  EXPECT_TRUE(ApplyEditorParameterWrite(*document, target, CatalogWrite(field, ui_value), &error))
      << field << ": " << error;
  EXPECT_TRUE(ReadEditorParameterJson(*document, target, &after, &error)) << error;
  return MakeSetParameterBatch(target, before, after, true, true,
                               std::string{target.node_id.Value()});
}

/// The scalar value of @p field in @p projection, or nullopt.
auto ProjectedValue(const EditorPanelProjection& projection, std::string_view field)
    -> std::optional<float> {
  for (const auto& item : projection.fields) {
    if (item.field_key != field) {
      continue;
    }
    if (const auto* scalar = std::get_if<EditorPanelScalarValue>(&item.value)) {
      return scalar->value;
    }
  }
  return std::nullopt;
}

auto HasField(const EditorPanelProjection& projection, std::string_view field) -> bool {
  for (const auto& item : projection.fields) {
    if (item.field_key == field) {
      return true;
    }
  }
  return false;
}

/// The value of @p field read back from the Model of its owner through the panel projection.
auto ReadBack(const PipelineDocument& document, const EditorParameterTarget& target) -> float {
  EditorPanelFieldPresentation field;
  std::string                  error;
  EXPECT_TRUE(ReadEditorPanelField(document, target, &field, &error)) << error;
  const auto* scalar = std::get_if<EditorPanelScalarValue>(&field.value);
  EXPECT_NE(scalar, nullptr) << target.field_key;
  return scalar == nullptr ? 0.0f : scalar->value;
}

}  // namespace

// Each of the 18 fields: a catalog scalar on its panel whose range is the clamp range of its Model.
// The limits write and read back unchanged; one step outside is rejected by the catalog and by the
// parser, and the Model keeps its value. The default is the value of a new document.
TEST(EditorDetailFieldsTest, EveryFieldHasTheRangeAndDefaultOfItsModel) {
  ASSERT_EQ(kEditorDetailFields.size(), 18u);
  for (const auto& field : kEditorDetailFields) {
    const auto  spec  = EditorDetailPropertySpecOf(field);
    const auto* entry = EditorParameterCatalog::Find(field.field_key);
    ASSERT_NE(entry, nullptr) << field.field_key;
    EXPECT_EQ(entry->kind, EditorParameterValueKind::Scalar) << field.field_key;
    EXPECT_EQ(entry->adjustment, field.adjustment) << field.field_key;
    EXPECT_EQ(entry->panel, field.scope == EditorDetailScope::Grade ? "detail" : "post")
        << field.field_key;
    EXPECT_EQ(entry->model_key, spec.model_key) << field.field_key;
    EXPECT_EQ(ResolveEditorAdjustmentField(std::string{field.field_key}), field.adjustment)
        << field.field_key;
    EXPECT_EQ(FindEditorDetailField(field.adjustment), &field) << field.field_key;

    auto       document = CreateDefaultPipelineDocument();
    const auto selected = field.scope == EditorDetailScope::Grade ? kPrimary : kDrt;
    const auto target   = SelectedTarget(document, selected, std::string{field.field_key});
    EXPECT_FLOAT_EQ(ReadBack(document, target), static_cast<float>(entry->range.default_value))
        << field.field_key;

    for (const double limit : {entry->range.minimum, entry->range.maximum}) {
      std::string error;
      ASSERT_TRUE(
          ApplyEditorParameterWrite(document, target, CatalogWrite(field.field_key, limit), &error))
          << field.field_key << ": " << error;
      EXPECT_FLOAT_EQ(ReadBack(document, target), static_cast<float>(limit)) << field.field_key;
    }
    const auto stored = CanonicalPipelineDocumentJson(document);
    for (const double outside :
         {entry->range.minimum - entry->range.step, entry->range.maximum + entry->range.step}) {
      std::string error;
      EXPECT_FALSE(EditorParameterCatalog::ToModelJson(field.field_key, nlohmann::json(outside),
                                                       nullptr, &error)
                       .has_value())
          << field.field_key << " " << outside;
      EXPECT_FALSE(ApplyEditorParameterPatch(document, target,
                                             {{std::string{spec.model_key}, outside}}, &error))
          << field.field_key << " " << outside;
      EXPECT_NE(error.find("must be in"), std::string::npos) << error;
    }
    EXPECT_EQ(CanonicalPipelineDocumentJson(document), stored) << field.field_key;
  }
  // The Sharpen amount of a Grade is signed; that of the DRT/Post finish is not.
  EXPECT_DOUBLE_EQ(EditorParameterCatalog::Find("grade_sharpen")->range.minimum, -100.0);
  EXPECT_DOUBLE_EQ(EditorParameterCatalog::Find("sharpen")->range.minimum, 0.0);
}

// A Grade value goes to the Model of the selected grade only, and a partial write keeps the other
// values of that Model. The other grade and the DRT/Post finish keep theirs.
TEST(EditorDetailFieldsTest, GradeWriteChangesOnlyTheSelectedGradeAndKeepsUntouchedValues) {
  auto       document = TwoGradeDocument();
  const auto radius   = SelectedTarget(document, kSecond, "grade_sharpen_radius");
  EXPECT_EQ(radius.owner_kind, EditorParameterOwnerKind::ColorGrade);
  EXPECT_EQ(radius.node_id, kSecond);
  EXPECT_EQ(radius.adjustment_instance_id, AdjustmentInstanceId{"grade.b.grade_sharpen"});
  const auto  primary_before = GradeOf(document, kPrimary)->ToJson().dump();
  const auto  drt_before     = document.Drt()->ToJson().dump();

  std::string error;
  ASSERT_TRUE(ApplyEditorParameterWrite(document, radius, CatalogWrite("grade_sharpen_radius", 1.5),
                                        &error))
      << error;
  ASSERT_TRUE(ApplyEditorParameterWrite(document,
                                        SelectedTarget(document, kSecond, "grade_sharpen"),
                                        CatalogWrite("grade_sharpen", -40.0), &error))
      << error;
  ASSERT_TRUE(ApplyEditorParameterWrite(document,
                                        SelectedTarget(document, kSecond, "grade_clarity_scale"),
                                        CatalogWrite("grade_clarity_scale", 32.0), &error))
      << error;

  const auto sharpen = GradeSharpenOf(document, kSecond);
  EXPECT_FLOAT_EQ(sharpen.amount, -40.0f);
  EXPECT_FLOAT_EQ(sharpen.radius, 1.5f);
  EXPECT_FLOAT_EQ(sharpen.threshold, 0.0f);
  EXPECT_FLOAT_EQ(sharpen.detail, kSharpenDefaultDetail);
  EXPECT_FLOAT_EQ(sharpen.edge_masking, kSharpenDefaultEdgeMasking);
  const auto clarity = GradeClarityOf(document, kSecond);
  EXPECT_FLOAT_EQ(clarity.scale, 32.0f);
  EXPECT_FLOAT_EQ(clarity.amount, 0.0f);
  EXPECT_FLOAT_EQ(clarity.edge_protection, kClarityDefaultEdgeProtection);
  EXPECT_EQ(GradeOf(document, kPrimary)->ToJson().dump(), primary_before);
  EXPECT_EQ(document.Drt()->ToJson().dump(), drt_before);
}

// With a Color Grade selected, the DRT/Post values still write the one DRT/Post finish; the grades
// keep their Models.
TEST(EditorDetailFieldsTest, PostWriteFromAGradeSelectionChangesTheDrtFinishOnly) {
  auto       document = TwoGradeDocument();
  const auto detail   = SelectedTarget(document, kSecond, "sharpen_detail");
  EXPECT_EQ(detail.owner_kind, EditorParameterOwnerKind::DrtPost);
  EXPECT_EQ(detail.node_id, kDrt);
  EXPECT_EQ(detail.adjustment_instance_id, AdjustmentInstanceId{"drt.sharpen"});
  const auto  primary_before = GradeOf(document, kPrimary)->ToJson().dump();
  const auto  second_before  = GradeOf(document, kSecond)->ToJson().dump();

  std::string error;
  ASSERT_TRUE(
      ApplyEditorParameterWrite(document, detail, CatalogWrite("sharpen_detail", 80.0), &error))
      << error;
  ASSERT_TRUE(ApplyEditorParameterWrite(document,
                                        SelectedTarget(document, kDrt, "clarity_edge_protection"),
                                        CatalogWrite("clarity_edge_protection", 20.0), &error))
      << error;
  EXPECT_FLOAT_EQ(PostSharpenOf(document).detail, 80.0f);
  EXPECT_FLOAT_EQ(PostSharpenOf(document).amount, 0.0f);
  EXPECT_FLOAT_EQ(PostClarityOf(document).edge_protection, 20.0f);
  EXPECT_EQ(GradeOf(document, kPrimary)->ToJson().dump(), primary_before);
  EXPECT_EQ(GradeOf(document, kSecond)->ToJson().dump(), second_before);
  // The DRT node has no Grade values: a Grade field with the DRT selected has no owner there.
  EXPECT_FALSE(
      CompleteSelectedNodeParameterTarget(document, kDrt, "grade_sharpen", &error).has_value());
  EXPECT_FALSE(AdjustmentFieldIsSupported(EditorNodeKind::Drt, "grade_clarity_scale"));
  EXPECT_FALSE(AdjustmentFieldIsSupported(EditorNodeKind::Develop, "sharpen_radius"));
  EXPECT_TRUE(AdjustmentFieldIsSupported(EditorNodeKind::ColorGrade, "grade_clarity_scale"));
  EXPECT_TRUE(AdjustmentFieldIsSupported(EditorNodeKind::ColorGrade, "sharpen_radius"));
}

// The projection of a selected grade shows that grade's values; switching the selection shows the
// other grade's values without a write. The DRT selection shows the DRT/Post values only.
TEST(EditorDetailFieldsTest, ProjectionOfTheSelectedNodeShowsItsOwnValues) {
  auto        document = TwoGradeDocument();
  std::string error;
  ASSERT_TRUE(ApplyEditorParameterWrite(document,
                                        SelectedTarget(document, kSecond, "grade_clarity"),
                                        CatalogWrite("grade_clarity", -30.0), &error))
      << error;
  ASSERT_TRUE(ApplyEditorParameterWrite(document,
                                        SelectedTarget(document, kPrimary, "grade_clarity"),
                                        CatalogWrite("grade_clarity", 25.0), &error))
      << error;
  ASSERT_TRUE(ApplyEditorParameterWrite(document, SelectedTarget(document, kDrt, "sharpen_radius"),
                                        CatalogWrite("sharpen_radius", 0.8), &error))
      << error;
  const auto            stored = CanonicalPipelineDocumentJson(document);

  EditorPanelProjection second;
  ASSERT_TRUE(ProjectSelectedNodePanelFields(document, kSecond, 1, &second, &error)) << error;
  EXPECT_EQ(ProjectedValue(second, "grade_clarity"), -30.0f);
  EXPECT_EQ(ProjectedValue(second, "grade_clarity_scale"), kClarityDefaultScale);
  EXPECT_EQ(ProjectedValue(second, "sharpen_radius"), 0.8f);

  EditorPanelProjection primary;
  ASSERT_TRUE(ProjectSelectedNodePanelFields(document, kPrimary, 2, &primary, &error)) << error;
  EXPECT_EQ(ProjectedValue(primary, "grade_clarity"), 25.0f);
  EXPECT_EQ(ProjectedValue(primary, "sharpen_radius"), 0.8f);

  EditorPanelProjection drt;
  ASSERT_TRUE(ProjectSelectedNodePanelFields(document, kDrt, 3, &drt, &error)) << error;
  EXPECT_EQ(ProjectedValue(drt, "sharpen_radius"), 0.8f);
  EXPECT_FALSE(HasField(drt, "grade_clarity"));
  EXPECT_FALSE(HasField(drt, "grade_sharpen_radius"));
  // Reading the panels writes nothing.
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), stored);

  // The projected form reads back through the catalog as the UI value.
  for (const auto& item : second.fields) {
    if (FindEditorDetailField(item.field_key) == nullptr) {
      continue;
    }
    const auto* scalar = std::get_if<EditorPanelScalarValue>(&item.value);
    ASSERT_NE(scalar, nullptr) << item.field_key;
    const auto ui = EditorParameterCatalog::ToUiValue(
        item.field_key, nlohmann::json{{scalar->display_key, scalar->value}}, &error);
    ASSERT_TRUE(ui.has_value()) << item.field_key << ": " << error;
    EXPECT_FLOAT_EQ(ui->get<float>(), scalar->value) << item.field_key;
  }
}

// A write that the owner rejects leaves the document as it was: a value out of range, an unknown
// key, an empty write, a Model of the other owner, and a target of the other owner kind.
TEST(EditorDetailFieldsTest, RejectedWriteLeavesTheOwnerUnchanged) {
  auto        document = TwoGradeDocument();
  std::string error;
  ASSERT_TRUE(ApplyEditorParameterWrite(document,
                                        SelectedTarget(document, kSecond, "grade_sharpen_radius"),
                                        CatalogWrite("grade_sharpen_radius", 2.0), &error))
      << error;
  const auto stored = CanonicalPipelineDocumentJson(document);
  const auto radius = SelectedTarget(document, kSecond, "grade_sharpen_radius");

  struct Case {
    const char*    description;
    nlohmann::json params;
  };
  const Case rejected[] = {
      {"radius above the range", {{"radius", 65.0}}},
      {"amount below the range", {{"amount", -101.0}}},
      {"unknown key", {{"radius", 2.5}, {"sigma", 1.0}}},
      {"Clarity key on Sharpen", {{"band_scale", 20.0}}},
      {"two aliases of one value", {{"radius", 2.5}, {"value", 2.5}}},
      {"no value", nlohmann::json::object()},
      {"not a number", {{"radius", "2.5"}}},
  };
  for (const auto& test_case : rejected) {
    error.clear();
    EXPECT_FALSE(ApplyEditorParameterPatch(document, radius, test_case.params, &error))
        << test_case.description;
    EXPECT_FALSE(error.empty()) << test_case.description;
    EXPECT_EQ(CanonicalPipelineDocumentJson(document), stored) << test_case.description;
  }

  // The DRT/Post amount is not signed.
  EXPECT_FALSE(ApplyEditorParameterPatch(document, SelectedTarget(document, kDrt, "sharpen"),
                                         {{"amount", -10.0}}, &error));
  // A Clarity field on the Grade Sharpen instance, and a DRT/Post field on a Grade instance.
  auto wrong_model      = radius;
  wrong_model.field_key = "grade_clarity_scale";
  EXPECT_FALSE(ApplyEditorParameterWrite(document, wrong_model, EditorScalarWrite{20.0f}, &error));
  EXPECT_NE(error.find("does not match"), std::string::npos) << error;
  auto post_on_grade      = radius;
  post_on_grade.field_key = "sharpen_radius";
  EXPECT_FALSE(ApplyEditorParameterWrite(document, post_on_grade, EditorScalarWrite{2.5f}, &error));
  // A Clarity update for a Sharpen field.
  EXPECT_FALSE(ApplyEditorParameterWrite(document, radius, ClarityUpdate{.amount = 10.0f}, &error));
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), stored);
}

// The keys of the editor before these fields still write: `offset` and the `sharpen` wrapper for
// the DRT/Post Sharpen amount, and `value` for the Clarity amount. A legacy Sharpen write keeps the
// values it does not name.
TEST(EditorDetailFieldsTest, LegacyAliasesStillWriteAndKeepOtherValues) {
  auto        document = CreateDefaultPipelineDocument();
  std::string error;
  ASSERT_TRUE(ApplyEditorParameterPatch(document, SelectedTarget(document, kDrt, "sharpen_radius"),
                                        {{"radius", 1.25}}, &error))
      << error;
  const auto sharpen = SelectedTarget(document, kDrt, "sharpen");
  ASSERT_TRUE(ApplyEditorParameterPatch(document, sharpen, {{"offset", 40.0}}, &error)) << error;
  EXPECT_FLOAT_EQ(PostSharpenOf(document).amount, 40.0f);
  ASSERT_TRUE(
      ApplyEditorParameterPatch(document, sharpen, {{"sharpen", {{"offset", 55.0}}}}, &error))
      << error;
  EXPECT_FLOAT_EQ(PostSharpenOf(document).amount, 55.0f);
  EXPECT_FLOAT_EQ(PostSharpenOf(document).radius, 1.25f);

  const auto clarity = SelectedTarget(document, kDrt, "clarity");
  ASSERT_TRUE(ApplyEditorParameterPatch(document, clarity, {{"value", 25.0}}, &error)) << error;
  EXPECT_FLOAT_EQ(PostClarityOf(document).amount, 25.0f);
  ASSERT_TRUE(ApplyEditorParameterPatch(document, clarity, {{"clarity", -12.0}}, &error)) << error;
  EXPECT_FLOAT_EQ(PostClarityOf(document).amount, -12.0f);
  // The scalar write of a slider sets the value that its field names.
  ASSERT_TRUE(ApplyEditorParameterWrite(document, SelectedTarget(document, kDrt, "clarity_scale"),
                                        EditorScalarWrite{40.0f}, &error))
      << error;
  EXPECT_FLOAT_EQ(PostClarityOf(document).scale, 40.0f);
  EXPECT_FLOAT_EQ(PostClarityOf(document).amount, -12.0f);
}

// A reset writes the catalog default. The Model then omits the value again, so the grade JSON
// is the JSON of a grade that was never edited.
TEST(EditorDetailFieldsTest, ResetToTheCatalogDefaultRestoresTheUneditedJson) {
  auto       document = TwoGradeDocument();
  const auto unedited = CanonicalPipelineDocumentJson(document);
  for (const auto& field : kEditorDetailFields) {
    const auto  selected = field.scope == EditorDetailScope::Grade ? kSecond : kDrt;
    const auto  target   = SelectedTarget(document, selected, std::string{field.field_key});
    const auto* entry    = EditorParameterCatalog::Find(field.field_key);
    const auto  edited   = entry->range.default_value == entry->range.maximum ? entry->range.minimum
                                                                              : entry->range.maximum;
    std::string error;
    ASSERT_TRUE(
        ApplyEditorParameterWrite(document, target, CatalogWrite(field.field_key, edited), &error))
        << error;
  }
  EXPECT_NE(CanonicalPipelineDocumentJson(document), unedited);
  for (const auto& field : kEditorDetailFields) {
    const auto  selected = field.scope == EditorDetailScope::Grade ? kSecond : kDrt;
    const auto* entry    = EditorParameterCatalog::Find(field.field_key);
    std::string error;
    ASSERT_TRUE(ApplyEditorParameterWrite(
        document, SelectedTarget(document, selected, std::string{field.field_key}),
        CatalogWrite(field.field_key, EditorParameterCatalog::UiDefault(*entry).get<double>()),
        &error))
        << error;
  }
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), unedited);
  EXPECT_TRUE(
      GradeOf(document, kSecond)->FindAdjustmentByType(type_ids::GradeSharpen())->IsDefault());
}

// Undo and redo across edits of two grades, switching the selected node between them. Each step
// restores the whole document. Undoing a value that the Model omits at its default (detail 50)
// restores the default, not the edited value.
TEST(EditorDetailFieldsTest, UndoAndRedoAfterSwitchingNodesRestoreEachStep) {
  auto                           document = TwoGradeDocument();
  std::vector<std::string>       states{CanonicalPipelineDocumentJson(document)};
  std::vector<PipelineEditBatch> batches;
  batches.push_back(EditAndRecord(&document, kSecond, "grade_sharpen_detail", 70.0));
  states.push_back(CanonicalPipelineDocumentJson(document));
  batches.push_back(EditAndRecord(&document, kPrimary, "grade_sharpen", -25.0));
  states.push_back(CanonicalPipelineDocumentJson(document));
  batches.push_back(EditAndRecord(&document, kSecond, "grade_clarity_midtone_emphasis", 40.0));
  states.push_back(CanonicalPipelineDocumentJson(document));
  batches.push_back(EditAndRecord(&document, kSecond, "grade_sharpen", 30.0));
  states.push_back(CanonicalPipelineDocumentJson(document));
  batches.push_back(EditAndRecord(&document, kDrt, "clarity_scale", 64.0));
  states.push_back(CanonicalPipelineDocumentJson(document));

  std::string error;
  for (std::size_t step = batches.size(); step > 0; --step) {
    ASSERT_TRUE(ApplyPipelineEditBatch(document, batches[step - 1],
                                       PipelineEditApplyDirection::Inverse, &error))
        << "undo " << step << ": " << error;
    EXPECT_EQ(CanonicalPipelineDocumentJson(document), states[step - 1]) << "undo " << step;
  }
  EXPECT_FLOAT_EQ(GradeSharpenOf(document, kSecond).detail, kSharpenDefaultDetail);
  for (std::size_t step = 0; step < batches.size(); ++step) {
    ASSERT_TRUE(ApplyPipelineEditBatch(document, batches[step], PipelineEditApplyDirection::Forward,
                                       &error))
        << "redo " << step << ": " << error;
    EXPECT_EQ(CanonicalPipelineDocumentJson(document), states[step + 1]) << "redo " << step;
  }
  EXPECT_FLOAT_EQ(GradeSharpenOf(document, kSecond).detail, 70.0f);
  EXPECT_FLOAT_EQ(GradeSharpenOf(document, kSecond).amount, 30.0f);
  EXPECT_FLOAT_EQ(GradeSharpenOf(document, kPrimary).amount, -25.0f);
  // A history side whose current values differ is refused and changes nothing.
  const auto head = CanonicalPipelineDocumentJson(document);
  EXPECT_FALSE(
      ApplyPipelineEditBatch(document, batches[0], PipelineEditApplyDirection::Forward, &error));
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), head);
}

// #1530: the history of a Grade Clarity edited in v0.3.8-hotfix. Its sides hold `scale` and
// `edge_protection` of the old Clarity, which read as the defaults: an entry that changed only
// those values does nothing in either direction, and the amount entries replay. The same history
// replays from the root and undoes from a head that holds the record of the hotfix.
TEST(EditorDetailFieldsTest, HistoryOfTheHotfixClarityReplaysWithItsLegacyValuesAsNoOperation) {
  using Json               = nlohmann::json;
  const auto amount_target = [](const PipelineDocument& document) {
    return SelectedTarget(document, kPrimary, "grade_clarity");
  };
  auto       document = TwoGradeDocument();
  const auto root     = CanonicalPipelineDocumentJson(document);
  const std::vector<std::pair<std::string, std::pair<Json, Json>>> entries = {
      {"grade_clarity", {Json{{"clarity", 0.0f}}, Json{{"clarity", 50.0f}}}},
      {"grade_clarity_scale",
       {Json{{"clarity", 50.0f}}, Json{{"clarity", 50.0f}, {"scale", 24.0f}}}},
      {"grade_clarity_edge_protection",
       {Json{{"clarity", 50.0f}, {"scale", 24.0f}},
        Json{{"clarity", 50.0f}, {"edge_protection", 75.0f}, {"scale", 24.0f}}}},
      {"grade_clarity",
       {Json{{"clarity", 50.0f}, {"edge_protection", 75.0f}, {"scale", 24.0f}},
        Json{{"clarity", 70.0f}, {"edge_protection", 75.0f}, {"scale", 24.0f}}}},
  };
  std::vector<PipelineEditBatch> batches;
  for (const auto& [field, sides] : entries) {
    batches.push_back(MakeSetParameterBatch(SelectedTarget(document, kPrimary, field), sides.first,
                                            sides.second, true, true,
                                            std::string{kPrimary.Value()}));
  }
  const auto         values = [&]() { return GradeClarityOf(document, kPrimary); };

  // From the root: the scale and edge protection entries leave the defaults.
  std::string        error;
  std::vector<float> amounts;
  for (std::size_t step = 0; step < batches.size(); ++step) {
    ASSERT_TRUE(ApplyPipelineEditBatch(document, batches[step], PipelineEditApplyDirection::Forward,
                                       &error))
        << "redo " << step << ": " << error;
    EXPECT_FLOAT_EQ(values().scale, kClarityDefaultScale) << "redo " << step;
    EXPECT_FLOAT_EQ(values().edge_protection, kClarityDefaultEdgeProtection) << "redo " << step;
    amounts.push_back(values().amount);
  }
  EXPECT_EQ(amounts, (std::vector<float>{50.0f, 50.0f, 50.0f, 70.0f}));
  for (std::size_t step = batches.size(); step > 0; --step) {
    ASSERT_TRUE(ApplyPipelineEditBatch(document, batches[step - 1],
                                       PipelineEditApplyDirection::Inverse, &error))
        << "undo " << step << ": " << error;
  }
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), root);

  // From a head saved by the hotfix: the Model holds the record; the undo of the amount writes the
  // new form, and the legacy entries before it do nothing.
  auto* clarity = document.PrimaryGrade()->FindAdjustmentByType(type_ids::GradeClarity());
  ASSERT_NE(clarity, nullptr);
  clarity->LoadJson(entries.back().second.second);
  nlohmann::json head;
  ASSERT_TRUE(ReadEditorParameterJson(document, amount_target(document), &head, &error)) << error;
  EXPECT_EQ(head, entries.back().second.second);
  ASSERT_TRUE(
      ApplyPipelineEditBatch(document, batches[3], PipelineEditApplyDirection::Inverse, &error))
      << error;
  ASSERT_TRUE(ReadEditorParameterJson(document, amount_target(document), &head, &error)) << error;
  EXPECT_EQ(head, (Json{{"clarity", 50.0f}}));
  for (const std::size_t step : {2U, 1U, 0U}) {
    ASSERT_TRUE(ApplyPipelineEditBatch(document, batches[step], PipelineEditApplyDirection::Inverse,
                                       &error))
        << "undo " << step << ": " << error;
  }
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), root);
}

// Copy and paste of a Grade Sharpen and a DRT/Post Clarity carry every value of the adjustment, not
// only the amount.
TEST(EditorDetailFieldsTest, PasteCarriesEveryValueOfTheCopiedAdjustment) {
  auto        source = CreateDefaultPipelineDocument();
  std::string error;
  for (const auto& [field, value] :
       std::vector<std::pair<std::string, double>>{{"grade_sharpen", -35.0},
                                                   {"grade_sharpen_radius", 0.6},
                                                   {"grade_sharpen_threshold", 0.2},
                                                   {"grade_sharpen_edge_masking", 60.0},
                                                   {"clarity", 20.0},
                                                   {"clarity_midtone_emphasis", 30.0}}) {
    const auto selected = IsEditorGradeDetailField(field) ? kPrimary : kDrt;
    ASSERT_TRUE(ApplyEditorParameterWrite(source, SelectedTarget(source, selected, field),
                                          CatalogWrite(field, value), &error))
        << field << ": " << error;
  }
  const auto* grade      = source.PrimaryGrade();
  const auto* sharpen_id = grade->FindAdjustmentIdByType(type_ids::GradeSharpen());
  const auto* clarity_id = source.Drt()->FindAdjustmentIdByType(type_ids::Clarity());
  ASSERT_NE(sharpen_id, nullptr);
  ASSERT_NE(clarity_id, nullptr);
  AdjustmentTransferSelection selection;
  selection.nodes.push_back({grade->Id(), {{AdjustmentTransferItemKind::Adjustment, *sharpen_id}}});
  selection.nodes.push_back(
      {source.Drt()->Id(), {{AdjustmentTransferItemKind::Adjustment, *clarity_id}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(source, selection);

  const auto target  = CreateDefaultPipelineDocument();
  CountingTransferIdentitySource identity;
  DocumentTransferPasteOptions   options;
  options.identity_source = &identity;
  const auto prepared     = DocumentTransferPlanner::Plan(package, target, options);
  auto       working      = ClonePipelineDocument(target);
  ASSERT_TRUE(
      ApplyPipelineEditBatch(working, prepared.batch, PipelineEditApplyDirection::Forward, &error))
      << error;

  const auto* pasted = working.PrimaryGrade();
  ASSERT_NE(pasted, nullptr);
  EXPECT_EQ(pasted->FindAdjustmentByType(type_ids::GradeSharpen())->ToJson(),
            grade->FindAdjustmentByType(type_ids::GradeSharpen())->ToJson());
  EXPECT_EQ(working.Drt()->FindAdjustmentByType(type_ids::Clarity())->ToJson(),
            source.Drt()->FindAdjustmentByType(type_ids::Clarity())->ToJson());
  EXPECT_FLOAT_EQ(PostClarityOf(working).midtone_emphasis, 30.0f);
  // The unselected adjustments keep the values of the target.
  EXPECT_TRUE(pasted->FindAdjustmentByType(type_ids::GradeClarity())->IsDefault());
  EXPECT_TRUE(working.Drt()->FindAdjustmentByType(type_ids::Sharpen())->IsDefault());

  // Undo of the paste restores every node of the target. (The undo reinserts the replaced grade
  // after the DRT node in the node list, so the nodes compare by id.)
  ASSERT_TRUE(
      ApplyPipelineEditBatch(working, prepared.batch, PipelineEditApplyDirection::Inverse, &error))
      << error;
  const auto restored = working.ToJson();
  const auto expected = target.ToJson();
  ASSERT_EQ(restored.at("nodes").size(), expected.at("nodes").size());
  for (const auto& node : expected.at("nodes")) {
    const nlohmann::json* match = nullptr;
    for (const auto& candidate : restored.at("nodes")) {
      if (candidate.at("id") == node.at("id")) {
        match = &candidate;
      }
    }
    ASSERT_NE(match, nullptr) << node.at("id");
    EXPECT_EQ(*match, node) << node.at("id");
  }
  EXPECT_EQ(restored.at("edges"), expected.at("edges"));
  EXPECT_EQ(restored.at("default_grade_id"), expected.at("default_grade_id"));
}

// A document written before Grade Sharpen and Grade Clarity (build abdb000c8): it opens with
// neutral Grade values, the panel shows their defaults, an edit saves and reopens, and the JSON of
// an unedited grade stays as it was written.
TEST(EditorDetailFieldsTest, DocumentWrittenBeforeTheGradeValuesOpensEditsAndReopens) {
  nlohmann::json fixture;
  {
    std::ifstream in(
        std::filesystem::path(ALCEDO_COMPAT_FIXTURE_DIR) / "raw_project_abdb000c8.json",
        std::ios::binary);
    ASSERT_TRUE(in.is_open());
    fixture = nlohmann::json::parse(in);
  }
  const auto& old_json = fixture.at("committed_document");
  auto        document = PipelineDocument::FromJson(old_json);
  EXPECT_EQ(document.ToJson(), old_json);

  std::string           error;
  const auto            primary = document.PrimaryGrade()->Id();
  EditorPanelProjection projection;
  ASSERT_TRUE(ProjectSelectedNodePanelFields(document, primary, 1, &projection, &error)) << error;
  for (const auto& field : kEditorDetailFields) {
    const auto* entry = EditorParameterCatalog::Find(field.field_key);
    if (field.scope == EditorDetailScope::Grade) {
      EXPECT_EQ(ProjectedValue(projection, field.field_key),
                static_cast<float>(entry->range.default_value))
          << field.field_key;
    } else {
      EXPECT_TRUE(HasField(projection, field.field_key)) << field.field_key;
    }
  }

  ASSERT_TRUE(ApplyEditorParameterWrite(document,
                                        SelectedTarget(document, primary, "grade_clarity_scale"),
                                        CatalogWrite("grade_clarity_scale", 48.0), &error))
      << error;
  const auto reopened = PipelineDocument::FromJson(document.ToJson());
  EXPECT_FLOAT_EQ(GradeClarityOf(reopened, primary).scale, 48.0f);
  EXPECT_FLOAT_EQ(GradeClarityOf(reopened, primary).amount, 0.0f);
  EXPECT_EQ(reopened.ToJson(), document.ToJson());
  // The Develop node and the DRT/Post finish keep the bytes that the old build wrote; only the
  // edited grade gains its Grade Clarity entry.
  const auto& old_nodes = old_json.at("nodes");
  const auto  new_nodes = reopened.ToJson().at("nodes");
  ASSERT_EQ(new_nodes.size(), old_nodes.size());
  for (std::size_t index = 0; index < old_nodes.size(); ++index) {
    if (old_nodes.at(index).at("id").get<std::string>() == primary.Value()) {
      EXPECT_NE(new_nodes.at(index), old_nodes.at(index));
      continue;
    }
    EXPECT_EQ(new_nodes.at(index), old_nodes.at(index)) << old_nodes.at(index).at("id");
  }
}

}  // namespace alcedo
