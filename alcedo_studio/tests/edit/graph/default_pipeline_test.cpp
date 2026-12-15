//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <gtest/gtest.h>

#include <cstddef>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>

#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/operators/models/adjustment_catalog.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/curve_model.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/operators/models/tone_curve_presets.hpp"

namespace alcedo {

TEST(GpuDagModelGraph, DefaultPipelineHasDevelopGradeAndDrtNodes) {
  const auto document = CreateDefaultPipelineDocument();
  ASSERT_EQ(document.Graph().NodeCount(), 3u);
  ASSERT_NE(document.Develop(), nullptr);
  ASSERT_NE(document.PrimaryGrade(), nullptr);
  ASSERT_NE(document.Drt(), nullptr);
  EXPECT_EQ(document.Develop()->Type(), type_ids::DevelopNode());
  EXPECT_EQ(document.PrimaryGrade()->Type(), type_ids::ColorGradeNode());
  EXPECT_EQ(document.Drt()->Type(), type_ids::DrtNode());
  EXPECT_TRUE(document.Graph().Validate().empty());
}

TEST(GpuDagModelGraph, DefaultPipelineConnectsDevelopThroughPrimaryGradeToDrt) {
  const auto document = CreateDefaultPipelineDocument();
  const auto& edges   = document.Graph().Edges();
  ASSERT_EQ(edges.size(), 2u);
  EXPECT_EQ(edges[0].from_node, NodeId{"develop"});
  EXPECT_EQ(edges[0].from_port, PortId{"image"});
  EXPECT_EQ(edges[0].to_node, NodeId{"grade.primary"});
  EXPECT_EQ(edges[0].to_port, PortId{"image"});
  EXPECT_EQ(edges[1].from_node, NodeId{"grade.primary"});
  EXPECT_EQ(edges[1].from_port, PortId{"image"});
  EXPECT_EQ(edges[1].to_node, NodeId{"drt"});
  EXPECT_EQ(edges[1].to_port, PortId{"image"});

  const auto order = document.Graph().TopologicalOrder();
  ASSERT_EQ(order.size(), 3u);
  EXPECT_EQ(order[0], NodeId{"develop"});
  EXPECT_EQ(order[1], NodeId{"grade.primary"});
  EXPECT_EQ(order[2], NodeId{"drt"});
}

TEST(GpuDagModelGraph, DefaultPrimaryGradeContainsOrderedSceneAdjustments) {
  const auto document = CreateDefaultPipelineDocument();
  const auto* grade   = document.PrimaryGrade();
  ASSERT_NE(grade, nullptr);
  ASSERT_EQ(grade->AdjustmentCount(), kColorGradeAdjustmentTypeCount);

  const OperatorTypeId* expected[] = {
      &type_ids::Cat02WhiteBalance(),
      &type_ids::Exposure(),
      &type_ids::Contrast(),
      &type_ids::White(),
      &type_ids::Black(),
      &type_ids::Shadows(),
      &type_ids::Highlights(),
      &type_ids::Curve(),
      &type_ids::Hls(),
      &type_ids::Saturation(),
      &type_ids::Vibrance(),
      &type_ids::ColorWheel(),
      &type_ids::Lmt(),
      &type_ids::GradeSharpen(),
      &type_ids::GradeClarity(),
  };
  static_assert(std::size(expected) == kColorGradeAdjustmentTypeCount);
  for (std::size_t i = 0; i < kColorGradeAdjustmentTypeCount; ++i) {
    EXPECT_EQ(grade->AdjustmentAt(i).Type(), *expected[i]) << i;
  }
  EXPECT_EQ(std::string{grade->AdjustmentIdAt(0).Value()}, "grade.primary.cat02_wb");
  EXPECT_EQ(std::string{grade->AdjustmentIdAt(1).Value()}, "grade.primary.exposure");
}

TEST(GpuDagModelGraph, DefaultDrtContainsOrderedPostAdjustments) {
  const auto document = CreateDefaultPipelineDocument();
  const auto* drt     = document.Drt();
  ASSERT_NE(drt, nullptr);
  ASSERT_EQ(drt->AdjustmentCount(), 4u);
  EXPECT_EQ(drt->AdjustmentAt(0).Type(), type_ids::Clarity());
  EXPECT_EQ(drt->AdjustmentAt(1).Type(), type_ids::Sharpen());
  EXPECT_EQ(drt->AdjustmentAt(2).Type(), type_ids::Halation());
  EXPECT_EQ(drt->AdjustmentAt(3).Type(), type_ids::FilmGrain());
  EXPECT_EQ(std::string{drt->AdjustmentIdAt(0).Value()}, "drt.clarity");
  EXPECT_EQ(std::string{drt->AdjustmentIdAt(1).Value()}, "drt.sharpen");
  EXPECT_EQ(std::string{drt->AdjustmentIdAt(2).Value()}, "drt.halation");
  EXPECT_EQ(std::string{drt->AdjustmentIdAt(3).Value()}, "drt.film_grain");
  for (std::size_t i = 0; i < drt->AdjustmentCount(); ++i) {
    EXPECT_TRUE(drt->AdjustmentAt(i).IsDefault()) << i;
  }
}

TEST(GpuDagModelGraph, DefaultPrimaryGradeUsesFullMixAndNoMask) {
  const auto document = CreateDefaultPipelineDocument();
  const auto* grade   = document.PrimaryGrade();
  ASSERT_NE(grade, nullptr);
  EXPECT_TRUE(grade->Enabled());
  EXPECT_FLOAT_EQ(grade->Mix(), 1.0f);
  EXPECT_EQ(grade->MaskCount(), 0u);
  for (const auto& edge : document.Graph().Edges()) {
    EXPECT_NE(edge.to_port, PortId{"mask"});
  }
}

TEST(GpuDagModelGraph,
     DefaultPipelineDocumentBakesOnePointFiveEvSaturationOnePointThreeAndTheClDigitalCurve) {
  const auto document = CreateDefaultPipelineDocument();
  const auto* grade   = document.PrimaryGrade();
  ASSERT_NE(grade, nullptr);

  const auto* exposure = dynamic_cast<const ExposureModel*>(
      grade->FindAdjustmentByType(type_ids::Exposure()));
  ASSERT_NE(exposure, nullptr);
  EXPECT_FLOAT_EQ(exposure->Value(), 1.5f);

  const auto* saturation = dynamic_cast<const SaturationModel*>(
      grade->FindAdjustmentByType(type_ids::Saturation()));
  ASSERT_NE(saturation, nullptr);
  EXPECT_FLOAT_EQ(saturation->Value(), 1.15f);

  const auto* contrast =
      dynamic_cast<const ContrastModel*>(grade->FindAdjustmentByType(type_ids::Contrast()));
  ASSERT_NE(contrast, nullptr);
  // The Film-like curve carries the contrast of the look (#891).
  EXPECT_FLOAT_EQ(contrast->Value(), 0.0f);

  const auto* curve =
      dynamic_cast<const CurveModel*>(grade->FindAdjustmentByType(type_ids::Curve()));
  ASSERT_NE(curve, nullptr);
  const auto* cl_digital = FindToneCurvePreset("cl_digital");
  ASSERT_NE(cl_digital, nullptr);
  EXPECT_EQ(kDefaultPipelineToneCurvePresetId, "cl_digital");
  EXPECT_EQ(curve->Points(), cl_digital->PointList());
  for (const auto channel : {CurveChannel::Red, CurveChannel::Green, CurveChannel::Blue}) {
    EXPECT_TRUE(IsIdentityCurve(curve->ChannelPoints(channel)));
  }
  // The document stores only the points of the RGB curve.
  EXPECT_FALSE(curve->ToJson().contains("preset"));
  EXPECT_FALSE(curve->ToJson().contains("red"));

  EXPECT_NE(document.Graph().FindNode(NodeId{"grade.primary"}), nullptr);
  EXPECT_TRUE(document.Graph().Validate().empty());
  EXPECT_TRUE(document.Graph().ValidateImageBackbone().empty());
}

TEST(GpuDagModelGraph, MakeCleanColorGradeUsesIdentityParamsAndOmitsPostAdjustments) {
  const auto from_free   = CreateCleanColorGradeNode(NodeId{"grade.clean"});
  const auto from_static = ColorGradeNodeModel::MakeClean(NodeId{"grade.clean"});
  ASSERT_NE(from_free, nullptr);
  ASSERT_NE(from_static, nullptr);
  EXPECT_EQ(from_free->ToJson().dump(), from_static->ToJson().dump());

  const auto* grade = from_free.get();
  EXPECT_TRUE(grade->Enabled());
  EXPECT_FLOAT_EQ(grade->Mix(), 1.0f);
  ASSERT_EQ(grade->AdjustmentCount(), kColorGradeAdjustmentTypeCount);
  EXPECT_EQ(grade->FindAdjustmentByType(type_ids::Clarity()), nullptr);
  EXPECT_EQ(grade->FindAdjustmentByType(type_ids::Sharpen()), nullptr);
  EXPECT_EQ(grade->FindAdjustmentByType(type_ids::Halation()), nullptr);
  EXPECT_EQ(grade->FindAdjustmentByType(type_ids::FilmGrain()), nullptr);
  for (std::size_t i = 0; i < grade->AdjustmentCount(); ++i) {
    EXPECT_TRUE(grade->AdjustmentAt(i).IsDefault()) << i;
  }

  const auto* exposure = dynamic_cast<const ExposureModel*>(
      grade->FindAdjustmentByType(type_ids::Exposure()));
  ASSERT_NE(exposure, nullptr);
  EXPECT_FLOAT_EQ(exposure->Value(), 0.0f);
  const auto* saturation = dynamic_cast<const SaturationModel*>(
      grade->FindAdjustmentByType(type_ids::Saturation()));
  ASSERT_NE(saturation, nullptr);
  EXPECT_FLOAT_EQ(saturation->Value(), 1.0f);

  auto patched_default = ColorGradeNodeModel::MakeDefault(NodeId{"grade.clean"});
  ASSERT_EQ(patched_default->AdjustmentCount(), kColorGradeAdjustmentTypeCount);
  auto* default_exposure = dynamic_cast<ExposureModel*>(
      patched_default->FindAdjustmentByType(type_ids::Exposure()));
  auto* default_saturation = dynamic_cast<SaturationModel*>(
      patched_default->FindAdjustmentByType(type_ids::Saturation()));
  ASSERT_NE(default_exposure, nullptr);
  ASSERT_NE(default_saturation, nullptr);
  default_exposure->SetValue(0.0f);
  default_saturation->SetValue(1.0f);
  EXPECT_EQ(patched_default->ToJson().dump(), from_free->ToJson().dump());
}

TEST(GpuDagModelGraph, BuiltinCatalogTypeIdsAreUnique) {
  const auto& definitions = BuiltinAdjustmentCatalog::Instance().Definitions();
  ASSERT_GE(definitions.size(), 18u);
  for (std::size_t i = 0; i < definitions.size(); ++i) {
    for (std::size_t j = i + 1; j < definitions.size(); ++j) {
      EXPECT_NE(definitions[i].type.Text(), definitions[j].type.Text());
      EXPECT_NE(definitions[i].type.Hash(), definitions[j].type.Hash());
    }
  }
}

TEST(GpuDagModelGraph, MaskProtectionFlagDoesNotBlockOwningGradeDeletion) {
  // Masks cannot be locked anymore: a persisted legacy flag on a Mask is inert
  // for ValidateUserDeletion. Only the Color Grade's own lock blocks deletion.
  auto document = CreateDefaultPipelineDocument();
  auto* grade = document.PrimaryGrade();
  ASSERT_NE(grade, nullptr);
  grade->SetDeletionProtected(false);
  MaskModel mask;
  mask.id = MaskId{"mask.legacy_locked"};
  mask.deletion_protected = true;
  grade->AddMask(mask, 0);
  const auto topology_revision = document.TopologyRevision();
  const auto mix_revision      = grade->MixRevision();
  const auto revision          = grade->MaskContentRevision(mask.id);
  const auto before = document.ToJson();

  EXPECT_TRUE(document.ValidateUserDeletion(grade->Id(), mask.id).empty());
  EXPECT_TRUE(document.ValidateUserDeletion(grade->Id()).empty());
  const auto unknown = document.ValidateUserDeletion(grade->Id(), MaskId{"mask.missing"});
  ASSERT_EQ(unknown.size(), 1u);
  EXPECT_EQ(unknown.front().code, GraphValidationCode::InvalidNodeValue);
  EXPECT_EQ(unknown.front().mask_id, MaskId{"mask.missing"});
  EXPECT_EQ(document.ToJson(), before);

  grade->SetDeletionProtected(true);
  const auto node_errors = document.ValidateUserDeletion(grade->Id());
  ASSERT_EQ(node_errors.size(), 1u);
  EXPECT_EQ(node_errors.front().code, GraphValidationCode::DeletionProtected);
  EXPECT_EQ(node_errors.front().node_id, grade->Id());
  grade->SetDeletionProtected(false);
  EXPECT_TRUE(document.ValidateUserDeletion(grade->Id()).empty());
  EXPECT_EQ(grade->MaskContentRevision(mask.id), revision);
  EXPECT_EQ(grade->MixRevision(), mix_revision);
  EXPECT_EQ(document.TopologyRevision(), topology_revision);
}

// ALDRT plan, phase AL4: ALDRT is the default method of a RAW document, with the 7 default ALDRT
// values and Rec.709 with Gamma 2.2. The new document has no stored OpenDRT object and writes the
// method `aldrt`.
TEST(GpuDagModelGraph, DefaultPipelineDocumentHasAldrtAndLensCorrectionOff) {
  const auto document = CreateDefaultPipelineDocument();
  ASSERT_NE(document.Drt(), nullptr);
  ASSERT_NE(document.Develop(), nullptr);
  const auto drt = document.Drt()->Params().Params();
  EXPECT_EQ(drt.method, DrtMethod::Aldrt);
  EXPECT_EQ(drt.aldrt, AldrtParams{});
  EXPECT_EQ(drt.encoding_space, DrtColorSpace::Rec709);
  EXPECT_EQ(drt.encoding_eotf, DrtEotf::Gamma22);
  EXPECT_FALSE(drt.stored_open_drt_json.has_value());
  const auto json = document.Drt()->Params().ToJson();
  EXPECT_EQ(json.at("method"), "aldrt");
  EXPECT_FALSE(json.contains("open_drt"));
  // Only the roll-off (1.28) differs from its stored default (1.90).
  EXPECT_EQ(json.at("aldrt"), (nlohmann::json{{"rolloff", 1.28f}}));
  EXPECT_FALSE(document.Develop()->Params().LensEnabled());
}

// #918: with the product Default look, Develop and the DRT keep the JSON of their default Models,
// as before the factory wrote the look into them.
TEST(GpuDagModelGraph, ProductDefaultLookKeepsTheDevelopAndDrtModelDefaultJson) {
  const auto document = CreateDefaultPipelineDocument();
  EXPECT_EQ(document.Develop()->ToJson(), DevelopNodeModel(NodeId{"develop"}).ToJson());
  EXPECT_EQ(document.Drt()->ToJson(), DrtNodeModel::MakeDefault(NodeId{"drt"})->ToJson());
}

// #918: a value-initialized RawImportLook is the product Default, so a RAW import with untouched
// settings writes the same root JSON (and root id) as before the settings existed.
TEST(GpuDagModelGraph, ValueInitializedRawImportLookBuildsTheProductDefaultJson) {
  EXPECT_EQ(CreateDefaultPipelineDocument(RawImportLook{}).ToJson(),
            CreateDefaultPipelineDocument().ToJson());
  EXPECT_TRUE(DescribeRawImportLookError(RawImportLook{}).empty());
}

TEST(GpuDagModelGraph, RawImportLookWritesEachValueIntoTheDefaultDocument) {
  RawImportLook look;
  look.exposure_ev          = 0.75f;
  look.saturation           = 1.1f;
  look.tone_curve_preset_id = "strong_contrast";
  look.drt_method           = DrtMethod::Aces20;
  look.lens_correction      = true;
  const auto  document      = CreateDefaultPipelineDocument(look);

  const auto* grade         = document.PrimaryGrade();
  ASSERT_NE(grade, nullptr);
  const auto* exposure =
      dynamic_cast<const ExposureModel*>(grade->FindAdjustmentByType(type_ids::Exposure()));
  const auto* saturation =
      dynamic_cast<const SaturationModel*>(grade->FindAdjustmentByType(type_ids::Saturation()));
  const auto* contrast =
      dynamic_cast<const ContrastModel*>(grade->FindAdjustmentByType(type_ids::Contrast()));
  const auto* curve =
      dynamic_cast<const CurveModel*>(grade->FindAdjustmentByType(type_ids::Curve()));
  ASSERT_NE(exposure, nullptr);
  ASSERT_NE(saturation, nullptr);
  ASSERT_NE(contrast, nullptr);
  ASSERT_NE(curve, nullptr);
  EXPECT_FLOAT_EQ(exposure->Value(), 0.75f);
  EXPECT_FLOAT_EQ(saturation->Value(), 1.1f);
  EXPECT_FLOAT_EQ(contrast->Value(), 0.0f);
  EXPECT_EQ(curve->Points(), FindToneCurvePreset("strong_contrast")->PointList());

  EXPECT_EQ(document.Drt()->Params().Method(), DrtMethod::Aces20);
  EXPECT_TRUE(document.Develop()->Params().LensEnabled());
  EXPECT_TRUE(document.Graph().Validate().empty());
  EXPECT_TRUE(document.Graph().ValidateImageBackbone().empty());
}

TEST(GpuDagModelGraph, RawImportLookOutsideTheRangesIsRejected) {
  const auto rejected = [](void (*change)(RawImportLook&)) {
    RawImportLook look;
    change(look);
    EXPECT_FALSE(DescribeRawImportLookError(look).empty());
    EXPECT_THROW((void)CreateDefaultPipelineDocument(look), std::invalid_argument);
  };
  rejected([](RawImportLook& look) { look.exposure_ev = 10.5f; });
  rejected([](RawImportLook& look) { look.exposure_ev = std::numeric_limits<float>::quiet_NaN(); });
  rejected([](RawImportLook& look) { look.saturation = -0.1f; });
  rejected([](RawImportLook& look) { look.saturation = 2.1f; });
  rejected([](RawImportLook& look) { look.tone_curve_preset_id = "filmic"; });
  rejected([](RawImportLook& look) { look.drt_method = DrtMethod::FilmPrint; });
  // The value 1 was the method of a document made before ALDRT; no method has it.
  rejected([](RawImportLook& look) { look.drt_method = static_cast<DrtMethod>(1); });

  RawImportLook limits;
  limits.exposure_ev = kRawImportLookMinExposureEv;
  limits.saturation  = kRawImportLookMaxSaturation;
  EXPECT_TRUE(DescribeRawImportLookError(limits).empty());
}

// The import look selects ALDRT or ACES 2.0 (ALDRT plan, section 2.5).
TEST(GpuDagModelGraph, RawImportLookBuildsAnAldrtOrAnAcesDocument) {
  for (const auto method : {DrtMethod::Aldrt, DrtMethod::Aces20}) {
    RawImportLook look;
    look.drt_method = method;
    EXPECT_TRUE(DescribeRawImportLookError(look).empty());
    EXPECT_EQ(CreateDefaultPipelineDocument(look).Drt()->Params().Method(), method);
  }
}

}  // namespace alcedo
