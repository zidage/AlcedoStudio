//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/document_transfer.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>
#include <variant>

#include "app/adjustment_transfer_package_builder.hpp"
#include "app/adjustment_transfer_service.hpp"
#include "app/document_transfer_planner.hpp"
#include "app/editor_parameter_write.hpp"
#include "app/editor_pipeline_command_service.hpp"
#include "app/pipeline_history_applier.hpp"
#include "edit/geometry/types.hpp"
#include "edit/graph/adjustment_ownership.hpp"
#include "edit/graph/aldrt_params.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/film_format.hpp"
#include "edit/graph/graph_ids.hpp"
#include "edit/graph/image_geometry_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_commands.hpp"
#include "edit/history/commit_graph.hpp"
#include "edit/history/pipeline_edit_batch.hpp"
#include "edit/history/pipeline_history_format.hpp"
#ifdef ALCEDO_ENABLE_BRUSH_MASK
#include "edit/mask/brush_stroke.hpp"
#include "edit/mask/mask_asset.hpp"
#endif
#include "edit/mask/mask_id.hpp"
#include "edit/mask/mask_model.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/lmt_model.hpp"
#include "edit/operators/models/operator_type_id.hpp"
#include "edit/runtime/grade_lut.hpp"
#include "edit/runtime/lut_resource_resolver.hpp"
#include "grade_owned_mask_support.hpp"
#include "json.hpp"
#include "support/document_transfer_test_support.hpp"
#include "support/editor_parameter_target_test.hpp"
#include "support/stored_open_drt_params.hpp"
#include "support/test_temp_directory.hpp"

namespace alcedo {
namespace {

auto CollectIds(const TransferColorGradeValue& grade) -> std::set<std::string> {
  std::set<std::string> ids;
  ids.insert(std::string{grade.source_node_id.Value()});
  for (const auto& adjustment : grade.adjustments) {
    ids.insert(std::string{adjustment.source_id.Value()});
  }
  if (grade.masks.has_value()) {
    for (const auto& mask : *grade.masks) {
      ids.insert(std::string{mask.id.Value()});
#ifdef ALCEDO_ENABLE_BRUSH_MASK
      if (const auto* brush = std::get_if<BrushMaskSource>(&mask.source)) {
        for (const auto& stroke : brush->strokes) {
          ids.insert(std::string{stroke.id.Value()});
        }
      }
#endif
    }
  }
  return ids;
}

auto JsonKeys(const nlohmann::json& json, std::set<std::string>* keys) -> void {
  if (json.is_object()) {
    for (const auto& [key, value] : json.items()) {
      keys->insert(key);
      JsonKeys(value, keys);
    }
    return;
  }
  if (json.is_array()) {
    for (const auto& item : json) {
      JsonKeys(item, keys);
    }
  }
}

TEST(DocumentTransferTest, CaptureIncludesDevelopFieldsAndGeometryButNotHistory) {
  auto document = test::DocumentWithExposureEv(2.25);
  document.Geometry().SetRotationDegrees(15.0f);
  const auto package = CaptureDocumentTransfer(document);
  const auto json    = ExportDocumentTransfer(package);
  EXPECT_FALSE(json.contains("operators"));
  ASSERT_TRUE(json.contains("develop"));
  const auto& develop = json.at("develop");
  for (const char* field : {"raw_decode", "color_temp", "lens_calib", "geometry"}) {
    EXPECT_TRUE(develop.contains(field)) << field;
  }
  EXPECT_FLOAT_EQ(develop.at("geometry").at("rotation_degrees").get<float>(), 15.0f);
  EXPECT_FALSE(json.contains("root_id"));
  EXPECT_FALSE(json.contains("version"));
  EXPECT_EQ(json.at("schema").get<std::string>(), std::string{kAdjustmentTransferSchema});
  EXPECT_EQ(json.at("document_format_version").get<std::uint32_t>(),
            kPipelineDocumentFormatVersion);
  ASSERT_FALSE(package.color_grades_.empty());
  EXPECT_EQ(package.color_grades_.front().source_node_id, NodeId{"grade.primary"});
}

TEST(DocumentTransferTest, ImportRejectsOperatorListPackages) {
  const nlohmann::json json = {{"operators", nlohmann::json::array({nlohmann::json::object()})},
                               {"schema", std::string{kAdjustmentTransferSchema}}};
  EXPECT_THROW((void)ImportDocumentTransfer(json), std::runtime_error);
}

TEST(DocumentTransferTest, ExportImportRoundTripPreservesFingerprint) {
  const auto original = CaptureDocumentTransfer(test::DocumentWithExposureEv(0.25));
  const auto exported = ExportDocumentTransfer(original);
  const auto imported = ImportDocumentTransfer(exported);
  EXPECT_EQ(imported.fingerprint_, original.fingerprint_);
  EXPECT_EQ(ExportDocumentTransfer(imported).dump(), exported.dump());
}

TEST(DocumentTransferTest, TransformTransferRestoresAcceptedCropAndCanBeUndone) {
  auto source = CreateDefaultPipelineDocument();
  source.Geometry().ApplyResolvedUpdate({.horizontal = -33.5, .scale = 68.0, .offset_x = 12.3},
                                        {1200, 800});
  const auto package =
      ImportDocumentTransfer(ExportDocumentTransfer(CaptureDocumentTransfer(source)));
  EXPECT_EQ(package.document_format_version_, kPipelineDocumentFormatVersion);
  ASSERT_TRUE(package.develop_.geometry);
  EXPECT_EQ(*package.develop_.geometry, source.Geometry().ToJson());

  auto target = CreateDefaultPipelineDocument();
  target.Geometry().ApplyResolvedUpdate({.vertical = 17.25, .constrain_crop = false}, {1200, 800});
  const auto                     before = target.Geometry().ToJson();
  CountingTransferIdentitySource identities;
  DocumentTransferPasteOptions   options;
  options.identity_source = &identities;
  const auto  paste       = DocumentTransferPlanner::Plan(package, target, options);
  std::string error;
  ASSERT_TRUE(
      ApplyPipelineEditBatch(target, paste.batch, PipelineEditApplyDirection::Forward, &error))
      << error;
  EXPECT_EQ(target.Geometry().ToJson(), source.Geometry().ToJson());
  ASSERT_TRUE(
      ApplyPipelineEditBatch(target, paste.batch, PipelineEditApplyDirection::Inverse, &error))
      << error;
  EXPECT_EQ(target.Geometry().ToJson(), before);
}

TEST(DocumentTransferTest, CropOnlyTransferRestoresIdentityManualTransforms) {
  const auto defaults                         = CreateDefaultPipelineDocument();
  auto       legacy_json                      = defaults.ToJson();
  legacy_json["format_version"]               = kCropRotateDocumentFormatVersion;
  legacy_json["geometry"]                     = defaults.Geometry().ToJson(false);
  legacy_json["geometry"]["rotation_degrees"] = 12.5;
  const auto source                           = PipelineDocument::FromJson(legacy_json);
  const auto encoded = ExportDocumentTransfer(CaptureDocumentTransfer(source));
  const auto package = ImportDocumentTransfer(encoded);
  EXPECT_EQ(ExportDocumentTransfer(package), encoded);
  EXPECT_EQ(package.document_format_version_, kCropRotateDocumentFormatVersion);

  auto target = CreateDefaultPipelineDocument();
  target.Geometry().ApplyResolvedUpdate({.horizontal = -20.0}, {1200, 800});
  const auto  paste = DocumentTransferPlanner::Plan(package, target, {});
  std::string error;
  ASSERT_TRUE(
      ApplyPipelineEditBatch(target, paste.batch, PipelineEditApplyDirection::Forward, &error))
      << error;
  EXPECT_FALSE(target.Geometry().HasManualTransformSettings());
  EXPECT_FLOAT_EQ(target.Geometry().RotationDegrees(), 12.5f);
}

TEST(DocumentTransferTest, ImportRejectsFutureAndOutOfRangeDocumentVersion) {
  auto encoded = ExportDocumentTransfer(test::MakeDefaultDocumentTransferPackage());
  encoded.erase("fingerprint");  // The revision check must also protect packages without a hash.
  constexpr std::uint64_t version = kPipelineDocumentFormatVersion;
  for (const auto invalid_version : {version + 1, version + (std::uint64_t{1} << 32)}) {
    SCOPED_TRACE(invalid_version);
    encoded["document_format_version"] = invalid_version;
    EXPECT_THROW((void)AdjustmentTransferService::ImportPackage(encoded), std::runtime_error);
  }
}

TEST(DocumentTransferTest, TransferRejectsUnsupportedDocumentWithoutApplyingChanges) {
  auto package                     = test::MakeExposureTransferPackage(1.5);
  package.document_format_version_ = kPipelineDocumentFormatVersion + 1;
  const auto target                = CreateDefaultPipelineDocument();
  const auto target_bytes          = target.ToJson().dump();
  auto       graph                 = CommitGraph::CreateEmpty(1);
  const auto version_id            = graph.GetActiveVersionId();

  const auto result =
      AdjustmentTransferService::PasteAsRootRelativeVersion(graph, target, package, "Rejected");
  EXPECT_FALSE(result.pasted);
  EXPECT_EQ(result.error, "unsupported transfer document_format_version");
  EXPECT_EQ(graph.GetActiveVersionId(), version_id);
  EXPECT_EQ(graph.GetAllVersionRefs().size(), 1u);
  EXPECT_FALSE(graph.GetActiveVersionRef().head_commit_hash.has_value());
  EXPECT_EQ(graph.CommitCount(), 0u);
  EXPECT_EQ(target.ToJson().dump(), target_bytes);
}

TEST(DocumentTransferTest, ImportRejectsMissingOrInvalidProtectionAndDefaultIdentity) {
  auto document = test::DocumentWithExposureEv(0.25);
  grade_mask_test::AddRadialMask(document, MaskId{"mask.transfer"});
  auto encoded = ExportDocumentTransfer(CaptureDocumentTransfer(document));
  encoded.erase("fingerprint");
  const auto imported = ImportDocumentTransfer(encoded);
  EXPECT_EQ(imported.default_grade_id_, document.DefaultGradeId());
  EXPECT_TRUE(imported.color_grades_.front().deletion_protected);
  for (const bool mask_field : {false, true}) {
    auto  missing = encoded;
    auto& owner   = mask_field ? missing.at("color_grades").at(0).at("masks").at(0)
                               : missing.at("color_grades").at(0);
    owner.erase("deletion_protected");
    EXPECT_THROW((void)ImportDocumentTransfer(missing), std::runtime_error);
    owner["deletion_protected"] = "false";
    EXPECT_THROW((void)ImportDocumentTransfer(missing), std::runtime_error);
  }
  auto missing_identity = encoded;
  missing_identity.erase("default_grade_id");
  EXPECT_THROW((void)ImportDocumentTransfer(missing_identity), std::runtime_error);
  for (const auto& invalid : {nlohmann::json{7}, nlohmann::json("grade.absent"),
                              nlohmann::json("develop"), nlohmann::json("")}) {
    auto malformed                = encoded;
    malformed["default_grade_id"] = invalid;
    EXPECT_THROW((void)ImportDocumentTransfer(malformed), std::runtime_error);
  }
}

TEST(DocumentTransferTest, PasteAppliesDevelopFieldsAndGeometryButKeepsTargetCameraProfile) {
  auto target = CreateDefaultPipelineDocument();
  target.Geometry().SetRotationDegrees(27.0f);
  auto develop_payload                                 = target.Develop()->Params().Params();
  develop_payload.highlights_reconstruct               = false;
  develop_payload.demosaic_method                      = "AMaZE";
  develop_payload.lens_enabled                         = true;
  develop_payload.apply_tca                            = false;
  develop_payload.use_camera_wb                        = false;
  develop_payload.camera_profile.as_shot_neutral_valid = true;
  develop_payload.camera_profile.as_shot_neutral       = {0.5, 1.0, 0.75};
  develop_payload.camera_profile.cam_mul               = {0.9f, 1.0f, 1.1f};
  target.Develop()->Params().ReplaceParams(develop_payload);
  const auto develop_before  = target.Develop()->Params().ToJson();
  const auto geometry_before = target.Geometry().ToJson();

  auto       source          = test::DocumentWithExposureEv(-0.5);
  source.Geometry().SetRotationDegrees(90.0f);
  source.Geometry().RotateImageQuarterTurn(QuarterTurnDirection::Left, {750, 500});
  // The saved reciprocal of the fixed preset travels with the geometry.
  ImageGeometryUpdate source_aspect;
  source_aspect.aspect_preset = std::string("ratio_4_3_35mm");
  source_aspect.aspect_ratio  = CropAspectRatio{3.0f, 4.0f};
  source.Geometry().ApplyUpdate(source_aspect);
  auto source_develop                   = source.Develop()->Params().Params();
  source_develop.highlights_reconstruct = true;
  source_develop.demosaic_method        = "default";
  source.Develop()->Params().ReplaceParams(source_develop);
  const auto package =
      ImportDocumentTransfer(ExportDocumentTransfer(CaptureDocumentTransfer(source)));
  CountingTransferIdentitySource identity;
  DocumentTransferPasteOptions   options;
  options.identity_source = &identity;
  const auto  prepared    = DocumentTransferPlanner::Plan(package, target, options);
  auto        working     = ClonePipelineDocument(target);
  std::string error;
  ASSERT_TRUE(
      ApplyPipelineEditBatch(working, prepared.batch, PipelineEditApplyDirection::Forward, &error))
      << error;
  // RAW decode, white balance, lens correction, and geometry follow the source.
  const auto pasted_develop = working.Develop()->Params().ToJson();
  const auto source_json    = source.Develop()->Params().ToJson();
  for (const char* field : {"raw_decode", "color_temp", "lens_calib"}) {
    EXPECT_EQ(FieldOwnedParameterJson(field, pasted_develop).dump(),
              FieldOwnedParameterJson(field, source_json).dump())
        << field;
  }
  EXPECT_EQ(working.Geometry().ToJson().dump(), source.Geometry().ToJson().dump());
  EXPECT_EQ(working.Geometry().Orientation(), FrameOrientation::Rotate90Counterclockwise);
  EXPECT_EQ(working.FormatVersion(), kPipelineDocumentFormatVersion);
  EXPECT_EQ(working.Geometry().AspectRatio(), (CropAspectRatio{3.0f, 4.0f}));
  EXPECT_NE(working.Geometry().ToJson().dump(), geometry_before.dump());
  // The camera profile and as-shot white balance are target image data.
  EXPECT_EQ(pasted_develop.at("camera_profile").dump(), develop_before.at("camera_profile").dump());
  EXPECT_EQ(pasted_develop.at("as_shot_cct").dump(), develop_before.at("as_shot_cct").dump());
  EXPECT_EQ(pasted_develop.at("as_shot_tint").dump(), develop_before.at("as_shot_tint").dump());
  nlohmann::json exposure;
  ASSERT_TRUE(ReadEditorParameterJson(working, test::ColorGradeFieldTarget("exposure", "grade.t1"),
                                      &exposure, &error))
      << error;
  EXPECT_DOUBLE_EQ(exposure.at("exposure_ev").get<double>(), -0.5);
}

TEST(DocumentTransferTest, PasteWithoutDevelopItemsKeepsTargetDevelopAndGeometry) {
  auto target = CreateDefaultPipelineDocument();
  target.Geometry().SetRotationDegrees(27.0f);
  auto develop_payload            = target.Develop()->Params().Params();
  develop_payload.demosaic_method = "AMaZE";
  develop_payload.lens_enabled    = true;
  target.Develop()->Params().ReplaceParams(develop_payload);
  const auto develop_before  = target.Develop()->Params().ToJson();
  const auto geometry_before = target.Geometry().ToJson();

  auto source = test::DocumentWithExposureEv(-0.5);
  source.Geometry().SetRotationDegrees(90.0f);
  const auto* grade = source.PrimaryGrade();
  ASSERT_NE(grade, nullptr);
  const auto* exposure_id = grade->FindAdjustmentIdByType(type_ids::Exposure());
  ASSERT_NE(exposure_id, nullptr);
  AdjustmentTransferSelection selection;
  selection.nodes.push_back({grade->Id(), {{AdjustmentTransferItemKind::Adjustment, *exposure_id}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(source, selection);
  EXPECT_TRUE(package.develop_.Empty());

  const auto  prepared = DocumentTransferPlanner::Plan(package, target, {});
  auto        working  = ClonePipelineDocument(target);
  std::string error;
  ASSERT_TRUE(
      ApplyPipelineEditBatch(working, prepared.batch, PipelineEditApplyDirection::Forward, &error))
      << error;
  EXPECT_EQ(working.Develop()->Params().ToJson().dump(), develop_before.dump());
  EXPECT_EQ(working.Geometry().ToJson().dump(), geometry_before.dump());
}

TEST(DocumentTransferTest, DevelopOnlyPasteKeepsTargetRootGradesAndChangesSelectedFields) {
  auto       target = test::DocumentWithExposureEv(1.0);
  const auto grades_before =
      ExportDocumentTransfer(CaptureDocumentTransfer(target)).at("color_grades");

  auto source                    = CreateDefaultPipelineDocument();
  auto payload                   = source.Develop()->Params().Params();
  payload.wb_mode                = "custom";
  payload.custom_cct             = 4200.0f;
  payload.custom_tint            = 12.0f;
  payload.highlights_reconstruct = !payload.highlights_reconstruct;
  source.Develop()->Params().ReplaceParams(payload);
  source.Geometry().SetRotationDegrees(-4.5f);
  AdjustmentTransferSelection selection;
  selection.nodes.push_back({source.Develop()->Id(),
                             {{AdjustmentTransferItemKind::WhiteBalance, std::nullopt},
                              {AdjustmentTransferItemKind::Geometry, std::nullopt}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(source, selection);
  ASSERT_TRUE(package.color_grades_.empty());
  ASSERT_TRUE(package.develop_.color_temp.has_value());
  ASSERT_TRUE(package.develop_.geometry.has_value());
  EXPECT_FALSE(package.develop_.raw_decode.has_value());
  EXPECT_FALSE(package.develop_.lens_calib.has_value());

  const auto  prepared = DocumentTransferPlanner::Plan(package, target, {});
  auto        working  = ClonePipelineDocument(target);
  std::string error;
  ASSERT_TRUE(
      ApplyPipelineEditBatch(working, prepared.batch, PipelineEditApplyDirection::Forward, &error))
      << error;
  const auto develop = working.Develop()->Params().Params();
  EXPECT_EQ(develop.wb_mode, "custom");
  EXPECT_FLOAT_EQ(develop.custom_cct, 4200.0f);
  EXPECT_FLOAT_EQ(develop.custom_tint, 12.0f);
  // RAW Decode was not selected: the target keeps its highlight reconstruction.
  EXPECT_EQ(develop.highlights_reconstruct,
            target.Develop()->Params().Params().highlights_reconstruct);
  EXPECT_FLOAT_EQ(working.Geometry().RotationDegrees(), -4.5f);
  EXPECT_EQ(ExportDocumentTransfer(CaptureDocumentTransfer(working)).at("color_grades").dump(),
            grades_before.dump());
}

TEST(DocumentTransferTest, ImportRejectsDevelopFieldCarryingImportBoundData) {
  auto json = ExportDocumentTransfer(CaptureDocumentTransfer(test::DocumentWithExposureEv(0.5)));
  json.erase("fingerprint");
  EXPECT_NO_THROW((void)ImportDocumentTransfer(json));

  auto with_profile = json;
  with_profile.at("develop").at("raw_decode")["camera_profile"] = nlohmann::json::object();
  EXPECT_THROW((void)ImportDocumentTransfer(with_profile), std::runtime_error);

  auto with_as_shot = json;
  with_as_shot.at("develop").at("color_temp")["as_shot_cct"] = 5000.0;
  EXPECT_THROW((void)ImportDocumentTransfer(with_as_shot), std::runtime_error);

  auto invalid_geometry = json;
  invalid_geometry.at("develop").at("geometry")["crop_rect"] = "full";
  EXPECT_THROW((void)ImportDocumentTransfer(invalid_geometry), std::runtime_error);

  auto missing_develop = json;
  missing_develop.erase("develop");
  EXPECT_THROW((void)ImportDocumentTransfer(missing_develop), std::runtime_error);
}

TEST(DocumentTransferTest, LegacyGeometryImportsAsIdentityAndRejectsAnOrientationField) {
  const auto defaults = CreateDefaultPipelineDocument();
  auto       stored   = defaults.ToJson();
  stored["format_version"] = kCropRotateDocumentFormatVersion;
  stored["geometry"]       = defaults.Geometry().ToJson(false);
  auto serialized =
      ExportDocumentTransfer(CaptureDocumentTransfer(PipelineDocument::FromJson(stored)));
  serialized.erase("fingerprint");
  auto& geometry = serialized.at("develop").at("geometry");
  const auto legacy = ImportDocumentTransfer(serialized);
  EXPECT_FALSE(ExportDocumentTransfer(legacy).at("develop").at("geometry").contains("orientation"));

  auto target = CreateDefaultPipelineDocument();
  target.Geometry().RotateImageQuarterTurn(QuarterTurnDirection::Right, {750, 500});
  const auto  prepared = DocumentTransferPlanner::Plan(legacy, target, {});
  std::string error;
  ASSERT_TRUE(
      ApplyPipelineEditBatch(target, prepared.batch, PipelineEditApplyDirection::Forward, &error))
      << error;
  EXPECT_EQ(target.Geometry().Orientation(), FrameOrientation::Identity);
  geometry["orientation"] = "rotate_90_cw";
  EXPECT_THROW((void)ImportDocumentTransfer(serialized), std::runtime_error);
  serialized["document_format_version"] = kOrientationDocumentFormatVersion;
  geometry["orientation"]               = "unknown_turn";
  EXPECT_THROW((void)ImportDocumentTransfer(serialized), std::runtime_error);
}

TEST(DocumentTransferTest, OriginalCropTransferKeepsTheAcceptedFrameAndRatio) {
  auto source = CreateDefaultPipelineDocument();
  source.ApplyGeometryUpdate({.crop_rect               = NormalizedRect{0.125f, 0.25f, 0.5f, 0.5f},
                              .aspect_preset           = "original",
                              .aspect_ratio            = CropAspectRatio{3.0f, 2.0f},
                              .orientation             = FrameOrientation::Rotate90Clockwise,
                              .document_format_version = kOriginalCropDocumentFormatVersion});
  auto        json     = ExportDocumentTransfer(CaptureDocumentTransfer(source));
  const auto  package  = ImportDocumentTransfer(json);
  auto        target   = CreateDefaultPipelineDocument();
  const auto  prepared = DocumentTransferPlanner::Plan(package, target, {});
  std::string error;
  ASSERT_TRUE(
      ApplyPipelineEditBatch(target, prepared.batch, PipelineEditApplyDirection::Forward, &error))
      << error;
  EXPECT_EQ(target.Geometry().ToJson(), source.Geometry().ToJson());
  EXPECT_EQ(target.FormatVersion(), kOriginalCropDocumentFormatVersion);

  json.erase("fingerprint");
  json["document_format_version"] = kEffectiveCropAspectDocumentFormatVersion;
  EXPECT_THROW((void)ImportDocumentTransfer(json), std::runtime_error);
}

TEST(DocumentTransferTest, PasteRemapsEveryNodeAdjustmentAndMaskId) {
  auto             source = test::DocumentWithExposureEv(0.75);
  RadialMaskSource radial;
  radial.major_radius = 0.3f;
  radial.minor_radius = 0.2f;
  grade_mask_test::AddRadialMask(source, MaskId{"mask.radial"}, radial);
  const auto            package = CaptureDocumentTransfer(source);
  std::set<std::string> source_ids;
  for (const auto& grade : package.color_grades_) {
    const auto ids = CollectIds(grade);
    source_ids.insert(ids.begin(), ids.end());
  }
  EXPECT_EQ(source_ids.count("mask.radial"), 1u);

  auto                           target = CreateDefaultPipelineDocument();
  CountingTransferIdentitySource identity;
  DocumentTransferPasteOptions   options;
  options.identity_source = &identity;
  const auto prepared     = DocumentTransferPlanner::Plan(package, target, options);
  ASSERT_FALSE(prepared.package.color_grades_.empty());
  std::set<std::string> imported;
  for (const auto& grade : prepared.package.color_grades_) {
    const auto ids = CollectIds(grade);
    imported.insert(ids.begin(), ids.end());
  }
  for (const auto& id : imported) {
    EXPECT_EQ(source_ids.count(id), 0u) << id;
    EXPECT_EQ(id.find("grade.primary"), std::string::npos) << id;
  }
  EXPECT_EQ(prepared.package.color_grades_.front().source_node_id, NodeId{"grade.t1"});
  ASSERT_TRUE(prepared.package.color_grades_.front().masks.has_value());
  ASSERT_FALSE(prepared.package.color_grades_.front().masks->empty());
  EXPECT_EQ(prepared.package.color_grades_.front().masks->front().id, MaskId{"mask.t1"});
  EXPECT_NE(
      std::get_if<RadialMaskSource>(&prepared.package.color_grades_.front().masks->front().source),
      nullptr);

  auto        working = ClonePipelineDocument(target);
  std::string error;
  ASSERT_TRUE(
      ApplyPipelineEditBatch(working, prepared.batch, PipelineEditApplyDirection::Forward, &error))
      << error;
  const auto* pasted = working.Graph().FindNode(NodeId{"grade.t1"});
  ASSERT_NE(pasted, nullptr);
  const auto* grade = dynamic_cast<const ColorGradeNodeModel*>(pasted);
  ASSERT_NE(grade, nullptr);
  const auto* mask = grade->FindMask(MaskId{"mask.t1"});
  ASSERT_NE(mask, nullptr);
  const auto* pasted_radial = std::get_if<RadialMaskSource>(&mask->source);
  ASSERT_NE(pasted_radial, nullptr);
  EXPECT_FLOAT_EQ(pasted_radial->major_radius, 0.3f);
  EXPECT_FLOAT_EQ(pasted_radial->minor_radius, 0.2f);
}

TEST(DocumentTransferTest, PasteCarriesMaskLuminanceAndHueRanges) {
  auto source = CreateDefaultPipelineDocument();
  grade_mask_test::AddRadialMask(source, MaskId{"mask.radial"});
  const LuminanceRangeModel luminance{0.25f, 0.75f, 0.05f};
  const ColorRangeModel     hue{330.0f, 30.0f, 12.0f};
  source.PrimaryGrade()->SetMaskLuminanceRange(MaskId{"mask.radial"}, luminance);
  source.PrimaryGrade()->SetMaskColorRange(MaskId{"mask.radial"}, hue);
  const auto package =
      ImportDocumentTransfer(ExportDocumentTransfer(CaptureDocumentTransfer(source)));

  auto                           target = CreateDefaultPipelineDocument();
  CountingTransferIdentitySource identity;
  DocumentTransferPasteOptions   options;
  options.identity_source = &identity;
  const auto  prepared    = DocumentTransferPlanner::Plan(package, target, options);
  auto        working     = ClonePipelineDocument(target);
  std::string error;
  ASSERT_TRUE(
      ApplyPipelineEditBatch(working, prepared.batch, PipelineEditApplyDirection::Forward, &error))
      << error;
  const auto* grade =
      dynamic_cast<const ColorGradeNodeModel*>(working.Graph().FindNode(NodeId{"grade.t1"}));
  ASSERT_NE(grade, nullptr);
  const auto* mask = grade->FindMask(MaskId{"mask.t1"});
  ASSERT_NE(mask, nullptr);
  EXPECT_EQ(mask->luminance_range, luminance);
  EXPECT_EQ(mask->color_range, hue);
}

TEST(DocumentTransferTest, IdentityCollisionIsRejectedBeforeDocumentMutation) {
  auto                    source  = test::DocumentWithExposureEv(1.0);
  const auto              package = CaptureDocumentTransfer(source);
  auto                    target  = CreateDefaultPipelineDocument();
  const auto              before  = CanonicalPipelineDocumentJson(target);
  class CollidingIdentity final : public TransferIdentitySource {
   public:
    auto NextNodeId() -> NodeId override { return NodeId{"grade.primary"}; }
    auto NextAdjustmentInstanceId(const NodeId& node_id, const OperatorTypeId& type)
        -> AdjustmentInstanceId override {
      return MakeAdjustmentInstanceId(node_id, type);
    }
    auto NextMaskId() -> MaskId override { return MaskId{"mask.t1"}; }
#ifdef ALCEDO_ENABLE_BRUSH_MASK
    auto NextStrokeId() -> StrokeId override { return StrokeId{"stroke.t1"}; }
#endif
  } colliding;
  DocumentTransferPasteOptions options;
  options.identity_source = &colliding;
  EXPECT_THROW((void)DocumentTransferPlanner::Plan(package, target, options), std::runtime_error);
  EXPECT_EQ(CanonicalPipelineDocumentJson(target), before);
}

TEST(DocumentTransferTest, SelectedAdjustmentsAreTheOnlyValuesInTransferPackage) {
  auto        document = test::DocumentWithExposureEv(1.75);
  const auto* grade    = document.PrimaryGrade();
  ASSERT_NE(grade, nullptr);
  const auto* exposure_id = grade->FindAdjustmentIdByType(type_ids::Exposure());
  ASSERT_NE(exposure_id, nullptr);

  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {grade->Id(), {{AdjustmentTransferItemKind::Adjustment, *exposure_id}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(document, selection);

  ASSERT_EQ(package.color_grades_.size(), 1u);
  const auto& entry = package.color_grades_.front();
  EXPECT_EQ(entry.source_node_id, grade->Id());
  EXPECT_FALSE(entry.enabled.has_value());
  EXPECT_FALSE(entry.mix.has_value());
  EXPECT_FALSE(entry.masks.has_value());
  ASSERT_EQ(entry.adjustments.size(), 1u);
  EXPECT_EQ(entry.adjustments.front().source_id, *exposure_id);
  EXPECT_EQ(entry.adjustments.front().type, type_ids::Exposure());
  EXPECT_DOUBLE_EQ(entry.adjustments.front().params.at("exposure_ev").get<double>(), 1.75);
  EXPECT_TRUE(package.drt_post_.Empty());

  const auto encoded_grade = ExportDocumentTransfer(package).at("color_grades").at(0);
  EXPECT_FALSE(encoded_grade.contains("enabled"));
  EXPECT_FALSE(encoded_grade.contains("mix"));
  EXPECT_FALSE(encoded_grade.contains("masks"));
  EXPECT_EQ(encoded_grade.at("adjustments").size(), 1u);
}

TEST(DocumentTransferTest, ColorGradeSelectionKeepsSourceBackboneOrder) {
  auto document = CreateDefaultPipelineDocument();
  ASSERT_TRUE(AddCleanColorGrade(document, NodeId{"drt"}, NodeId{"grade.b"}).empty());
  ASSERT_TRUE(AddCleanColorGrade(document, NodeId{"drt"}, NodeId{"grade.c"}).empty());
  ASSERT_EQ(ColorGradesOnImageBackbone(document).size(), 3u);

  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {NodeId{"grade.c"}, {{AdjustmentTransferItemKind::NodeEnabled, std::nullopt}}});
  selection.nodes.push_back(
      {NodeId{"grade.primary"}, {{AdjustmentTransferItemKind::NodeEnabled, std::nullopt}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(document, selection);

  ASSERT_EQ(package.color_grades_.size(), 2u);
  EXPECT_EQ(package.color_grades_.at(0).source_node_id, NodeId{"grade.primary"});
  EXPECT_EQ(package.color_grades_.at(1).source_node_id, NodeId{"grade.c"});
}

TEST(DocumentTransferTest, MasksSelectionCopiesEveryOwnedMaskOrNoMask) {
  auto document = test::DocumentWithExposureEv(0.5);
  grade_mask_test::AddRadialMask(document, MaskId{"mask.first"});
  grade_mask_test::AddLinearGradientMask(document, MaskId{"mask.second"});
  const auto* grade = document.PrimaryGrade();
  ASSERT_NE(grade, nullptr);
  ASSERT_EQ(grade->MaskCount(), 2u);

  AdjustmentTransferSelection with_masks;
  with_masks.nodes.push_back({grade->Id(), {{AdjustmentTransferItemKind::Masks, std::nullopt}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(document, with_masks);
  ASSERT_EQ(package.color_grades_.size(), 1u);
  ASSERT_TRUE(package.color_grades_.front().masks.has_value());
  ASSERT_EQ(package.color_grades_.front().masks->size(), 2u);
  EXPECT_EQ(package.color_grades_.front().masks->at(0).id, MaskId{"mask.first"});
  EXPECT_EQ(package.color_grades_.front().masks->at(1).id, MaskId{"mask.second"});

  const auto* exposure_id = grade->FindAdjustmentIdByType(type_ids::Exposure());
  ASSERT_NE(exposure_id, nullptr);
  AdjustmentTransferSelection without_masks;
  without_masks.nodes.push_back(
      {grade->Id(), {{AdjustmentTransferItemKind::Adjustment, *exposure_id}}});
  const auto sparse = AdjustmentTransferPackageBuilder::Build(document, without_masks);
  ASSERT_EQ(sparse.color_grades_.size(), 1u);
  EXPECT_FALSE(sparse.color_grades_.front().masks.has_value());

  auto clean_document = CreateDefaultPipelineDocument();
  ASSERT_EQ(clean_document.PrimaryGrade()->MaskCount(), 0u);
  AdjustmentTransferSelection empty_masks;
  empty_masks.nodes.push_back(
      {clean_document.PrimaryGrade()->Id(), {{AdjustmentTransferItemKind::Masks, std::nullopt}}});
  EXPECT_THROW((void)AdjustmentTransferPackageBuilder::Build(clean_document, empty_masks),
               std::runtime_error);
}

TEST(DocumentTransferTest, PackageAllowsSameMaskIdAcrossDifferentGrades) {
  auto document = CreateDefaultPipelineDocument();
  ASSERT_TRUE(AddCleanColorGrade(document, NodeId{"drt"}, NodeId{"grade.b"}).empty());
  const auto backbone = ColorGradesOnImageBackbone(document);
  ASSERT_EQ(backbone.size(), 2u);
  auto* second = dynamic_cast<ColorGradeNodeModel*>(document.Graph().FindNode(NodeId{"grade.b"}));
  ASSERT_NE(second, nullptr);
  grade_mask_test::AddMask(*document.PrimaryGrade(),
                          grade_mask_test::MakeRadialMask(MaskId{"mask.radial.1"}));
  grade_mask_test::AddMask(*second, grade_mask_test::MakeRadialMask(MaskId{"mask.radial.1"}));

  const auto package =
      AdjustmentTransferPackageBuilder::Build(document, SelectAllTransferableItems(document));
  ASSERT_EQ(package.color_grades_.size(), 2u);
  for (const auto& grade : package.color_grades_) {
    ASSERT_TRUE(grade.masks.has_value());
    ASSERT_EQ(grade.masks->size(), 1u);
    EXPECT_EQ(grade.masks->front().id, MaskId{"mask.radial.1"});
  }

  const auto round_tripped = ImportDocumentTransfer(ExportDocumentTransfer(package));
  EXPECT_EQ(round_tripped.fingerprint_, package.fingerprint_);
}

TEST(DocumentTransferTest, DrtOnlySelectionCreatesNonEmptyTransferPackage) {
  auto        document = CreateDefaultPipelineDocument();
  const auto* drt      = document.Drt();
  ASSERT_NE(drt, nullptr);

  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {drt->Id(), {{AdjustmentTransferItemKind::DrtParameters, std::nullopt}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(document, selection);
  EXPECT_FALSE(package.Empty());
  EXPECT_TRUE(package.color_grades_.empty());
  EXPECT_TRUE(package.default_grade_id_.Empty());
  ASSERT_TRUE(package.drt_post_.params.has_value());
  EXPECT_TRUE(package.drt_post_.adjustments.empty());

  const auto round_tripped = ImportDocumentTransfer(ExportDocumentTransfer(package));
  EXPECT_EQ(round_tripped.fingerprint_, package.fingerprint_);
}

TEST(DocumentTransferTest, TransferPackageRejectsItemOwnedByAnotherNode) {
  auto document = CreateDefaultPipelineDocument();
  ASSERT_TRUE(AddCleanColorGrade(document, NodeId{"drt"}, NodeId{"grade.b"}).empty());
  const auto backbone = ColorGradesOnImageBackbone(document);
  ASSERT_EQ(backbone.size(), 2u);
  const auto* other_exposure = backbone.at(1)->FindAdjustmentIdByType(type_ids::Exposure());
  ASSERT_NE(other_exposure, nullptr);

  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {NodeId{"grade.primary"}, {{AdjustmentTransferItemKind::Adjustment, *other_exposure}}});
  EXPECT_THROW((void)AdjustmentTransferPackageBuilder::Build(document, selection),
               std::runtime_error);
}

TEST(DocumentTransferTest, TransferPackageFingerprintCoversFieldPresence) {
  auto        document = CreateDefaultPipelineDocument();
  const auto* grade    = document.PrimaryGrade();
  ASSERT_NE(grade, nullptr);
  const auto* exposure_id = grade->FindAdjustmentIdByType(type_ids::Exposure());
  ASSERT_NE(exposure_id, nullptr);

  AdjustmentTransferSelection sparse;
  sparse.nodes.push_back({grade->Id(), {{AdjustmentTransferItemKind::Adjustment, *exposure_id}}});
  AdjustmentTransferSelection with_enabled;
  with_enabled.nodes.push_back({grade->Id(),
                                {{AdjustmentTransferItemKind::Adjustment, *exposure_id},
                                 {AdjustmentTransferItemKind::NodeEnabled, std::nullopt}}});
  const auto sparse_package  = AdjustmentTransferPackageBuilder::Build(document, sparse);
  const auto enabled_package = AdjustmentTransferPackageBuilder::Build(document, with_enabled);
  ASSERT_FALSE(sparse_package.color_grades_.front().enabled.has_value());
  ASSERT_TRUE(enabled_package.color_grades_.front().enabled.has_value());
  EXPECT_EQ(*enabled_package.color_grades_.front().enabled, grade->Enabled());
  EXPECT_NE(sparse_package.fingerprint_, enabled_package.fingerprint_);

  const auto sparse_json  = ExportDocumentTransfer(sparse_package).at("color_grades").at(0);
  const auto enabled_json = ExportDocumentTransfer(enabled_package).at("color_grades").at(0);
  EXPECT_FALSE(sparse_json.contains("enabled"));
  ASSERT_TRUE(enabled_json.contains("enabled"));
  EXPECT_EQ(enabled_json.at("enabled").get<bool>(), grade->Enabled());
}

TEST(DocumentTransferTest, TransferPackageV5IsRejectedWithoutConversion) {
  const auto package = CaptureDocumentTransfer(test::DocumentWithExposureEv(0.5));
  auto       json    = ExportDocumentTransfer(package);
  json["schema"]     = "alcedo.adjustment_transfer.v5";
  try {
    (void)ImportDocumentTransfer(json);
    FAIL() << "v5 package was accepted";
  } catch (const std::runtime_error& e) {
    EXPECT_NE(std::string{e.what()}.find("schema"), std::string::npos) << e.what();
  }
}

TEST(DocumentTransferTest, TransferPackageCarriesOnlyOwnedDevelopKeysAndNoCaches) {
  auto document = test::DocumentWithLutPath("D:/cache/luts/example.cube");
  document.Geometry().SetRotationDegrees(33.0f);
  grade_mask_test::AddRadialMask(document, MaskId{"mask.full"});
  const auto            json = ExportDocumentTransfer(CaptureDocumentTransfer(document));

  std::set<std::string> actual_top;
  for (const auto& [key, value] : json.items()) {
    (void)value;
    actual_top.insert(key);
  }
  EXPECT_EQ(actual_top,
            (std::set<std::string>{"color_grades", "default_grade_id", "develop",
                                   "document_format_version", "drt_post", "fingerprint",
                                   "schema"}));
  // Color Wheel parameters have their own format version. History Version data belongs
  // to neither the package nor a Grade entry.
  for (const auto& grade : json.at("color_grades")) {
    EXPECT_FALSE(grade.contains("version"));
  }

  // The package and its sections omit history Versions. Model params can store format versions.
  EXPECT_FALSE(json.at("develop").contains("version"));
  EXPECT_FALSE(json.at("drt_post").contains("version"));
  for (const auto& grade : json.at("color_grades")) {
    EXPECT_FALSE(grade.contains("version")) << grade.at("id");
  }

  std::set<std::string> all_keys;
  JsonKeys(json, &all_keys);
  for (const char* banned :
       {"camera_profile", "as_shot_cct", "as_shot_tint", "cam_mul", "dng_profile_fingerprint",
        "history", "root_id", "operators", "cache", "ui_state"}) {
    EXPECT_EQ(all_keys.count(banned), 0u) << banned;
  }
}

TEST(DocumentTransferTest, TransferPackageBuildDoesNotMutateSourceDocument) {
  auto       document = test::DocumentWithExposureEv(0.5);
  const auto before   = CanonicalPipelineDocumentJson(document);
  (void)AdjustmentTransferPackageBuilder::Build(document, SelectAllTransferableItems(document));
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), before);

  AdjustmentTransferSelection bad;
  bad.nodes.push_back(
      {NodeId{"grade.absent"}, {{AdjustmentTransferItemKind::NodeEnabled, std::nullopt}}});
  EXPECT_THROW((void)AdjustmentTransferPackageBuilder::Build(document, bad), std::runtime_error);
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), before);
}

// ============================================================================
// NM10.2 selective paste planning
// ============================================================================

auto PlanSelectivePaste(const AdjustmentTransferPackage& package, const PipelineDocument& target)
    -> PreparedDocumentPaste {
  CountingTransferIdentitySource identity;
  DocumentTransferPasteOptions   options;
  options.identity_source = &identity;
  return DocumentTransferPlanner::Plan(package, target, options);
}

auto ApplyPasteToClone(const PreparedDocumentPaste& prepared, const PipelineDocument& target)
    -> PipelineDocument {
  auto        working = ClonePipelineDocument(target);
  std::string error;
  if (!ApplyPipelineEditBatch(working, prepared.batch, PipelineEditApplyDirection::Forward,
                              &error)) {
    throw std::runtime_error("ApplyPipelineEditBatch failed: " + error);
  }
  return working;
}

TEST(DocumentTransferTest, PartialGradePasteKeepsTargetDefaultGradeValuesForUnselectedItems) {
  auto  source = test::DocumentWithExposureEv(0.7);
  auto* grade  = source.PrimaryGrade();
  ASSERT_NE(grade, nullptr);
  grade->SetEnabled(false);
  grade->SetMix(0.4f);
  auto* contrast = grade->FindAdjustmentByType(type_ids::Contrast());
  ASSERT_NE(contrast, nullptr);
  contrast->LoadJson({{"contrast", 0.9}});
  const auto* exposure_id = grade->FindAdjustmentIdByType(type_ids::Exposure());
  ASSERT_NE(exposure_id, nullptr);

  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {grade->Id(), {{AdjustmentTransferItemKind::Adjustment, *exposure_id}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(source, selection);
  ASSERT_FALSE(package.color_grades_.front().enabled.has_value());
  ASSERT_FALSE(package.color_grades_.front().mix.has_value());
  ASSERT_EQ(package.color_grades_.front().adjustments.size(), 1u);

  // The target default Grade has the product Default look plus values that no factory gives.
  auto  target       = CreateDefaultPipelineDocument();
  auto* target_grade = target.PrimaryGrade();
  ASSERT_NE(target_grade, nullptr);
  target_grade->SetMix(0.8f);
  target_grade->FindAdjustmentByType(type_ids::Contrast())->LoadJson({{"contrast", 40.0}});
  const auto target_saturation =
      target_grade->FindAdjustmentByType(type_ids::Saturation())->ToJson().dump();
  ASSERT_EQ(target_grade->FindAdjustmentByType(type_ids::Saturation())
                ->ToJson()
                .at("saturation")
                .get<float>(),
            kDefaultPipelineSaturation);

  const auto  working = ApplyPasteToClone(PlanSelectivePaste(package, target), target);
  const auto* pasted =
      dynamic_cast<const ColorGradeNodeModel*>(working.Graph().FindNode(NodeId{"grade.t1"}));
  ASSERT_NE(pasted, nullptr);
  EXPECT_EQ(working.DefaultGradeId(), NodeId{"grade.t1"});
  // Unselected node values and adjustments keep the values of the target default Grade.
  EXPECT_TRUE(pasted->Enabled());
  EXPECT_FLOAT_EQ(pasted->Mix(), 0.8f);
  EXPECT_DOUBLE_EQ(
      pasted->FindAdjustmentByType(type_ids::Contrast())->ToJson().at("contrast").get<double>(),
      40.0);
  EXPECT_EQ(pasted->FindAdjustmentByType(type_ids::Saturation())->ToJson().dump(),
            target_saturation);
  // The selected adjustment has the source value.
  const auto* exposure = pasted->FindAdjustmentByType(type_ids::Exposure());
  ASSERT_NE(exposure, nullptr);
  EXPECT_FLOAT_EQ(exposure->ToJson().at("exposure_ev").get<float>(), 0.7f);
}

TEST(DocumentTransferTest, PartialPasteOfExtraGradeStartsFromCleanValues) {
  // The source default Grade is not selected, so the first selected Grade becomes the target
  // default and replaces the target default Grade. The second selected Grade has no target
  // counterpart and starts from clean values.
  auto source = CreateDefaultPipelineDocument();
  ASSERT_TRUE(AddCleanColorGrade(source, NodeId{"drt"}, NodeId{"grade.b"}).empty());
  ASSERT_TRUE(AddCleanColorGrade(source, NodeId{"drt"}, NodeId{"grade.c"}).empty());
  const auto* grade_b =
      dynamic_cast<ColorGradeNodeModel*>(source.Graph().FindNode(NodeId{"grade.b"}));
  auto* grade_c = dynamic_cast<ColorGradeNodeModel*>(source.Graph().FindNode(NodeId{"grade.c"}));
  ASSERT_NE(grade_b, nullptr);
  ASSERT_NE(grade_c, nullptr);
  grade_c->FindAdjustmentByType(type_ids::Exposure())->LoadJson({{"exposure_ev", 0.25}});

  AdjustmentTransferSelection selection;
  selection.nodes.push_back({grade_b->Id(),
                             {{AdjustmentTransferItemKind::Adjustment,
                               *grade_b->FindAdjustmentIdByType(type_ids::Exposure())}}});
  selection.nodes.push_back({grade_c->Id(),
                             {{AdjustmentTransferItemKind::Adjustment,
                               *grade_c->FindAdjustmentIdByType(type_ids::Exposure())}}});
  const auto  package = AdjustmentTransferPackageBuilder::Build(source, selection);

  const auto  target  = CreateDefaultPipelineDocument();
  const auto  working = ApplyPasteToClone(PlanSelectivePaste(package, target), target);
  const auto* first =
      dynamic_cast<const ColorGradeNodeModel*>(working.Graph().FindNode(NodeId{"grade.t1"}));
  const auto* second =
      dynamic_cast<const ColorGradeNodeModel*>(working.Graph().FindNode(NodeId{"grade.t2"}));
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(working.DefaultGradeId(), NodeId{"grade.t1"});
  // The default Grade keeps the Default look curve of the target (Film-like).
  EXPECT_EQ(first->FindAdjustmentByType(type_ids::Curve())->ToJson().dump(),
            target.PrimaryGrade()->FindAdjustmentByType(type_ids::Curve())->ToJson().dump());
  EXPECT_NE(first->FindAdjustmentByType(type_ids::Curve())->ToJson().dump(),
            second->FindAdjustmentByType(type_ids::Curve())->ToJson().dump());
  // The extra Grade has clean values except its selected exposure.
  const auto clean = ColorGradeNodeModel::MakeClean(NodeId{"grade.clean"});
  EXPECT_EQ(second->FindAdjustmentByType(type_ids::Contrast())->ToJson().dump(),
            clean->FindAdjustmentByType(type_ids::Contrast())->ToJson().dump());
  EXPECT_DOUBLE_EQ(
      second->FindAdjustmentByType(type_ids::Exposure())->ToJson().at("exposure_ev").get<double>(),
      0.25);
}

TEST(DocumentTransferTest, SelectedGradeSubsetKeepsSourceOrder) {
  auto source = CreateDefaultPipelineDocument();
  ASSERT_TRUE(AddCleanColorGrade(source, NodeId{"drt"}, NodeId{"grade.b"}).empty());
  ASSERT_TRUE(AddCleanColorGrade(source, NodeId{"drt"}, NodeId{"grade.c"}).empty());
  const auto backbone = ColorGradesOnImageBackbone(source);
  ASSERT_EQ(backbone.size(), 3u);
  const auto                  primary_name = backbone.at(0)->DisplayName();
  const auto                  c_name       = backbone.at(2)->DisplayName();

  // Selection order is reversed on purpose; backbone order decides the package order.
  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {NodeId{"grade.c"}, {{AdjustmentTransferItemKind::NodeEnabled, std::nullopt}}});
  selection.nodes.push_back(
      {NodeId{"grade.primary"}, {{AdjustmentTransferItemKind::NodeEnabled, std::nullopt}}});
  const auto package  = AdjustmentTransferPackageBuilder::Build(source, selection);
  const auto prepared = PlanSelectivePaste(package, CreateDefaultPipelineDocument());
  ASSERT_EQ(prepared.package.color_grades_.size(), 2u);
  EXPECT_EQ(prepared.package.color_grades_.at(0).source_node_id, NodeId{"grade.t1"});
  EXPECT_EQ(prepared.package.color_grades_.at(1).source_node_id, NodeId{"grade.t2"});
  EXPECT_EQ(prepared.package.color_grades_.at(0).display_name, primary_name);
  EXPECT_EQ(prepared.package.color_grades_.at(1).display_name, c_name);

  const auto working      = ApplyPasteToClone(prepared, CreateDefaultPipelineDocument());
  const auto pasted_chain = ColorGradesOnImageBackbone(working);
  ASSERT_EQ(pasted_chain.size(), 2u);
  EXPECT_EQ(pasted_chain.at(0)->Id(), NodeId{"grade.t1"});
  EXPECT_EQ(pasted_chain.at(1)->Id(), NodeId{"grade.t2"});
  EXPECT_EQ(pasted_chain.at(0)->DisplayName(), primary_name);
  EXPECT_EQ(pasted_chain.at(1)->DisplayName(), c_name);
}

TEST(DocumentTransferTest, MaskSetPasteRemapsAllMasksAsOneSelection) {
  auto source = test::DocumentWithExposureEv(0.5);
  grade_mask_test::AddRadialMask(source, MaskId{"mask.first"});
  grade_mask_test::AddLinearGradientMask(source, MaskId{"mask.second"});
  const auto* grade = source.PrimaryGrade();
  ASSERT_NE(grade, nullptr);
  ASSERT_EQ(grade->MaskCount(), 2u);

  AdjustmentTransferSelection selection;
  selection.nodes.push_back({grade->Id(), {{AdjustmentTransferItemKind::Masks, std::nullopt}}});
  const auto  package = AdjustmentTransferPackageBuilder::Build(source, selection);

  const auto  target  = CreateDefaultPipelineDocument();
  const auto  working = ApplyPasteToClone(PlanSelectivePaste(package, target), target);
  const auto* pasted =
      dynamic_cast<const ColorGradeNodeModel*>(working.Graph().FindNode(NodeId{"grade.t1"}));
  ASSERT_NE(pasted, nullptr);
  ASSERT_EQ(pasted->MaskCount(), 2u);
  EXPECT_EQ(pasted->Masks()[0].id, MaskId{"mask.t1"});
  EXPECT_EQ(pasted->Masks()[1].id, MaskId{"mask.t2"});
}

TEST(DocumentTransferTest, UncheckedMaskSetAddsNoMask) {
  auto source = test::DocumentWithExposureEv(0.5);
  grade_mask_test::AddRadialMask(source, MaskId{"mask.first"});
  grade_mask_test::AddLinearGradientMask(source, MaskId{"mask.second"});
  const auto* grade       = source.PrimaryGrade();
  const auto* exposure_id = grade->FindAdjustmentIdByType(type_ids::Exposure());
  ASSERT_NE(exposure_id, nullptr);

  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {grade->Id(), {{AdjustmentTransferItemKind::Adjustment, *exposure_id}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(source, selection);
  ASSERT_FALSE(package.color_grades_.front().masks.has_value());

  const auto  target  = CreateDefaultPipelineDocument();
  const auto  working = ApplyPasteToClone(PlanSelectivePaste(package, target), target);
  const auto* pasted =
      dynamic_cast<const ColorGradeNodeModel*>(working.Graph().FindNode(NodeId{"grade.t1"}));
  ASSERT_NE(pasted, nullptr);
  EXPECT_EQ(pasted->MaskCount(), 0u);
}

TEST(DocumentTransferTest, DrtOnlyPasteKeepsTargetRootGrades) {
  auto source = CreateDefaultPipelineDocument();
  ASSERT_TRUE(AddCleanColorGrade(source, NodeId{"drt"}, NodeId{"grade.b"}).empty());
  auto drt_payload           = source.Drt()->Params().Params();
  drt_payload.peak_luminance = 250.0f;
  source.Drt()->Params().ReplaceParams(drt_payload);
  const auto                  source_drt_json = source.Drt()->Params().ToJson();

  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {source.Drt()->Id(), {{AdjustmentTransferItemKind::DrtParameters, std::nullopt}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(source, selection);
  ASSERT_TRUE(package.color_grades_.empty());

  auto target = CreateDefaultPipelineDocument();
  ASSERT_TRUE(AddCleanColorGrade(target, NodeId{"drt"}, NodeId{"grade.extra"}).empty());
  std::vector<std::string> target_grade_ids;
  std::vector<std::string> target_grade_jsons;
  for (const auto* grade : ColorGradesOnImageBackbone(target)) {
    target_grade_ids.push_back(std::string{grade->Id().Value()});
    target_grade_jsons.push_back(grade->ToJson().dump());
  }
  const auto target_default = target.DefaultGradeId();

  const auto working        = ApplyPasteToClone(PlanSelectivePaste(package, target), target);
  const auto pasted_chain   = ColorGradesOnImageBackbone(working);
  ASSERT_EQ(pasted_chain.size(), target_grade_ids.size());
  for (std::size_t index = 0; index < pasted_chain.size(); ++index) {
    EXPECT_EQ(std::string{pasted_chain.at(index)->Id().Value()}, target_grade_ids.at(index));
    EXPECT_EQ(pasted_chain.at(index)->ToJson().dump(), target_grade_jsons.at(index));
  }
  EXPECT_EQ(working.DefaultGradeId(), target_default);
  EXPECT_EQ(working.Drt()->Params().ToJson().dump(), source_drt_json.dump());
}

// Regression: the stored DRT params carry diffusion.strength, which the "odt" field rejects.
// Pasting DRT params from an image with a diffusion filter failed replay with
// "Unknown parameter: odt.diffusion".
TEST(DocumentTransferTest, DrtPasteAppliesSourceDiffusionStrengthAndOutputTransform) {
  auto source                = CreateDefaultPipelineDocument();
  auto drt_payload           = source.Drt()->Params().Params();
  drt_payload.peak_luminance = 250.0f;
  source.Drt()->Params().ReplaceParams(drt_payload);
  source.Drt()->Params().ApplyDiffusionStrength(0.4f);
  const auto source_drt_json = source.Drt()->Params().ToJson();
  ASSERT_TRUE(source_drt_json.contains("diffusion"));

  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {source.Drt()->Id(), {{AdjustmentTransferItemKind::DrtParameters, std::nullopt}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(source, selection);

  const auto target  = CreateDefaultPipelineDocument();
  const auto working = ApplyPasteToClone(PlanSelectivePaste(package, target), target);
  EXPECT_EQ(working.Drt()->Params().ToJson().dump(), source_drt_json.dump());
  EXPECT_FLOAT_EQ(working.Drt()->Params().DiffusionStrength(), 0.4f);
}

TEST(DocumentTransferTest, DrtPasteFromSourceWithoutDiffusionClearsTargetDiffusion) {
  auto source                = CreateDefaultPipelineDocument();
  auto drt_payload           = source.Drt()->Params().Params();
  drt_payload.peak_luminance = 250.0f;
  source.Drt()->Params().ReplaceParams(drt_payload);

  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {source.Drt()->Id(), {{AdjustmentTransferItemKind::DrtParameters, std::nullopt}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(source, selection);

  auto       target  = CreateDefaultPipelineDocument();
  target.Drt()->Params().ApplyDiffusionStrength(0.6f);
  const auto working = ApplyPasteToClone(PlanSelectivePaste(package, target), target);
  EXPECT_EQ(working.Drt()->Params().ToJson().dump(), source.Drt()->Params().ToJson().dump());
  EXPECT_FLOAT_EQ(working.Drt()->Params().DiffusionStrength(), 0.0f);
}

TEST(DocumentTransferTest, DrtPasteAppliesSourceFilmFormat) {
  auto source = CreateDefaultPipelineDocument();
  source.Drt()->Params().ApplyFilmFormat(FilmFormat::Film16mm);
  const auto source_drt_json = source.Drt()->Params().ToJson();
  ASSERT_EQ(source_drt_json.at("film_format"), "16mm");

  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {source.Drt()->Id(), {{AdjustmentTransferItemKind::DrtParameters, std::nullopt}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(source, selection);

  const auto target  = CreateDefaultPipelineDocument();
  const auto working = ApplyPasteToClone(PlanSelectivePaste(package, target), target);
  EXPECT_EQ(working.Drt()->Params().ToJson().dump(), source_drt_json.dump());
  EXPECT_EQ(working.Drt()->Params().FilmFormat(), FilmFormat::Film16mm);
}

TEST(DocumentTransferTest, DrtPasteFromSourceWith35mmSetsTargetFormatTo35mm) {
  // A package of a 35mm source, and a package made before the field, hold no film_format key.
  // They read 35mm, as the source renders.
  const auto                  source = CreateDefaultPipelineDocument();
  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {source.Drt()->Id(), {{AdjustmentTransferItemKind::DrtParameters, std::nullopt}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(source, selection);

  auto       target  = CreateDefaultPipelineDocument();
  target.Drt()->Params().ApplyFilmFormat(FilmFormat::Film70mm);
  const auto working = ApplyPasteToClone(PlanSelectivePaste(package, target), target);
  EXPECT_EQ(working.Drt()->Params().FilmFormat(), FilmFormat::Film35mm);
  EXPECT_FALSE(working.Drt()->Params().ToJson().contains("film_format"));
}

TEST(DocumentTransferTest, TransferPlanWritesOnlyTheAldrtFieldsThatDiffer) {
  // Each ALDRT value is an editor field of its own (ALDRT plan, phase AL3): a paste writes one
  // change for each value that differs from the target, and no change for an equal value.
  auto source = CreateDefaultPipelineDocument();
  source.Drt()->Params().ApplyAldrtValue(AldrtField::Purity, 1.6f);
  source.Drt()->Params().ApplyAldrtValue(AldrtField::MidGrey, 0.12f);
  source.Drt()->Params().ApplyAldrtValue(AldrtField::Contrast, 1.4f);

  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {source.Drt()->Id(), {{AdjustmentTransferItemKind::DrtParameters, std::nullopt}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(source, selection);

  // The target has the contrast of the source already and another hue flow.
  auto       target  = CreateDefaultPipelineDocument();
  target.Drt()->Params().ApplyAldrtValue(AldrtField::Contrast, 1.4f);
  target.Drt()->Params().ApplyAldrtValue(AldrtField::HueFlow, 1.5f);
  const auto            prepared = PlanSelectivePaste(package, target);
  std::set<std::string> fields;
  for (const auto& change : prepared.batch.changes) {
    if (const auto* set = std::get_if<SetParameterChange>(&change)) {
      fields.insert(set->target.field_key);
    }
  }
  EXPECT_EQ(fields, (std::set<std::string>{"aldrt_purity", "aldrt_mid_grey", "aldrt_hue_flow"}));
  for (const auto& change : prepared.batch.changes) {
    const auto* set = std::get_if<SetParameterChange>(&change);
    if (set != nullptr && set->target.field_key == "aldrt_purity") {
      EXPECT_EQ(set->before_value, (nlohmann::json{{"purity", 1.28f}}));
      EXPECT_EQ(set->after_value, (nlohmann::json{{"purity", 1.6f}}));
    }
  }
  const auto working = ApplyPasteToClone(prepared, target);
  EXPECT_EQ(working.Drt()->Params().Aldrt(), source.Drt()->Params().Aldrt());
  EXPECT_EQ(working.Drt()->Params().ToJson().dump(), source.Drt()->Params().ToJson().dump());
}

// ALDRT plan, section 2.3, rule 7: a preset or a transfer package made before ALDRT holds DRT
// params with the method `open_drt` and the OpenDRT object. It applies as an ALDRT document with
// the stored default ALDRT values: the plan writes the method and the encoding, and each ALDRT
// value of the target that differs from its stored default (the purity set here, and the roll-off
// of a new document). The `odt` change has no OpenDRT object.
TEST(DocumentTransferTest, PresetOfBeforeAppliesAsAldrtWithDefaultValues) {
  auto source = CreateDefaultPipelineDocument();
  source.Drt()->Params().LoadJson(test::StoredOpenDrtParamsJson());
  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {source.Drt()->Id(), {{AdjustmentTransferItemKind::DrtParameters, std::nullopt}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(source, selection);
  ASSERT_TRUE(package.drt_post_.params.has_value());
  ASSERT_EQ(package.drt_post_.params->at("method"), "open_drt");
  ASSERT_TRUE(package.drt_post_.params->contains("open_drt"));

  auto target = CreateDefaultPipelineDocument();
  target.Drt()->Params().ApplyAldrtValue(AldrtField::Purity, 1.6f);
  const auto            prepared = PlanSelectivePaste(package, target);
  std::set<std::string> fields;
  for (const auto& change : prepared.batch.changes) {
    const auto* set = std::get_if<SetParameterChange>(&change);
    if (set == nullptr) continue;
    fields.insert(set->target.field_key);
    if (set->target.field_key == "odt") {
      EXPECT_EQ(set->after_value.at("method"), "aldrt");
      EXPECT_FALSE(set->after_value.contains("open_drt"));
    }
  }
  EXPECT_EQ(fields, (std::set<std::string>{"odt", "aldrt_purity", "aldrt_rolloff"}));

  const auto working = ApplyPasteToClone(prepared, target);
  const auto drt     = working.Drt()->Params().Params();
  EXPECT_EQ(drt.method, DrtMethod::Aldrt);
  EXPECT_EQ(drt.aldrt, AldrtStoredDefaults());
  EXPECT_EQ(drt.encoding_space, DrtColorSpace::Rec2020);
  EXPECT_EQ(drt.encoding_eotf, DrtEotf::St2084);
  EXPECT_FLOAT_EQ(drt.peak_luminance, 1000.0f);
  EXPECT_FALSE(drt.stored_open_drt_json.has_value());
  EXPECT_EQ(working.Drt()->Params().ToJson().at("method"), "aldrt");
}

TEST(DocumentTransferTest, PartialDrtPasteKeepsUnselectedTargetRootValues) {
  auto source = CreateDefaultPipelineDocument();
  test::PatchDocumentField(&source, test::DrtPostFieldTarget("clarity"),
                           nlohmann::json{{"clarity", 30.0}});
  const auto* drt        = source.Drt();
  const auto* clarity_id = drt->FindAdjustmentIdByType(type_ids::Clarity());
  ASSERT_NE(clarity_id, nullptr);
  const auto source_clarity_json = drt->FindAdjustmentByType(type_ids::Clarity())->ToJson();

  AdjustmentTransferSelection selection;
  selection.nodes.push_back({drt->Id(), {{AdjustmentTransferItemKind::Adjustment, *clarity_id}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(source, selection);
  ASSERT_TRUE(package.color_grades_.empty());
  ASSERT_FALSE(package.drt_post_.params.has_value());
  ASSERT_EQ(package.drt_post_.adjustments.size(), 1u);

  const auto target                 = CreateDefaultPipelineDocument();
  const auto target_drt_params_json = target.Drt()->Params().ToJson();
  const auto target_sharpen_json =
      target.Drt()->FindAdjustmentByType(type_ids::Sharpen())->ToJson();
  const auto target_halation_json =
      target.Drt()->FindAdjustmentByType(type_ids::Halation())->ToJson();
  const auto target_film_grain_json =
      target.Drt()->FindAdjustmentByType(type_ids::FilmGrain())->ToJson();

  const auto  working    = ApplyPasteToClone(PlanSelectivePaste(package, target), target);
  const auto* pasted_drt = working.Drt();
  ASSERT_NE(pasted_drt, nullptr);
  EXPECT_EQ(pasted_drt->Params().ToJson().dump(), target_drt_params_json.dump());
  EXPECT_EQ(pasted_drt->FindAdjustmentByType(type_ids::Clarity())->ToJson().dump(),
            source_clarity_json.dump());
  EXPECT_EQ(pasted_drt->FindAdjustmentByType(type_ids::Sharpen())->ToJson().dump(),
            target_sharpen_json.dump());
  EXPECT_EQ(pasted_drt->FindAdjustmentByType(type_ids::Halation())->ToJson().dump(),
            target_halation_json.dump());
  EXPECT_EQ(pasted_drt->FindAdjustmentByType(type_ids::FilmGrain())->ToJson().dump(),
            target_film_grain_json.dump());
}

TEST(DocumentTransferTest, RemappedSourceDefaultGradeStaysDefault) {
  auto source = CreateDefaultPipelineDocument();
  ASSERT_TRUE(AddCleanColorGrade(source, NodeId{"drt"}, NodeId{"grade.b"}).empty());
  const auto package =
      AdjustmentTransferPackageBuilder::Build(source, SelectAllTransferableItems(source));
  ASSERT_EQ(package.default_grade_id_, NodeId{"grade.primary"});

  const auto prepared = PlanSelectivePaste(package, CreateDefaultPipelineDocument());
  EXPECT_EQ(prepared.package.default_grade_id_, NodeId{"grade.t1"});
  ASSERT_EQ(prepared.package.color_grades_.size(), 2u);
  EXPECT_TRUE(prepared.package.color_grades_.at(0).deletion_protected);

  const auto working = ApplyPasteToClone(prepared, CreateDefaultPipelineDocument());
  EXPECT_EQ(working.DefaultGradeId(), NodeId{"grade.t1"});
  const auto* pasted =
      dynamic_cast<const ColorGradeNodeModel*>(working.Graph().FindNode(NodeId{"grade.t1"}));
  ASSERT_NE(pasted, nullptr);
  EXPECT_TRUE(pasted->DeletionProtected());
}

TEST(DocumentTransferTest, FirstIncludedGradeBecomesTargetDefault) {
  auto source = CreateDefaultPipelineDocument();
  ASSERT_TRUE(AddCleanColorGrade(source, NodeId{"drt"}, NodeId{"grade.b"}).empty());
  auto* grade_b = dynamic_cast<ColorGradeNodeModel*>(source.Graph().FindNode(NodeId{"grade.b"}));
  ASSERT_NE(grade_b, nullptr);
  ASSERT_FALSE(grade_b->DeletionProtected());
  auto mask = grade_mask_test::MakeRadialMask(MaskId{"mask.b"}, RadialMaskSource{}, false);
  grade_b->AddMask(mask, 0);

  // Only the non-default grade.b is selected; the package omits the source default.
  AdjustmentTransferSelection selection;
  selection.nodes.push_back({NodeId{"grade.b"},
                             {{AdjustmentTransferItemKind::NodeEnabled, std::nullopt},
                              {AdjustmentTransferItemKind::Masks, std::nullopt}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(source, selection);
  ASSERT_TRUE(package.default_grade_id_.Empty());
  ASSERT_EQ(package.color_grades_.size(), 1u);
  ASSERT_FALSE(package.color_grades_.front().deletion_protected);
  ASSERT_TRUE(package.color_grades_.front().masks.has_value());
  ASSERT_FALSE(package.color_grades_.front().masks->front().deletion_protected);

  const auto prepared = PlanSelectivePaste(package, CreateDefaultPipelineDocument());
  EXPECT_EQ(prepared.package.default_grade_id_, NodeId{"grade.t1"});
  EXPECT_TRUE(prepared.package.color_grades_.front().deletion_protected);
  ASSERT_TRUE(prepared.package.color_grades_.front().masks.has_value());
  // Mask-level locks no longer exist: masks keep their source flag (false here)
  // and never gain protection from the default-Grade assignment.
  EXPECT_FALSE(prepared.package.color_grades_.front().masks->front().deletion_protected);

  const auto working = ApplyPasteToClone(prepared, CreateDefaultPipelineDocument());
  EXPECT_EQ(working.DefaultGradeId(), NodeId{"grade.t1"});
  const auto* pasted =
      dynamic_cast<const ColorGradeNodeModel*>(working.Graph().FindNode(NodeId{"grade.t1"}));
  ASSERT_NE(pasted, nullptr);
  EXPECT_TRUE(pasted->DeletionProtected());
  const auto* pasted_mask = pasted->FindMask(MaskId{"mask.t1"});
  ASSERT_NE(pasted_mask, nullptr);
  EXPECT_FALSE(pasted_mask->deletion_protected);
}

TEST(DocumentTransferTest, PlannerDoesNotMutatePackageOrTargetRoot) {
  auto source = test::DocumentWithExposureEv(0.75);
  grade_mask_test::AddRadialMask(source, MaskId{"mask.first"});
  const auto package        = CaptureDocumentTransfer(source);
  const auto package_before = ExportDocumentTransfer(package).dump();
  const auto target         = CreateDefaultPipelineDocument();
  const auto target_before  = CanonicalPipelineDocumentJson(target);

  const auto prepared       = PlanSelectivePaste(package, target);
  EXPECT_NO_THROW((void)prepared.batch.CanonicalJSON());
  EXPECT_EQ(ExportDocumentTransfer(package).dump(), package_before);
  EXPECT_EQ(CanonicalPipelineDocumentJson(target), target_before);
}

TEST(DocumentTransferTest, DrtOnlyPackageIdenticalToTargetFailsWithoutChanges) {
  const auto                  document = CreateDefaultPipelineDocument();
  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {document.Drt()->Id(), {{AdjustmentTransferItemKind::DrtParameters, std::nullopt}}});
  const auto package = AdjustmentTransferPackageBuilder::Build(document, selection);
  const auto target  = CreateDefaultPipelineDocument();
  const auto before  = CanonicalPipelineDocumentJson(target);
  EXPECT_THROW((void)PlanSelectivePaste(package, target), std::runtime_error);
  EXPECT_EQ(CanonicalPipelineDocumentJson(target), before);
}

// L4: transferring the LUT adjustment copies its reference, strength and both encodings, and the
// target samples the same composite LUT table as the source (so it renders like the source).
TEST(DocumentTransferTest, LutTransferCopiesEncodingsAndTargetSamplesTheSourceTable) {
  const test::TestTempDirectory temp_dir;
  const auto cube =
      temp_dir.Path() /
      ("lut_transfer_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".cube");
  {
    std::ofstream out(cube, std::ios::trunc);
    out << "LUT_3D_SIZE 2\n";
    for (int b = 0; b <= 1; ++b) {
      for (int g = 0; g <= 1; ++g) {
        for (int r = 0; r <= 1; ++r) {
          out << 0.05 + 0.9 * r << ' ' << 0.1 + 0.8 * g << ' ' << 0.2 + 0.7 * b << '\n';
        }
      }
    }
  }
  auto        source = CreateDefaultPipelineDocument();
  std::string error;
  const auto  target_field = CompleteCurrentPanelParameterTarget(source, "lut", &error);
  ASSERT_TRUE(target_field.has_value()) << error;
  EditorLutWrite write;
  write.reference       = FileLutReference{cube.string()};
  write.strength        = 0.6f;
  write.input_encoding  = "sony_slog3_sgamut3cine";
  write.output_encoding = "rec709_bt1886";
  ASSERT_TRUE(ApplyEditorParameterWrite(source, *target_field, write, &error)) << error;
  const auto* source_grade = source.PrimaryGrade();
  ASSERT_NE(source_grade, nullptr);
  const auto* lmt_id = source_grade->FindAdjustmentIdByType(type_ids::Lmt());
  ASSERT_NE(lmt_id, nullptr);

  AdjustmentTransferSelection selection;
  selection.nodes.push_back(
      {source_grade->Id(), {{AdjustmentTransferItemKind::Adjustment, *lmt_id}}});
  // The package goes through its exported form, as copy and paste between images does.
  const auto package = ImportDocumentTransfer(
      ExportDocumentTransfer(AdjustmentTransferPackageBuilder::Build(source, selection)));
  ASSERT_EQ(package.color_grades_.size(), 1u);
  ASSERT_EQ(package.color_grades_.front().adjustments.size(), 1u);
  const auto& params = package.color_grades_.front().adjustments.front().params;
  EXPECT_EQ(params.at("input_encoding"), "sony_slog3_sgamut3cine");
  EXPECT_EQ(params.at("output_encoding"), "rec709_bt1886");

  const auto  target  = CreateDefaultPipelineDocument();
  const auto  working = ApplyPasteToClone(PlanSelectivePaste(package, target), target);
  const auto* pasted =
      dynamic_cast<const ColorGradeNodeModel*>(working.Graph().FindNode(NodeId{"grade.t1"}));
  ASSERT_NE(pasted, nullptr);
  const auto* pasted_lmt =
      dynamic_cast<const LmtModel*>(pasted->FindAdjustmentByType(type_ids::Lmt()));
  const auto* source_lmt =
      dynamic_cast<const LmtModel*>(source_grade->FindAdjustmentByType(type_ids::Lmt()));
  ASSERT_NE(pasted_lmt, nullptr);
  ASSERT_NE(source_lmt, nullptr);
  EXPECT_EQ(pasted_lmt->ToJson(), source_lmt->ToJson());
  EXPECT_EQ(pasted_lmt->InputEncoding(), "sony_slog3_sgamut3cine");
  EXPECT_EQ(pasted_lmt->OutputEncoding(), "rec709_bt1886");
  EXPECT_FLOAT_EQ(pasted_lmt->Strength(), 0.6f);

  const auto resources    = DefaultLutResourceResolver();
  const auto source_table = TryPackGradeLut(*source_grade, *resources);
  const auto pasted_table = TryPackGradeLut(*pasted, *resources);
  ASSERT_NE(source_table, nullptr);
  ASSERT_NE(pasted_table, nullptr);
  EXPECT_EQ(source_table->edge, 65u);
  EXPECT_EQ(pasted_table->key, source_table->key);
  EXPECT_EQ(pasted_table->rgba, source_table->rgba);

  std::error_code ec;
  std::filesystem::remove(cube, ec);
}

}  // namespace
}  // namespace alcedo
