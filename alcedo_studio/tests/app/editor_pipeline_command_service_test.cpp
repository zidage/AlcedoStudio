//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/editor_pipeline_command_service.hpp"

#include <gtest/gtest.h>

#include <limits>
#include <memory>
#include <stdexcept>
#include <string>

#include "app/editor_aldrt_fields.hpp"
#include "app/editor_parameter_write.hpp"
#include "edit/graph/aldrt_params.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/image_geometry_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/operators/models/clarity_model.hpp"
#include "edit/operators/models/color_wheel_model.hpp"
#include "edit/operators/models/curve_model.hpp"
#include "edit/operators/models/hls_model.hpp"
#include "edit/operators/models/lmt_model.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/operators/models/sharpen_model.hpp"
#include "support/editor_parameter_target_test.hpp"

namespace alcedo {
namespace {

/// Instrument only this unrelated Model, so repeated patches cannot hide a graph serialization.
class SerializationCountingModel : public IOperatorModel {
 public:
  mutable int reads = 0;
  int         loads = 0;
  auto        Type() const -> OperatorTypeId override { return value_.Type(); }
  auto        IsDefault() const -> bool override { return value_.IsDefault(); }
  auto        Revision() const -> ParameterRevision override { return value_.Revision(); }
  auto        FieldsRevision(DirtyFieldMask fields) const -> ParameterRevision override {
    return value_.FieldsRevision(fields);
  }
  void CopyRevisionsFrom(const IOperatorModel& source) override {
    const auto* typed = dynamic_cast<const SerializationCountingModel*>(&source);
    value_.CopyRevisionsFrom(typed != nullptr ? typed->value_ : source);
  }
  auto Clone() const -> std::unique_ptr<IOperatorModel> override {
    return std::make_unique<SerializationCountingModel>(*this);
  }
  auto MakeFullDto() const -> OperatorParamDto override { return value_.MakeFullDto(); }
  auto ToJson() const -> nlohmann::json override {
    ++reads;
    return value_.ToJson();
  }
  void LoadJson(const nlohmann::json& json) override {
    ++loads;
    value_.LoadJson(json);
  }
  [[nodiscard]] auto value() const -> float { return value_.Value(); }

 private:
  ExposureModel value_;
};

TEST(EditorPipelineCommandServiceTest, InvalidCurveInputLeavesTargetModelUnchanged) {
  auto  document = CreateDefaultPipelineDocument();
  auto* model =
      dynamic_cast<CurveModel*>(document.PrimaryGrade()->FindAdjustmentByType(type_ids::Curve()));
  ASSERT_NE(model, nullptr);
  const auto before = model->Points();
  const auto  model_revision = model->Revision();

  std::string error;
  EXPECT_FALSE(ApplyEditorParameterPatch(
      document, test::ColorGradeFieldTarget("curve"),
      {{"curve", {{"points", {{{"x", 0.0}, {"y", "invalid"}}, {{"x", 1.0}, {"y", 1.0}}}}}}},
      &error));
  EXPECT_FALSE(error.empty());
  EXPECT_EQ(model->Points(), before);
  EXPECT_EQ(model->Revision(), model_revision);
}

TEST(EditorPipelineCommandServiceTest, ParameterPatchPreservesUnchangedModels) {
  auto  document = CreateDefaultPipelineDocument();
  auto  counter  = std::make_unique<SerializationCountingModel>();
  auto* observed = counter.get();
  document.InsertAdjustment(NodeId{"grade.primary"}, 0, AdjustmentInstanceId{"counted"},
                            std::move(counter));
  std::vector<const INodeModel*>     nodes;
  std::vector<const IOperatorModel*> models;
  for (const auto& node : document.Graph().Nodes()) nodes.push_back(node.get());
  auto* grade = document.PrimaryGrade();
  for (std::size_t i = 0; i < grade->AdjustmentCount(); ++i) {
    models.push_back(&grade->AdjustmentAt(i));
  }
  const auto edges = document.ToJson().at("edges");
  observed->reads  = 0;
  const auto topology_revision = document.TopologyRevision();
  const auto observed_revision = observed->Revision();
  const auto exposure_revision =
      grade->FindAdjustment(AdjustmentInstanceId{"grade.primary.exposure"})->Revision();
  std::string error;
  for (int i = 0; i < 40; ++i) {
    ASSERT_TRUE(ApplyEditorParameterPatch(document, test::ColorGradeFieldTarget("exposure"),
                                            {{"exposure_ev", i / 4.0}}, &error))
        << error;
  }
  EXPECT_EQ(observed->reads, 0);
  EXPECT_EQ(document.TopologyRevision(), topology_revision);
  for (std::size_t i = 0; i < nodes.size(); ++i)
    EXPECT_EQ(document.Graph().Nodes()[i].get(), nodes[i]);
  for (std::size_t i = 0; i < models.size(); ++i) EXPECT_EQ(&grade->AdjustmentAt(i), models[i]);
  EXPECT_EQ(observed->Revision(), observed_revision);
  const auto* exposure = dynamic_cast<const ExposureModel*>(
      grade->FindAdjustment(AdjustmentInstanceId{"grade.primary.exposure"}));
  ASSERT_NE(exposure, nullptr);
  EXPECT_FLOAT_EQ(exposure->Value(), 9.75f);
  EXPECT_NE(exposure->Revision(), exposure_revision);
  EXPECT_EQ(document.ToJson().at("edges"), edges);
}

TEST(EditorPipelineCommandServiceTest, ApplyingScalarPatchUsesTypedModelOperation) {
  auto  document = CreateDefaultPipelineDocument();
  auto* exposure = dynamic_cast<ExposureModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(type_ids::Exposure()));
  auto* contrast = dynamic_cast<ContrastModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(type_ids::Contrast()));
  ASSERT_NE(exposure, nullptr);
  ASSERT_NE(contrast, nullptr);
  const auto  exposure_revision = exposure->Revision();
  const auto  contrast_revision = contrast->Revision();

  std::string error;
  ASSERT_TRUE(ApplyEditorParameterPatch(document, test::ColorGradeFieldTarget("exposure"),
                                        {{"exposure_ev", 2.5}}, &error))
      << error;

  EXPECT_FLOAT_EQ(exposure->Value(), 2.5f);
  EXPECT_NE(exposure->Revision(), exposure_revision);
  EXPECT_EQ(contrast->Revision(), contrast_revision);
}

TEST(EditorPipelineCommandServiceTest, LutSelectionAndStrengthWritesChangeOnlyTheirOwnField) {
  auto        document = CreateDefaultPipelineDocument();
  std::string error;
  const auto  target = CompleteCurrentPanelParameterTarget(document, "lut", &error);
  ASSERT_TRUE(target.has_value()) << error;
  auto* lmt =
      dynamic_cast<LmtModel*>(document.PrimaryGrade()->FindAdjustmentByType(type_ids::Lmt()));
  auto* exposure = dynamic_cast<ExposureModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(type_ids::Exposure()));
  ASSERT_NE(lmt, nullptr);
  ASSERT_NE(exposure, nullptr);
  const auto     exposure_revision = exposure->Revision();

  EditorLutWrite strength;
  strength.strength = 0.3f;
  ASSERT_TRUE(ApplyEditorParameterWrite(document, *target, strength, &error)) << error;
  EditorLutWrite selection;
  selection.reference    = OfficialLutReference{"spectral_film_lut", "kodak-5207"};
  selection.display_name = "Vision3 250D";
  ASSERT_TRUE(ApplyEditorParameterWrite(document, *target, selection, &error)) << error;
  EXPECT_FLOAT_EQ(lmt->Strength(), 0.3f);
  EXPECT_EQ(lmt->DisplayName(), "Vision3 250D");

  const auto     revision = lmt->Revision();
  EditorLutWrite invalid;
  invalid.reference = LibraryLutReference{"user/b.cube"};
  invalid.strength  = std::numeric_limits<float>::quiet_NaN();
  EXPECT_FALSE(ApplyEditorParameterWrite(document, *target, invalid, &error));
  EXPECT_EQ(lmt->Revision(), revision);
  EXPECT_EQ(lmt->Reference(),
            (LutReference{OfficialLutReference{"spectral_film_lut", "kodak-5207"}}));
  EXPECT_EQ(exposure->Revision(), exposure_revision);
}

TEST(EditorPipelineCommandServiceTest,
     ReadingScalarParameterUsesModelJsonWhileDocumentPersistenceUsesDocumentJson) {
  auto  document = CreateDefaultPipelineDocument();
  auto  counted  = std::make_unique<SerializationCountingModel>();
  auto* observed = counted.get();
  document.InsertAdjustment(NodeId{"grade.primary"}, 0, AdjustmentInstanceId{"counted"},
                            std::move(counted));
  auto target                   = test::ColorGradeFieldTarget("exposure");
  target.adjustment_instance_id = AdjustmentInstanceId{"counted"};

  std::string    error;
  nlohmann::json json;
  ASSERT_TRUE(ReadEditorParameterJson(document, target, &json, &error)) << error;
  EXPECT_EQ(observed->reads, 1);
  EXPECT_EQ(observed->loads, 0);
  EXPECT_TRUE(json.contains("exposure_ev"));

  const auto reads_after_projection = observed->reads;
  const auto persisted              = CanonicalPipelineDocumentJson(document);
  EXPECT_FALSE(persisted.empty());
  EXPECT_GT(observed->reads, reads_after_projection);
}

TEST(EditorPipelineCommandServiceTest,
     InvalidCompoundParameterDoesNotPartiallyApplyOrChangeModelRevision) {
  auto  document = CreateDefaultPipelineDocument();
  auto* model    = document.Drt()->FindAdjustmentByType(type_ids::Sharpen());
  ASSERT_NE(model, nullptr);
  const auto before = model->ToJson();
  const auto  model_revision = model->Revision();
  std::string error;
  for (const auto& patch :
       std::vector<nlohmann::json>{{{"amount", 12}, {"radius", "invalid"}},
                                   {{"amount", nullptr}},
                                   {{"amount", 12}, {"unknown", 1}},
                                   {{"amount", std::numeric_limits<double>::infinity()}}}) {
    EXPECT_FALSE(
        ApplyEditorParameterPatch(document, test::DrtPostFieldTarget("sharpen"), patch, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(model->ToJson(), before);
    EXPECT_EQ(model->Revision(), model_revision);
  }
}

TEST(EditorPipelineCommandServiceTest, EquivalentNormalizedScalarKeepsModelRevision) {
  auto  document = CreateDefaultPipelineDocument();
  auto* exposure = dynamic_cast<ExposureModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(type_ids::Exposure()));
  ASSERT_NE(exposure, nullptr);
  auto        exposure_revision = exposure->Revision();
  std::string error;
  ASSERT_TRUE(ApplyEditorParameterPatch(document, test::ColorGradeFieldTarget("exposure"),
                                          {{"exposure_ev", 100.0}}, &error))
      << error;
  EXPECT_FLOAT_EQ(exposure->Value(), 16.0f);
  exposure_revision = exposure->Revision();

  ASSERT_TRUE(ApplyEditorParameterPatch(document, test::ColorGradeFieldTarget("exposure"),
                                          {{"exposure_ev", 200.0}}, &error))
      << error;
  EXPECT_FLOAT_EQ(exposure->Value(), 16.0f);
  EXPECT_EQ(exposure->Revision(), exposure_revision);
}

TEST(EditorPipelineCommandServiceTest, ApplyingCurvePatchPreservesUnrelatedModelState) {
  auto  document = CreateDefaultPipelineDocument();
  auto* curve =
      dynamic_cast<CurveModel*>(document.PrimaryGrade()->FindAdjustmentByType(type_ids::Curve()));
  auto* exposure = dynamic_cast<ExposureModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(type_ids::Exposure()));
  ASSERT_NE(curve, nullptr);
  ASSERT_NE(exposure, nullptr);
  const auto  curve_revision    = curve->Revision();
  const auto  exposure_revision = exposure->Revision();

  std::string error;
  ASSERT_TRUE(ApplyEditorParameterPatch(
      document, test::ColorGradeFieldTarget("curve"),
      {{"curve",
        {{"points",
          {{{"x", 0.0}, {"y", 0.1}}, {{"x", 0.5}, {"y", 0.7}}, {{"x", 1.0}, {"y", 1.0}}}}}}},
      &error))
      << error;

  ASSERT_EQ(curve->Points().size(), 3U);
  EXPECT_FLOAT_EQ(curve->Points()[1].y, 0.7f);
  EXPECT_NE(curve->Revision(), curve_revision);
  EXPECT_EQ(exposure->Revision(), exposure_revision);
}

TEST(EditorPipelineCommandServiceTest, ApplyingHlsPatchUpdatesOneTypedTable) {
  auto  document = CreateDefaultPipelineDocument();
  auto* model =
      dynamic_cast<HlsModel*>(document.PrimaryGrade()->FindAdjustmentByType(type_ids::Hls()));
  ASSERT_NE(model, nullptr);
  auto           model_revision = model->Revision();
  nlohmann::json table = nlohmann::json::array();
  for (int index = 0; index < kHlsHueBinCount; ++index) {
    table.push_back({index == 0 ? 0.25f : 0.0f, 0.0f, 0.0f});
  }
  std::string error;
  ASSERT_TRUE(ApplyEditorParameterPatch(document, test::ColorGradeFieldTarget("hls"),
                                          {{"HLS", {{"hls_adj_table", table}}}}, &error))
      << error;
  EXPECT_FLOAT_EQ(model->AdjustmentTable()[0].h, 0.25f);
  EXPECT_NE(model->Revision(), model_revision);
  model_revision = model->Revision();

  ASSERT_TRUE(ApplyEditorParameterPatch(document, test::ColorGradeFieldTarget("hls"),
                                          {{"HLS", {{"hls_adj_table", table}}}}, &error))
      << error;
  EXPECT_EQ(model->Revision(), model_revision);
}

TEST(EditorPipelineCommandServiceTest, ApplyingColorWheelPatchUpdatesOneTypedControl) {
  auto  document = CreateDefaultPipelineDocument();
  auto* model    = dynamic_cast<ColorWheelModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(type_ids::ColorWheel()));
  ASSERT_NE(model, nullptr);
  auto        model_revision = model->Revision();
  std::string error;
  ASSERT_TRUE(ApplyEditorParameterPatch(
      document, test::ColorGradeFieldTarget("color_wheel"),
      {{"color_wheel", {{"version", 2}, {"lift", {{"disc", {{"x", 0.25}, {"y", -0.1}}}}}}}},
      &error))
      << error;
  EXPECT_FLOAT_EQ(model->Lift().disc.x, 0.25f);
  EXPECT_FLOAT_EQ(model->Gamma().color_offset.x, 0.0f);
  EXPECT_NE(model->Revision(), model_revision);
  model_revision = model->Revision();

  ASSERT_TRUE(ApplyEditorParameterPatch(
      document, test::ColorGradeFieldTarget("color_wheel"),
      {{"color_wheel", {{"version", 2}, {"lift", {{"disc", {{"x", 0.25}, {"y", -0.1}}}}}}}},
      &error))
      << error;
  EXPECT_EQ(model->Revision(), model_revision);
}

TEST(EditorPipelineCommandServiceTest, DevelopAndOdtPatchesUseTypedOwnerFields) {
  auto  document = CreateDefaultPipelineDocument();
  auto* develop  = document.Develop();
  auto* drt      = document.Drt();
  ASSERT_NE(develop, nullptr);
  ASSERT_NE(drt, nullptr);
  const auto            develop_revision = develop->Params().Revision();
  const auto            drt_revision     = drt->Params().Revision();

  EditorParameterTarget raw;
  raw.owner_kind = EditorParameterOwnerKind::Develop;
  raw.node_id    = develop->Id();
  raw.field_key  = "raw_decode";
  std::string error;
  ASSERT_TRUE(ApplyEditorParameterPatch(
      document, raw, {{"raw", {{"method", "neural_engine"}, {"highlights_reconstruct", false}}}},
      &error))
      << error;
  EXPECT_EQ(develop->Params().DemosaicMethod(), "neural_engine");
  EXPECT_FALSE(develop->Params().HighlightsReconstruct());
  EXPECT_NE(develop->Params().Revision(), develop_revision);

  EditorParameterTarget color_temp = raw;
  color_temp.field_key             = "color_temp";
  ASSERT_TRUE(ApplyEditorParameterPatch(
      document, color_temp,
      {{"color_temp", {{"mode", "custom"}, {"custom_cct", 4800.0}, {"custom_tint", 12.0}}}},
      &error))
      << error;
  EXPECT_EQ(develop->Params().WhiteBalanceMode(), "custom");
  EXPECT_FLOAT_EQ(develop->Params().CustomCct(), 4800.0f);

  EditorParameterTarget odt;
  odt.owner_kind = EditorParameterOwnerKind::DrtPost;
  odt.node_id    = drt->Id();
  odt.field_key  = "odt";
  ASSERT_TRUE(ApplyEditorParameterPatch(document, odt,
                                          {{"odt",
                                            {{"method", "aces_2_0"},
                                             {"encoding_space", "rec2020"},
                                             {"encoding_eotf", "st2084"},
                                             {"peak_luminance", 1600.0}}}},
                                          &error))
      << error;
  EXPECT_EQ(drt->Params().Method(), DrtMethod::Aces20);
  EXPECT_EQ(drt->Params().EncodingSpace(), DrtColorSpace::Rec2020);
  EXPECT_EQ(drt->Params().EncodingEotf(), DrtEotf::St2084);
  EXPECT_FLOAT_EQ(drt->Params().PeakLuminance(), 1600.0f);
  EXPECT_NE(drt->Params().Revision(), drt_revision);
}

TEST(EditorPipelineCommandServiceTest, FilmPrintFieldsReachTheModelAndTheHistoryValueRestoresThem) {
  auto  document = CreateDefaultPipelineDocument();
  auto* drt      = document.Drt();
  ASSERT_NE(drt, nullptr);
  EditorParameterTarget odt;
  odt.owner_kind = EditorParameterOwnerKind::DrtPost;
  odt.node_id    = drt->Id();
  odt.field_key  = "odt";
  std::string error;

  // A Display P3 document, so that the history value holds an encoding the film print changes.
  ASSERT_TRUE(ApplyEditorParameterPatch(
      document, odt,
      {{"odt",
        {{"method", "aldrt"}, {"encoding_space", "p3_d65"}, {"encoding_eotf", "gamma_2_2"}}}},
      &error))
      << error;
  nlohmann::json before;
  ASSERT_TRUE(ReadEditorParameterJson(document, odt, &before, &error)) << error;
  EXPECT_FALSE(before.contains("film_print"));

  const nlohmann::json film_write = {{"odt",
                                      {{"method", "film_print"},
                                       {"encoding_space", "rec709"},
                                       {"encoding_eotf", "gamma_2_2"},
                                       {"peak_luminance", 100.0},
                                       {"film_print",
                                        {{"negative", "kodak_portra_400"},
                                         {"print_material", "fuji_ca_maxima"},
                                         {"scene_light", "tungsten"},
                                         {"light_spread", 0.5},
                                         {"halation", 3.0},
                                         {"enlarger_flare", 0.05}}}}}};
  ASSERT_TRUE(ApplyEditorParameterPatch(document, odt, film_write, &error)) << error;
  EXPECT_EQ(drt->Params().Method(), DrtMethod::FilmPrint);
  EXPECT_EQ(drt->Params().EncodingSpace(), DrtColorSpace::Rec709);
  const auto film = drt->Params().FilmPrint();
  EXPECT_EQ(film.negative, "kodak_portra_400");
  EXPECT_EQ(film.print_material, "fuji_ca_maxima");
  EXPECT_EQ(film.scene_light, "tungsten");
  EXPECT_FLOAT_EQ(film.light_spread, 0.5f);
  EXPECT_FLOAT_EQ(film.halation, 3.0f);
  EXPECT_FLOAT_EQ(film.enlarger_flare, 0.05f);

  // Each history value of a film print holds the fields. A slider change, and its undo.
  nlohmann::json first;
  ASSERT_TRUE(ReadEditorParameterJson(document, odt, &first, &error)) << error;
  EXPECT_EQ(first.at("film_print").at("negative"), "kodak_portra_400");
  auto slider_write                      = first;
  slider_write["film_print"]["negative"] = "fuji_c200";
  slider_write["film_print"]["halation"] = 1.5;
  ASSERT_TRUE(ApplyEditorParameterPatch(document, odt, slider_write, &error)) << error;
  EXPECT_EQ(drt->Params().FilmPrint().negative, "fuji_c200");
  EXPECT_FLOAT_EQ(drt->Params().FilmPrint().halation, 1.5f);
  ASSERT_TRUE(ApplyEditorParameterPatch(document, odt, first, &error)) << error;
  EXPECT_EQ(drt->Params().FilmPrint().negative, "kodak_portra_400");
  EXPECT_FLOAT_EQ(drt->Params().FilmPrint().halation, 3.0f);

  // Undo of the selection restores the method and the encoding.
  ASSERT_TRUE(ApplyEditorParameterPatch(document, odt, before, &error)) << error;
  EXPECT_EQ(drt->Params().Method(), DrtMethod::Aldrt);
  EXPECT_EQ(drt->Params().EncodingSpace(), DrtColorSpace::P3D65);

  // A value outside its range or an unknown identifier reports the error and changes nothing.
  auto invalid                      = first;
  invalid["film_print"]["halation"] = 9.0;
  EXPECT_FALSE(ApplyEditorParameterPatch(document, odt, invalid, &error));
  EXPECT_NE(error.find("halation"), std::string::npos) << error;
  invalid                           = first;
  invalid["film_print"]["negative"] = "no_such_film";
  EXPECT_FALSE(ApplyEditorParameterPatch(document, odt, invalid, &error));
  EXPECT_NE(error.find("no_such_film"), std::string::npos) << error;
  EXPECT_EQ(drt->Params().Method(), DrtMethod::Aldrt);
  EXPECT_FLOAT_EQ(drt->Params().FilmPrint().halation, 3.0f);
}

TEST(EditorPipelineCommandServiceTest, FullDevelopHistoryJsonUpdatesOnlySelectedOwnerFields) {
  auto  document = CreateDefaultPipelineDocument();
  auto* develop  = document.Develop();
  ASSERT_NE(develop, nullptr);
  auto full_params               = develop->Params().ToJson();
  full_params["demosaic_method"] = "legacy";
  full_params["custom_cct"]      = 4900.0f;

  EditorParameterTarget target;
  target.owner_kind = EditorParameterOwnerKind::Develop;
  target.node_id    = develop->Id();
  target.field_key  = "raw_decode";
  std::string error;
  ASSERT_TRUE(ApplyEditorParameterPatch(document, target, full_params, &error)) << error;
  EXPECT_EQ(develop->Params().DemosaicMethod(), "legacy");
  EXPECT_FLOAT_EQ(develop->Params().CustomCct(), 6500.0f);
}

TEST(EditorPipelineCommandServiceTest, GeometryPatchUsesAliasesAndPreservesFocusedFields) {
  auto                  document = CreateDefaultPipelineDocument();
  EditorParameterTarget target;
  target.owner_kind = EditorParameterOwnerKind::Document;
  target.field_key  = "crop_rotate";
  std::string error;
  ASSERT_TRUE(ApplyEditorParameterPatch(
      document, target,
      {{"crop_rotate",
        {{"crop_rect", {{"x", 0.1}, {"y", 0.2}, {"w", 0.6}, {"h", 0.7}}},
         {"angle_degrees", 30.0},
         {"aspect_ratio_preset", "custom"},
         {"aspect_ratio", {{"width", 5.0}, {"height", 4.0}}}}}},
      &error))
      << error;
  const auto rect = document.Geometry().CropRect();
  EXPECT_FLOAT_EQ(rect.x, 0.1f);
  EXPECT_FLOAT_EQ(rect.y, 0.2f);
  EXPECT_FLOAT_EQ(rect.w, 0.6f);
  EXPECT_FLOAT_EQ(rect.h, 0.7f);
  EXPECT_FLOAT_EQ(document.Geometry().RotationDegrees(), 30.0f);
  EXPECT_EQ(document.Geometry().AspectPreset(), "custom");
  EXPECT_EQ(document.Geometry().AspectRatio(), (CropAspectRatio{5.0f, 4.0f}));
}

TEST(EditorPipelineCommandServiceTest, GeometryWriteRejectsSourceSizeAndRemovedPanelFlags) {
  EditorParameterTarget target;
  target.owner_kind = EditorParameterOwnerKind::Document;
  target.field_key  = "crop_rotate";
  for (const char* key : {"source_size", "enabled", "enable_crop"}) {
    auto           document = CreateDefaultPipelineDocument();
    const auto     before   = document.ToJson();
    nlohmann::json params   = {{"crop_rotate", {{"angle_degrees", 3.0}}}};
    params["crop_rotate"][key] =
        std::string(key) == "source_size" ? nlohmann::json{{"width", 10}, {"height", 10}}
                                          : nlohmann::json(true);
    std::string error;
    EXPECT_FALSE(ApplyEditorParameterPatch(document, target, params, &error)) << key;
    EXPECT_FALSE(error.empty()) << key;
    EXPECT_EQ(document.ToJson(), before) << key;
  }
}

TEST(EditorPipelineCommandServiceTest, TransformWritePreservesUnspecifiedGeometryFields) {
  auto                        document = CreateDefaultPipelineDocument();
  const EditorParameterTarget crop{.owner_kind = EditorParameterOwnerKind::Document,
                                   .field_key  = "crop_rotate"};
  const EditorParameterTarget transform{.owner_kind = EditorParameterOwnerKind::Document,
                                        .field_key  = "geometry_transform"};
  constexpr Extent2D          source{1200, 800};
  std::string                 error;
  ASSERT_TRUE(ApplyEditorParameterPatch(document, crop,
                                        {{"crop_rect", {0.2, 0.2, 0.6, 0.6}},
                                         {"rotation_degrees", 8.0},
                                         {"aspect_preset", "custom"},
                                         {"aspect_ratio", {3.0, 2.0}}},
                                        &error))
      << error;
  const auto before = document.Geometry().ToJson(false);
  ASSERT_TRUE(ApplyEditorParameterPatch(
      document, transform, {{"vertical", 22.3}, {"constrain_crop", false}}, &error, source))
      << error;
  ASSERT_TRUE(
      ApplyEditorParameterPatch(document, transform, {{"horizontal", -12.7}}, &error, source))
      << error;
  EXPECT_EQ(document.Geometry().ToJson(false), before);
  EXPECT_DOUBLE_EQ(document.Geometry().RenderParams().vertical, 22.3);
  EXPECT_DOUBLE_EQ(document.Geometry().RenderParams().horizontal, -12.7);
  EXPECT_DOUBLE_EQ(document.Geometry().RenderParams().scale, 100.0);
  EXPECT_FALSE(document.Geometry().RenderParams().constrain_crop);
}

TEST(EditorPipelineCommandServiceTest, RejectedTransformLeavesDocumentUnchanged) {
  auto document = CreateDefaultPipelineDocument();
  document.Geometry().SetCropRect({0.0f, 0.0f, 1.0f, kGeometryMinNormalizedSize});
  const EditorParameterTarget target{.owner_kind = EditorParameterOwnerKind::Document,
                                     .field_key  = "geometry_transform"};
  const auto                  before = document.ToJson();
  std::string                 error;
  EXPECT_FALSE(ApplyEditorParameterPatch(document, target, {{"scale", 50.0}}, &error, {1200, 800}));
  EXPECT_NE(error.find("empty constrained crop frame"), std::string::npos) << error;
  EXPECT_EQ(document.ToJson(), before);
  EXPECT_FALSE(
      ApplyEditorParameterPatch(document, target, {{"scale", 49.99}}, &error, {1200, 800}));
  EXPECT_NE(error.find("scale"), std::string::npos) << error;
  EXPECT_EQ(document.ToJson(), before);
  EXPECT_FALSE(ApplyEditorParameterPatch(document, target, {{"vertical", 25.0}}, &error));
  EXPECT_NE(error.find("source image dimensions"), std::string::npos) << error;
  EXPECT_EQ(document.ToJson(), before);
}

TEST(EditorPipelineCommandServiceTest, StoredGeometryWithLegacyExpandToFitStillReplays) {
  // History stored before the crop-frame semantics carries expand_to_fit.
  auto                  document = CreateDefaultPipelineDocument();
  EditorParameterTarget target;
  target.owner_kind = EditorParameterOwnerKind::Document;
  target.field_key  = "crop_rotate";
  std::string error;
  ASSERT_TRUE(ApplyEditorParameterPatch(document, target,
                                        {{"crop_rect", {0.1, 0.1, 0.5, 0.5}},
                                         {"rotation_degrees", 4.0},
                                         {"expand_to_fit", true}},
                                        &error))
      << error;
  EXPECT_FLOAT_EQ(document.Geometry().RotationDegrees(), 4.0f);
  EXPECT_FALSE(document.Geometry().ToJson().contains("expand_to_fit"));
}

TEST(EditorPipelineCommandServiceTest, GeometryModelJsonRoundTripsAspectAndIgnoresLegacyKeys) {
  ImageGeometryModel  model;
  ImageGeometryUpdate update;
  update.crop_rect        = NormalizedRect{-0.05f, 0.1f, 0.9f, 0.4f};
  update.rotation_degrees = 12.0f;
  update.aspect_preset    = std::string("ratio_16_9");
  update.aspect_ratio     = CropAspectRatio{16.0f, 9.0f};
  model.ApplyUpdate(update);

  const auto restored = ImageGeometryModel::FromJson(model.ToJson());
  EXPECT_FLOAT_EQ(restored.CropRect().x, -0.05f);
  EXPECT_FLOAT_EQ(restored.RotationDegrees(), 12.0f);
  EXPECT_EQ(restored.AspectPreset(), "ratio_16_9");
  EXPECT_EQ(restored.AspectRatio(), (CropAspectRatio{16.0f, 9.0f}));

  // A model stored by an earlier version has no aspect fields and an expand_to_fit key.
  const auto legacy = ImageGeometryModel::FromJson(
      {{"crop_rect", {0.0, 0.0, 1.0, 1.0}}, {"rotation_degrees", 2.0}, {"expand_to_fit", true}});
  EXPECT_EQ(legacy.AspectPreset(), ImageGeometryModel::kFreeAspectPreset);
  EXPECT_EQ(legacy.AspectRatio(), CropAspectRatio{});
  EXPECT_FALSE(legacy.ToJson().contains("expand_to_fit"));
}

TEST(EditorPipelineCommandServiceTest, GeometryAndDevelopRejectInvalidValuesBeforeAnyWrite) {
  auto                  document = CreateDefaultPipelineDocument();
  const auto            before   = document.ToJson();
  std::string           error;
  EditorParameterTarget geometry;
  geometry.owner_kind = EditorParameterOwnerKind::Document;
  geometry.field_key  = "crop_rotate";
  EXPECT_FALSE(ApplyEditorParameterPatch(
      document, geometry, {{"crop_rect", {0, 0, 1, "bad"}}, {"rotation_degrees", 30}}, &error));
  EditorParameterTarget develop;
  develop.owner_kind = EditorParameterOwnerKind::Develop;
  develop.node_id    = NodeId{"develop"};
  develop.field_key  = "raw_decode";
  EXPECT_FALSE(ApplyEditorParameterPatch(
      document, develop, {{"demosaic_method", "test"}, {"user_wb", "bad"}}, &error));
  EXPECT_EQ(document.ToJson(), before);
}

TEST(EditorPipelineCommandServiceTest,
     SettledExposurePatchWritesPrimaryGradeDocumentNotOnlyStages) {
  auto        document = CreateDefaultPipelineDocument();
  const auto  before   = CanonicalPipelineDocumentJson(document);
  std::string error;
  ASSERT_TRUE(ApplyEditorParameterPatch(document, test::ColorGradeFieldTarget("exposure"),
                                          {{"exposure_ev", 2.25}}, &error))
      << error;
  nlohmann::json json;
  ASSERT_TRUE(
      ReadEditorParameterJson(document, test::ColorGradeFieldTarget("exposure"), &json, &error))
      << error;
  EXPECT_FLOAT_EQ(json.at("exposure_ev").get<float>(), 2.25f);
  EXPECT_NE(CanonicalPipelineDocumentJson(document), before);
}

TEST(EditorPipelineCommandServiceTest, IncompleteTargetIsRejectedWithoutMutation) {
  auto                  document = CreateDefaultPipelineDocument();
  const auto            before   = CanonicalPipelineDocumentJson(document);
  EditorParameterTarget target;
  target.field_key = "exposure";
  std::string error;
  EXPECT_FALSE(ApplyEditorParameterPatch(document, target, {{"exposure_ev", 3.0}}, &error));
  EXPECT_EQ(error, "Editor parameter target requires owner_kind");
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), before);

  auto missing_node    = test::ColorGradeFieldTarget("exposure");
  missing_node.node_id = NodeId{};
  EXPECT_FALSE(ApplyEditorParameterPatch(document, missing_node, {{"exposure_ev", 3.0}}, &error));
  EXPECT_EQ(error, "Editor parameter target requires node_id");
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), before);
}

TEST(EditorPipelineCommandServiceTest, MaskTargetWriteIsRejected) {
  auto                  document = CreateDefaultPipelineDocument();
  const auto            before   = CanonicalPipelineDocumentJson(document);
  EditorParameterTarget target;
  target.owner_kind             = EditorParameterOwnerKind::ColorGradeMask;
  target.node_id                = NodeId{"grade.primary"};
  target.adjustment_instance_id = AdjustmentInstanceId{"grade.primary.exposure"};
  target.mask_id                = "mask.1";
  target.field_key              = "exposure";
  std::string error;
  EXPECT_FALSE(ApplyEditorParameterPatch(document, target, {{"exposure_ev", 3.0}}, &error));
  EXPECT_EQ(error, "Mask parameter targets are rejected until NM3");
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), before);
}

TEST(EditorPipelineCommandServiceTest, EachAldrtFieldWriteChangesOneJsonKey) {
  // Each ALDRT value is its own editor field (ALDRT plan, phase AL3). A write of one field targets
  // the document DRT, changes one key of params.aldrt, and reads back as {"<key>": value}.
  for (const auto& aldrt : kAldrtFields) {
    SCOPED_TRACE(std::string{aldrt.field_key});
    auto        document = CreateDefaultPipelineDocument();
    std::string error;
    const auto  target =
        CompleteCurrentPanelParameterTarget(document, std::string{aldrt.field_key}, &error);
    ASSERT_TRUE(target.has_value()) << error;
    EXPECT_EQ(target->owner_kind, EditorParameterOwnerKind::DrtPost);
    EXPECT_EQ(target->node_id, document.Drt()->Id());
    EXPECT_TRUE(target->adjustment_instance_id.Empty());

    const auto        before = document.Drt()->Params().ToJson();
    const auto&       spec   = AldrtFieldSpecOf(aldrt.aldrt_field);
    const std::string key{spec.key};
    ASSERT_NE(spec.minimum, spec.default_value);
    ASSERT_TRUE(ApplyEditorParameterPatch(document, *target, {{key, spec.minimum}}, &error))
        << error;
    // A new DRT writes the roll-off, which differs from its stored default.
    auto expected_aldrt = before.at("aldrt");
    expected_aldrt[key] = spec.minimum;
    auto after          = document.Drt()->Params().ToJson();
    ASSERT_TRUE(after.contains("aldrt"));
    EXPECT_EQ(after.at("aldrt"), expected_aldrt);
    after["aldrt"] = before.at("aldrt");
    EXPECT_EQ(after, before);

    nlohmann::json read;
    ASSERT_TRUE(ReadEditorParameterJson(document, *target, &read, &error)) << error;
    EXPECT_EQ(read, (nlohmann::json{{key, spec.minimum}}));
    // The default value writes the bytes of before again.
    ASSERT_TRUE(ApplyEditorParameterPatch(document, *target, {{key, spec.default_value}}, &error))
        << error;
    EXPECT_EQ(document.Drt()->Params().ToJson(), before);
  }
}

TEST(EditorPipelineCommandServiceTest, CompleteCurrentPanelRoutesClarityToDrtPost) {
  auto        document = CreateDefaultPipelineDocument();
  std::string error;
  const auto  target = CompleteCurrentPanelParameterTarget(document, "clarity", &error);
  ASSERT_TRUE(target.has_value()) << error;
  EXPECT_EQ(target->owner_kind, EditorParameterOwnerKind::DrtPost);
  EXPECT_EQ(target->node_id, NodeId{"drt"});
  EXPECT_EQ(target->adjustment_instance_id, AdjustmentInstanceId{"drt.clarity"});
  EXPECT_EQ(target->field_key, "clarity");

  const auto exposure = CompleteCurrentPanelParameterTarget(document, "exposure", &error);
  ASSERT_TRUE(exposure.has_value()) << error;
  EXPECT_EQ(exposure->owner_kind, EditorParameterOwnerKind::ColorGrade);
  EXPECT_EQ(exposure->node_id, NodeId{"grade.primary"});
}

TEST(EditorPipelineCommandServiceTest, PublishClarityWritesDrtModelAndRejectsGradeOwner) {
  auto        document = CreateDefaultPipelineDocument();
  std::string error;
  ASSERT_TRUE(ApplyEditorParameterPatch(document, test::DrtPostFieldTarget("clarity"),
                                          {{"clarity", 40.0}}, &error))
      << error;
  nlohmann::json json;
  ASSERT_TRUE(ReadEditorParameterJson(document, test::DrtPostFieldTarget("clarity"), &json, &error))
      << error;
  EXPECT_FLOAT_EQ(json.at("clarity").get<float>(), 40.0f);
  const auto* drt_clarity =
      dynamic_cast<const ClarityModel*>(document.Drt()->FindAdjustmentByType(type_ids::Clarity()));
  ASSERT_NE(drt_clarity, nullptr);
  EXPECT_FLOAT_EQ(drt_clarity->Value(), 40.0f);
  EXPECT_EQ(document.PrimaryGrade()->FindAdjustmentByType(type_ids::Clarity()), nullptr);

  const auto before = CanonicalPipelineDocumentJson(document);
  EXPECT_FALSE(ApplyEditorParameterPatch(document, test::ColorGradeFieldTarget("clarity"),
                                           {{"clarity", 12.0}}, &error));
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), before);
}

TEST(EditorPipelineCommandServiceTest, MissingAdjustmentInstanceLeavesDocumentUnchanged) {
  auto       document           = CreateDefaultPipelineDocument();
  const auto before             = CanonicalPipelineDocumentJson(document);
  auto       target             = test::ColorGradeFieldTarget("exposure");
  target.adjustment_instance_id = AdjustmentInstanceId{"grade.primary.missing"};
  std::string error;
  EXPECT_FALSE(ApplyEditorParameterPatch(document, target, {{"exposure_ev", 3.0}}, &error));
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), before);
}

}  // namespace
}  // namespace alcedo
