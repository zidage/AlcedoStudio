//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "app/editor_history_types.hpp"
#include "app/editor_pipeline_command_service.hpp"
#include "app/pipeline_document_history.hpp"
#include "app/pipeline_service.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/i_node_model.hpp"
#include "edit/graph/pipeline_graph_commands.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/history/mini_git_working_history.hpp"
#include "edit/history/pipeline_edit_batch.hpp"
#include "edit/mask/mask_model.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/hls_model.hpp"
#include "edit/operators/models/lmt_model.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/runtime/grade_lut.hpp"
#include "edit/runtime/lut_resource_resolver.hpp"
#include "grade_owned_mask_support.hpp"
#include "support/editor_history_port_test_reads.hpp"
#include "support/editor_lease_test_support.hpp"
#include "support/editor_parameter_target_test.hpp"
#include "ui/alcedo_main/album_backend/editor_history_commit_presentation.hpp"
#include "ui/alcedo_main/album_backend/editor_session_history_port.hpp"

namespace alcedo::ui {
namespace {

using test::ColorGradeFieldTarget;
using test::DrtPostFieldTarget;
using test::WithColorGradeTarget;
using test::WithDrtPostTarget;

/// Real document, history and WAL; no project/storage/UI fixture is needed.
class EditorDocumentHistoryTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    journal_path_    = std::filesystem::path(TEST_IMG_PATH)
                        .parent_path()
                        .parent_path()
                        .parent_path()
                        .parent_path() /
                    "build/tmp/nm1" / ("document_history_" + stamp + ".wal");
    std::filesystem::create_directories(journal_path_.parent_path());
    lease_    = test::MakeInMemoryEditorLease(42);
    pipeline_ = std::make_shared<EditorSessionPipelinePort>();
    pipeline_->SetServices(EditorSessionPipelineMappers{
        {}, [this](sl_element_id_t) { return test::CopyEditorLease(lease_); }});
    history_.SetPipelinePort(pipeline_);
    history_.SetServices(
        EditorSessionHistoryPort::Services{[this](sl_element_id_t) { return journal_path_; }});
  }
  void TearDown() override {
    history_.Release({42, true});
    std::error_code ec;
    std::filesystem::remove(journal_path_, ec);
  }
  /// Start the next Acquire from a root and working document that also hold a clean Color
  /// Grade @p node_id before DRT/Post.
  void AddColorGradeToRoot(const NodeId& node_id) {
    auto root_document = CreateDefaultPipelineDocument();
    ASSERT_TRUE(AddCleanColorGrade(root_document, NodeId{"drt"}, node_id).empty());
    lease_ = test::MakeInMemoryEditorLease(42, std::move(root_document));
  }

  /// Release image 42 and store its history and working document in lease_, so a test can change
  /// what the next Acquire takes. The journal is removed: lease_ already holds its commits.
  void ReleaseIntoLease(const EditorHistoryGuardHandle& handle) {
    lease_.graph_ = *Graph();
    lease_.document_ =
        std::make_shared<PipelineDocument>(ClonePipelineDocument(Working()->Document()));
    history_.Release(handle);
    std::error_code ec;
    std::filesystem::remove(journal_path_, ec);
  }

  auto Graph() -> std::shared_ptr<const CommitGraph> {
    return test::EditorHistoryGraph(history_, 42);
  }
  auto Head() -> head_commit_hash_t { return test::EditorWorkingHead(history_, 42); }
  auto Chain() -> transaction_chain_hash_t { return test::EditorWorkingChain(history_, 42); }
  auto Working() -> std::shared_ptr<const PipelineGraphSnapshot> {
    return test::EditorWorkingPreview(*pipeline_, 42);
  }

  /// Color Grade @p node_id of the working document as published by the last history operation.
  /// The pointer stays valid until the next call; it does not follow later operations.
  auto WorkingGrade(const NodeId& node_id) -> const ColorGradeNodeModel* {
    held_preview_ = Working();
    return held_preview_ ? dynamic_cast<const ColorGradeNodeModel*>(
                               held_preview_->Document().Graph().FindNode(node_id))
                         : nullptr;
  }

  std::filesystem::path                      journal_path_;
  /// Preview that keeps the node returned by WorkingGrade alive.
  std::shared_ptr<const PipelineGraphSnapshot> held_preview_;
  /// History and documents that the next Acquire of image 42 takes (as a copy).
  EditorHistoryLease                           lease_;
  std::shared_ptr<EditorSessionPipelinePort> pipeline_;
  EditorSessionHistoryPort                   history_;
};

auto DocumentExposureEv(const alcedo::PipelineDocument& document, const std::string& node_id)
    -> float {
  nlohmann::json json;
  std::string    error;
  EXPECT_TRUE(alcedo::ReadEditorParameterJson(document, ColorGradeFieldTarget("exposure", node_id),
                                              &json, &error))
      << error;
  return json.at("exposure_ev").get<float>();
}

auto DocumentClarity(const alcedo::PipelineDocument& document) -> float {
  nlohmann::json json;
  std::string    error;
  EXPECT_TRUE(alcedo::ReadEditorParameterJson(document, DrtPostFieldTarget("clarity"), &json, &error))
      << error;
  return json.at("clarity").get<float>();
}

TEST_F(EditorDocumentHistoryTest, ProtectedGradeBatchRemovalKeepsDocumentAndHistoryUnchanged) {
  std::string error;
  const auto handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before = Working()->Document().ToJson();
  const auto count  = Graph()->CommitCount();
  const auto head   = Head();
  auto       batch  = alcedo::MakeRemoveColorGradeBatch(
      alcedo::CaptureRemoveColorGradeChange(Working()->Document(), NodeId{"grade.primary"}));
  EXPECT_FALSE(history_.CommitPipelineEditBatch(handle, std::move(batch), &error));
  EXPECT_NE(error.find("grade.primary"), std::string::npos);
  EXPECT_EQ(Working()->Document().ToJson(), before);
  EXPECT_EQ(Head(), head);
  EXPECT_EQ(Graph()->CommitCount(), count);
}

TEST_F(EditorDocumentHistoryTest, SettledExposurePatchWritesPrimaryGradeDocumentNotOnlyStages) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_NE(Working(), nullptr);
  const auto before_hash = alcedo::CanonicalPipelineDocumentJson(Working()->Document());
  auto       settled     = WithColorGradeTarget({"exposure", R"({"exposure_ev":2.25})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, settled, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 2.25f);
  EXPECT_NE(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), before_hash);
}

TEST_F(EditorDocumentHistoryTest,
       IncompleteTargetRejectedLeavesDocumentHashAndHistoryHeadUnchanged) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before_hash      = alcedo::CanonicalPipelineDocumentJson(Working()->Document());
  auto       missing_node = WithColorGradeTarget({"exposure", R"({"exposure_ev":3.0})", false});
  missing_node.target.node_id = alcedo::NodeId{};
  EXPECT_FALSE(history_.CaptureAdjustmentBeforePreview(handle, missing_node, &error));
  EXPECT_EQ(error, "Editor parameter target requires node_id");
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), before_hash);
  EXPECT_FALSE(Head().has_value());
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"),
                  alcedo::kDefaultPipelineExposureEv);
}

TEST_F(EditorDocumentHistoryTest, ProvisionalSequenceReusesTargetResolvedAtFirstPatch) {
  AddColorGradeToRoot(alcedo::NodeId{"grade.extra"});
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.extra"), 0.0f);

  auto first = WithColorGradeTarget({"exposure", R"({"exposure_ev":2.0})", false}, "grade.primary");
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, first, &error)) << error;
  auto second = WithColorGradeTarget({"exposure", R"({"exposure_ev":4.0})", false}, "grade.extra");
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, second, &error)) << error;
  auto settled = WithColorGradeTarget({"exposure", R"({"exposure_ev":4.0})", true}, "grade.extra");
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;

  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 4.0f);
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.extra"), 0.0f);
}

TEST_F(EditorDocumentHistoryTest, UnknownFieldRejectedLeavesDocumentHashAndHistoryHeadUnchanged) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before_hash = alcedo::CanonicalPipelineDocumentJson(Working()->Document());
  auto       patch       = WithColorGradeTarget({"not_a_supported_adjustment", R"({})", false});
  EXPECT_FALSE(history_.CaptureAdjustmentBeforePreview(handle, patch, &error));
  EXPECT_EQ(error, "Unknown editor adjustment field: not_a_supported_adjustment");
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), before_hash);
  EXPECT_FALSE(Head().has_value());
}

TEST_F(EditorDocumentHistoryTest, UndoSettledExposureRestoresDocumentValue) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  auto settled = WithColorGradeTarget({"exposure", R"({"exposure_ev":2.5})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, settled, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 2.5f);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"),
                  alcedo::kDefaultPipelineExposureEv);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 2.5f);
}

auto DocumentHlsJson(const alcedo::PipelineDocument& document) -> nlohmann::json {
  const auto* grade = document.PrimaryGrade();
  EXPECT_NE(grade, nullptr);
  const auto* hls =
      grade != nullptr ? grade->FindAdjustmentByType(alcedo::type_ids::Hls()) : nullptr;
  EXPECT_NE(hls, nullptr);
  return hls != nullptr ? hls->ToJson() : nlohmann::json{};
}

TEST_F(EditorDocumentHistoryTest, UndoOfFirstHlsEditRestoresStoredUniformJson) {
  // The root holds the unchanged HLS of the layout before EY4 (#1460). The first panel write
  // stores the named bands; its undo gives back the stored bytes.
  auto  root_document = CreateDefaultPipelineDocument();
  auto* hls           = root_document.PrimaryGrade()->FindAdjustmentByType(alcedo::type_ids::Hls());
  ASSERT_NE(hls, nullptr);
  auto stored             = hls->ToJson();
  stored["hue_bins"]      = alcedo::kHlsUniformBandHues;
  stored["h_range_table"] = alcedo::kHlsUniformBandWidths;
  stored["target_hls"][0] = 0.0;
  stored["h_range"]       = 45.0;
  stored.erase("band_formula");  // The JSON of the versions before #1465.
  hls->LoadJson(stored);
  const auto stored_bytes = hls->ToJson().dump();
  lease_                  = test::MakeInMemoryEditorLease(42, std::move(root_document));

  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  EXPECT_EQ(DocumentHlsJson(Working()->Document()).dump(), stored_bytes);

  nlohmann::json table = nlohmann::json::array();
  for (int i = 0; i < alcedo::kHlsHueBinCount; ++i) {
    table.push_back(i == 1 ? nlohmann::json::array({0.0, 0.0, -0.03})
                           : nlohmann::json::array({0.0, 0.0, 0.0}));
  }
  const nlohmann::json write   = {{"HLS",
                                   {{"hue_bins", alcedo::kHlsNamedBandHues},
                                    {"hls_adj_table", table},
                                    {"h_range_table", alcedo::kHlsNamedBandWidths},
                                    {"target_hls", {40.0, 0.5, 0.5}},
                                    {"hls_adj", {0.0, 0.0, -0.03}},
                                    {"h_range", 21.0},
                                    {"l_range", 1.0},
                                    {"s_range", 1.0},
                                    {"band_formula", 2}}}};
  auto                 settled = WithColorGradeTarget({"hls", write.dump(), true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, settled, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;
  EXPECT_EQ(DocumentHlsJson(Working()->Document()).at("hue_bins"),
            nlohmann::json(alcedo::kHlsNamedBandHues));
  EXPECT_EQ(DocumentHlsJson(Working()->Document()).at("band_formula"), 2);

  // The before value has no band_formula: the undo restores the weighted mean and the bytes.
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(DocumentHlsJson(Working()->Document()).dump(), stored_bytes);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_EQ(DocumentHlsJson(Working()->Document()).at("hue_bins"),
            nlohmann::json(alcedo::kHlsNamedBandHues));
}

auto DocumentSaturation(const alcedo::PipelineDocument& document) -> float {
  nlohmann::json json;
  std::string    error;
  EXPECT_TRUE(alcedo::ReadEditorParameterJson(
      document, ColorGradeFieldTarget("saturation", "grade.primary"), &json, &error))
      << error;
  return json.at("saturation").get<float>();
}

auto DocumentOdtMethod(const alcedo::PipelineDocument& document) -> std::string {
  return document.Drt()->Params().OutputTransformJson().at("method").get<std::string>();
}

TEST_F(EditorDocumentHistoryTest, FilmPrintEntryResetsImportSaturationInOneUndoStep) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto method_before = DocumentOdtMethod(Working()->Document());
  ASSERT_NE(method_before, "film_print");
  EXPECT_FLOAT_EQ(DocumentSaturation(Working()->Document()), alcedo::kDefaultPipelineSaturation);

  auto film = WithDrtPostTarget({"odt", R"({"method":"film_print"})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, film, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, film, &error)) << error;
  EXPECT_EQ(DocumentOdtMethod(Working()->Document()), "film_print");
  EXPECT_FLOAT_EQ(DocumentSaturation(Working()->Document()), alcedo::kFilmPrintEntrySaturation);

  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(DocumentOdtMethod(Working()->Document()), method_before);
  EXPECT_FLOAT_EQ(DocumentSaturation(Working()->Document()), alcedo::kDefaultPipelineSaturation);
  EXPECT_FALSE(Head().has_value());

  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_EQ(DocumentOdtMethod(Working()->Document()), "film_print");
  EXPECT_FLOAT_EQ(DocumentSaturation(Working()->Document()), alcedo::kFilmPrintEntrySaturation);
}

TEST_F(EditorDocumentHistoryTest, FilmPrintEntryKeepsSaturationThatTheUserSelected) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  auto user = WithColorGradeTarget({"saturation", R"({"saturation":1.6})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, user, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, user, &error)) << error;

  auto film = WithDrtPostTarget({"odt", R"({"method":"film_print"})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, film, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, film, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentSaturation(Working()->Document()), 1.6f);
}

TEST_F(EditorDocumentHistoryTest, FilmPrintControlsAndOtherMethodsLeaveSaturation) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  auto aces = WithDrtPostTarget({"odt", R"({"method":"aces_2_0"})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, aces, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, aces, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentSaturation(Working()->Document()), alcedo::kDefaultPipelineSaturation);

  auto film = WithDrtPostTarget({"odt", R"({"method":"film_print"})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, film, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, film, &error)) << error;

  // The user raises it on the film print. A later control of the same method keeps that value.
  auto user = WithColorGradeTarget({"saturation", R"({"saturation":1.3})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, user, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, user, &error)) << error;
  auto control =
      WithDrtPostTarget({"odt",
                         R"({"method":"film_print","film_print":{"negative":"kodak_gold_200"}})",
                         true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, control, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, control, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentSaturation(Working()->Document()), 1.3f);
}

TEST_F(EditorDocumentHistoryTest, IncompleteLaterPatchRejectedLeavesLockedDocumentUnchanged) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  auto first = WithColorGradeTarget({"exposure", R"({"exposure_ev":2.0})", false});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, first, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 2.0f);

  auto missing_node = WithColorGradeTarget({"contrast", R"({"contrast":40.0})", false});
  missing_node.target.node_id = alcedo::NodeId{};
  EXPECT_FALSE(history_.CaptureAdjustmentBeforePreview(handle, missing_node, &error));
  EXPECT_EQ(error, "Editor parameter target requires node_id");
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 2.0f);
  EXPECT_FALSE(Head().has_value());
}

TEST_F(EditorDocumentHistoryTest, JournalAppendFailureRestoresDocumentExposureEv) {
  history_.SetServices(
      EditorSessionHistoryPort::Services{[bad = journal_path_.parent_path() / "not-a-directory"](
                                             sl_element_id_t) { return bad / "image-42.wal"; }});
  {
    std::ofstream blocker(journal_path_.parent_path() / "not-a-directory", std::ios::binary);
    ASSERT_TRUE(blocker.is_open());
    blocker << "block";
  }
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  auto settled = WithColorGradeTarget({"exposure", R"({"exposure_ev":2.25})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, settled, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 2.25f);
  EXPECT_FALSE(history_.CommitAdjustment(handle, settled, &error));
  EXPECT_FALSE(error.empty());
  EXPECT_FALSE(Head().has_value());
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"),
                  alcedo::kDefaultPipelineExposureEv);
  std::error_code ec;
  std::filesystem::remove(journal_path_.parent_path() / "not-a-directory", ec);
}

TEST_F(EditorDocumentHistoryTest, CaptureAppliesTypedScalarWriteWhenParamsJsonIsEmpty) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  auto patch = WithColorGradeTarget(test::ScalarPatch("exposure", 2.25f, true));
  patch.params_json.clear();
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, patch, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 2.25f);
  ASSERT_TRUE(history_.CommitAdjustment(handle, patch, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 2.25f);
}

TEST_F(EditorDocumentHistoryTest, DiscardUncommittedPreviewRestoresDocumentExposureEv) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  auto preview = WithColorGradeTarget({"exposure", R"({"exposure_ev":2.25})", false});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, preview, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 2.25f);
  ASSERT_TRUE(history_.DiscardUnmaterializedChanges(handle, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"),
                  alcedo::kDefaultPipelineExposureEv);
}

TEST_F(EditorDocumentHistoryTest, MaskTargetWriteIsRejected) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before_hash = alcedo::CanonicalPipelineDocumentJson(Working()->Document());
  alcedo::EditorAdjustmentPatch patch = test::ScalarPatch("exposure", 3.0f);
  patch.target.owner_kind             = alcedo::EditorParameterOwnerKind::ColorGradeMask;
  patch.target.node_id                = alcedo::NodeId{"grade.primary"};
  patch.target.adjustment_instance_id = alcedo::AdjustmentInstanceId{"grade.primary.exposure"};
  patch.target.mask_id                = "mask.1";
  patch.target.field_key              = "exposure";
  EXPECT_FALSE(history_.CaptureAdjustmentBeforePreview(handle, patch, &error));
  EXPECT_EQ(error, "Mask parameter targets are rejected until NM3");
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), before_hash);
  EXPECT_FALSE(Head().has_value());
}

TEST_F(EditorDocumentHistoryTest, InvalidParameterLeavesLiveValueAndHistoryHeadUnchanged) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before = Working()->Document().ToJson();
  auto       bad    = WithColorGradeTarget({"exposure", R"({"exposure_ev":"bad"})", false});
  EXPECT_FALSE(history_.CaptureAdjustmentBeforePreview(handle, bad, &error));
  EXPECT_EQ(Working()->Document().ToJson(), before);
  EXPECT_FALSE(Head().has_value());
  EXPECT_EQ(Graph()->CommitCount(), 0u);

  auto valid = WithColorGradeTarget({"exposure", R"({"exposure_ev":2.0})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, valid, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, valid, &error)) << error;
  const auto head    = Head();
  const auto count   = Graph()->CommitCount();
  auto       preview = WithColorGradeTarget({"exposure", R"({"exposure_ev":3.0})", false});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, preview, &error)) << error;
  bad.settled = true;
  EXPECT_FALSE(history_.CommitAdjustment(handle, bad, &error));
  EXPECT_EQ(Head(), head);
  EXPECT_EQ(Graph()->CommitCount(), count);
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 3.0f);
  ASSERT_TRUE(history_.CommitAdjustment(handle, preview, &error)) << error;
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 2.0f);
}

TEST_F(EditorDocumentHistoryTest,
       RejectedFirstPatchDoesNotLockTargetAndHistoryUsesNormalizedModelValues) {
  AddColorGradeToRoot(NodeId{"grade.extra"});
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  auto bad = WithColorGradeTarget({"exposure", R"({"exposure_ev":null})", false});
  EXPECT_FALSE(history_.CaptureAdjustmentBeforePreview(handle, bad, &error));
  auto valid = WithColorGradeTarget({"exposure", R"({"exposure_ev":100.0})", true}, "grade.extra");
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, valid, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, valid, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 1.5f);
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.extra"), 16.0f);
  const auto  head      = *Head();
  const auto  payload   = PipelineEditBatch::FromJSON(Graph()->GetCommit(head).GetPayloadJSON());
  const auto* parameter = std::get_if<SetParameterChange>(&payload.changes.front());
  ASSERT_NE(parameter, nullptr);
  EXPECT_EQ(parameter->before_value.at("exposure_ev"), 0.0);
  EXPECT_EQ(parameter->after_value.at("exposure_ev"), 16.0);
  // A different raw request normalizes to the same value, so it cannot produce another commit.
  valid.write = alcedo::EditorScalarWrite{20.0f};
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, valid, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, valid, &error)) << error;
  EXPECT_EQ(Head(), head);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.extra"), 0.0f);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.extra"), 16.0f);
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 1.5f);
}

// History writes take no render lock: a render reads the preview snapshot taken at its dispatch.
// Each write publishes a new snapshot, and every earlier snapshot keeps the values it was taken
// with, so a render in flight never sees a partly applied write.
TEST_F(EditorDocumentHistoryTest, PreviewCommitUndoRedoAndCancelLeaveEarlierPreviewsUnchanged) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto patch       = WithColorGradeTarget({"exposure", R"({"exposure_ev":2.5})", true});
  const auto run_checked = [&](auto action, float before, float after) {
    const auto earlier = Working();
    ASSERT_NE(earlier, nullptr);
    EXPECT_FLOAT_EQ(DocumentExposureEv(earlier->Document(), "grade.primary"), before);
    std::string local_error;
    EXPECT_TRUE(action(&local_error)) << local_error;
    const auto published = Working();
    ASSERT_NE(published, nullptr);
    EXPECT_FLOAT_EQ(DocumentExposureEv(published->Document(), "grade.primary"), after);
    EXPECT_FLOAT_EQ(DocumentExposureEv(earlier->Document(), "grade.primary"), before)
        << "a published preview snapshot is immutable";
  };
  run_checked([&](auto* e) { return history_.CaptureAdjustmentBeforePreview(handle, patch, e); },
              1.5f, 2.5f);
  run_checked([&](auto* e) { return history_.CommitAdjustment(handle, patch, e); }, 2.5f, 2.5f);
  run_checked([&](auto* e) { return history_.Undo(handle, e); }, 2.5f, 1.5f);
  run_checked([&](auto* e) { return history_.Redo(handle, e); }, 1.5f, 2.5f);
  const auto preview = WithColorGradeTarget({"exposure", R"({"exposure_ev":3.0})", false});
  run_checked([&](auto* e) { return history_.CaptureAdjustmentBeforePreview(handle, preview, e); },
              2.5f, 3.0f);
  run_checked([&](auto* e) { return history_.DiscardUnmaterializedChanges(handle, e); }, 3.0f,
              1.5f);
}

TEST_F(EditorDocumentHistoryTest, TypedUndoAfterHistoryReleaseRestoresDocumentFromStoredBatch) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  auto patch = WithColorGradeTarget({"exposure", R"({"exposure_ev":2.5})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, patch, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, patch, &error)) << error;
  history_.Release(handle);
  const auto reopened = history_.Acquire(42, &error);
  ASSERT_TRUE(reopened.valid) << error;
  const auto head = Head();
  ASSERT_TRUE(history_.Undo(reopened, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 1.5f);
  EXPECT_NE(Head(), head);
}

auto DocumentDevelopPayload(const alcedo::PipelineDocument& document) -> alcedo::DevelopPayload {
  const auto* develop = document.Develop();
  EXPECT_NE(develop, nullptr);
  return develop == nullptr ? alcedo::DevelopPayload{} : develop->Params().Params();
}

/// Regression: RAW import re-binds the Develop camera profile and as-shot white
/// balance outside history. White balance, lens and RAW decode commits store the
/// whole shared Develop JSON, so a strict whole-JSON match made every earlier
/// commit impossible to undo after a re-bind. Undo and redo must match and write
/// only the keys the field owns, and keep the re-bound import data.
TEST_F(EditorDocumentHistoryTest, DevelopCameraProfileRebindDoesNotBlockWhiteBalanceUndoRedo) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto root    = DocumentDevelopPayload(Working()->Document());

  const auto preview = test::PatchFromJson(
      "color_temp", R"({"wb_mode":"custom","custom_cct":7200.0,"custom_tint":4.0})", false);
  const auto settled = test::PatchFromJson(
      "color_temp", R"({"wb_mode":"custom","custom_cct":7200.0,"custom_tint":4.0})", true);
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, preview, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;
  const auto lens_preview = test::PatchFromJson("lens_calib", R"({"apply_tca":true})", false);
  const auto lens_settled = test::PatchFromJson("lens_calib", R"({"apply_tca":true})", true);
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, lens_preview, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, lens_settled, &error)) << error;

  // Simulate the RAW color context re-bind that happens outside history: the editor reopens the
  // image with the same history and a re-bound Develop camera profile.
  auto rebound                              = DocumentDevelopPayload(Working()->Document());
  rebound.as_shot_cct                  = root.as_shot_cct + 321.0f;
  rebound.as_shot_tint                 = root.as_shot_tint + 3.0f;
  rebound.camera_profile.cam_mul[0]    = root.camera_profile.cam_mul[0] + 0.5f;
  rebound.camera_profile.color_matrix_1_cct = root.camera_profile.color_matrix_1_cct + 100.0;
  ReleaseIntoLease(handle);
  lease_.document_->Develop()->Params().ReplaceParams(rebound);
  const auto reopened = history_.Acquire(42, &error);
  ASSERT_TRUE(reopened.valid) << error;

  ASSERT_TRUE(history_.Undo(reopened, &error)) << error;
  ASSERT_TRUE(history_.Undo(reopened, &error)) << error;
  auto undone = DocumentDevelopPayload(Working()->Document());
  EXPECT_EQ(undone.wb_mode, root.wb_mode);
  EXPECT_FLOAT_EQ(undone.custom_cct, root.custom_cct);
  EXPECT_FLOAT_EQ(undone.custom_tint, root.custom_tint);
  EXPECT_EQ(undone.apply_tca, root.apply_tca);
  EXPECT_FLOAT_EQ(undone.as_shot_cct, rebound.as_shot_cct);
  EXPECT_FLOAT_EQ(undone.as_shot_tint, rebound.as_shot_tint);
  EXPECT_FLOAT_EQ(undone.camera_profile.cam_mul[0], rebound.camera_profile.cam_mul[0]);
  EXPECT_DOUBLE_EQ(undone.camera_profile.color_matrix_1_cct,
                   rebound.camera_profile.color_matrix_1_cct);

  ASSERT_TRUE(history_.Redo(reopened, &error)) << error;
  ASSERT_TRUE(history_.Redo(reopened, &error)) << error;
  auto redone = DocumentDevelopPayload(Working()->Document());
  EXPECT_EQ(redone.wb_mode, "custom");
  EXPECT_FLOAT_EQ(redone.custom_cct, 7200.0f);
  EXPECT_FLOAT_EQ(redone.custom_tint, 4.0f);
  EXPECT_TRUE(redone.apply_tca);
  EXPECT_FLOAT_EQ(redone.as_shot_cct, rebound.as_shot_cct);
  EXPECT_FLOAT_EQ(redone.camera_profile.cam_mul[0], rebound.camera_profile.cam_mul[0]);
}

/// A drift in a key the field owns is still a real conflict: undo fails and leaves
/// the document and working head unchanged.
TEST_F(EditorDocumentHistoryTest, OwnedWhiteBalanceDriftStillRejectsUndo) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto settled =
      test::PatchFromJson("color_temp", R"({"wb_mode":"custom","custom_cct":7200.0})", true);
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, settled, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;
  auto drifted       = DocumentDevelopPayload(Working()->Document());
  drifted.custom_cct = 5100.0f;
  ReleaseIntoLease(handle);
  lease_.document_->Develop()->Params().ReplaceParams(drifted);
  const auto reopened = history_.Acquire(42, &error);
  ASSERT_TRUE(reopened.valid) << error;
  const auto head = Head();

  EXPECT_FALSE(history_.Undo(reopened, &error));
  EXPECT_NE(error.find("does not match stored values"), std::string::npos) << error;
  EXPECT_EQ(Head(), head);
  EXPECT_FLOAT_EQ(DocumentDevelopPayload(Working()->Document()).custom_cct, 5100.0f);
}

TEST_F(EditorDocumentHistoryTest, PostControlTargetsDrtAndRestoresOnUndo) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_NE(Working(), nullptr);
  const auto filled =
      alcedo::CompleteCurrentPanelParameterTarget(Working()->Document(), "clarity", &error);
  ASSERT_TRUE(filled.has_value()) << error;
  EXPECT_EQ(filled->owner_kind, alcedo::EditorParameterOwnerKind::DrtPost);
  EXPECT_EQ(filled->node_id, alcedo::NodeId{"drt"});
  EXPECT_EQ(filled->adjustment_instance_id, alcedo::AdjustmentInstanceId{"drt.clarity"});
  EXPECT_FLOAT_EQ(DocumentClarity(Working()->Document()), 0.0f);

  alcedo::EditorAdjustmentPatch unspecified = test::ScalarPatch("clarity", 25.0f);
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, unspecified, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentClarity(Working()->Document()), 25.0f);

  auto preview = WithDrtPostTarget({"clarity", R"({"clarity":40.0})", false});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, preview, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentClarity(Working()->Document()), 40.0f);

  auto settled = WithDrtPostTarget({"clarity", R"({"clarity":40.0})", true});
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentClarity(Working()->Document()), 40.0f);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentClarity(Working()->Document()), 0.0f);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentClarity(Working()->Document()), 40.0f);

  const auto restored = alcedo::PipelineDocument::FromJson(Working()->Document().ToJson());
  EXPECT_FLOAT_EQ(DocumentClarity(restored), 40.0f);
  EXPECT_EQ(restored.PrimaryGrade()->FindAdjustmentByType(alcedo::type_ids::Clarity()), nullptr);
}

auto BackboneNodeIds(const alcedo::PipelineDocument& document) -> std::vector<std::string> {
  std::vector<std::string> ids;
  const auto*              node = static_cast<const alcedo::INodeModel*>(document.Develop());
  while (node != nullptr) {
    ids.emplace_back(node->Id().Value());
    const auto* edge = alcedo::FindSceneImageSuccessor(document.Graph(), node->Id());
    if (edge == nullptr) {
      break;
    }
    node = document.Graph().FindNode(edge->to_node);
  }
  return ids;
}

auto CommitCapturedAddColorGrade(EditorSessionHistoryPort&               history,
                                 const alcedo::EditorHistoryGuardHandle& handle,
                                 const alcedo::PipelineDocument&         document,
                                 const alcedo::NodeId& before_node_id, const alcedo::NodeId& new_id,
                                 std::string* error) -> bool {
  try {
    auto change = alcedo::CaptureAddColorGradeChange(document, before_node_id, new_id);
    return history.CommitPipelineEditBatch(handle, alcedo::MakeAddColorGradeBatch(std::move(change)),
                                           error);
  } catch (const std::exception& ex) {
    if (error != nullptr) {
      *error = ex.what();
    }
    return false;
  }
}

auto CommitCapturedRemoveColorGrade(EditorSessionHistoryPort&               history,
                                    const alcedo::EditorHistoryGuardHandle& handle,
                                    const alcedo::PipelineDocument&         document,
                                    const alcedo::NodeId& node_id, std::string* error) -> bool {
  try {
    auto change = alcedo::CaptureRemoveColorGradeChange(document, node_id);
    return history.CommitPipelineEditBatch(
        handle, alcedo::MakeRemoveColorGradeBatch(std::move(change)), error);
  } catch (const std::exception& ex) {
    if (error != nullptr) {
      *error = ex.what();
    }
    return false;
  }
}

auto CommitCapturedReconnectColorGrade(EditorSessionHistoryPort&               history,
                                       const alcedo::EditorHistoryGuardHandle& handle,
                                       const alcedo::PipelineDocument&         document,
                                       const alcedo::NodeId&                   node_id,
                                       const alcedo::NodeId&                   new_predecessor_id,
                                       const alcedo::NodeId& new_successor_id, std::string* error)
    -> bool {
  try {
    auto change = alcedo::CaptureReconnectColorGradeChange(document, node_id, new_predecessor_id,
                                                           new_successor_id);
    return history.CommitPipelineEditBatch(
        handle, alcedo::MakeReconnectColorGradeBatch(std::move(change)), error);
  } catch (const std::exception& ex) {
    if (error != nullptr) {
      *error = ex.what();
    }
    return false;
  }
}

TEST_F(EditorDocumentHistoryTest, AddGradeUndoRedoPreservesStableIdsAndCleanValues) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_TRUE(CommitCapturedAddColorGrade(history_, handle, Working()->Document(),
                                          alcedo::NodeId{"drt"}, alcedo::NodeId{"grade.extra"},
                                          &error))
      << error;
  const auto* extra = WorkingGrade(alcedo::NodeId{"grade.extra"});
  ASSERT_NE(extra, nullptr);
  const auto stored = extra->ToJson();
  EXPECT_TRUE(extra->Enabled());
  EXPECT_FLOAT_EQ(extra->Mix(), 1.0f);
  EXPECT_EQ(extra->DisplayName(), "Color Grade 2");
  EXPECT_EQ(Working()->Document().NextColorGradeNameNumber(), 3u);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().Graph().FindNode(alcedo::NodeId{"grade.extra"}), nullptr);
  EXPECT_EQ(Working()->Document().NextColorGradeNameNumber(), 2u);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  const auto* restored = WorkingGrade(alcedo::NodeId{"grade.extra"});
  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(restored->ToJson(), stored);
  EXPECT_EQ(restored->DisplayName(), "Color Grade 2");
  EXPECT_EQ(Working()->Document().NextColorGradeNameNumber(), 3u);
}

TEST_F(EditorDocumentHistoryTest, DeleteGradeUndoRestoresNodeMasksAndExactEdges) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_TRUE(CommitCapturedAddColorGrade(history_, handle, Working()->Document(),
                                          alcedo::NodeId{"drt"}, alcedo::NodeId{"grade.extra"},
                                          &error))
      << error;
  ASSERT_TRUE(history_.AddMask(
      handle, alcedo::NodeId{"grade.extra"},
      alcedo::grade_mask_test::MakeRadialMask(alcedo::MaskId{"mask.radial"}), 0, &error))
      << error;
  ASSERT_TRUE(history_.AddMask(
      handle, alcedo::NodeId{"grade.extra"},
      alcedo::grade_mask_test::MakeLinearGradientMask(alcedo::MaskId{"mask.linear"}), 1, &error))
      << error;
  const auto* extra = WorkingGrade(alcedo::NodeId{"grade.extra"});
  ASSERT_NE(extra, nullptr);
  ASSERT_EQ(extra->MaskCount(), 2u);
  const auto node_json = extra->ToJson();
  const auto incoming  = *alcedo::FindSceneImagePredecessor(Working()->Document().Graph(),
                                                            alcedo::NodeId{"grade.extra"});
  const auto outgoing  = *alcedo::FindSceneImageSuccessor(Working()->Document().Graph(),
                                                          alcedo::NodeId{"grade.extra"});
  ASSERT_TRUE(CommitCapturedRemoveColorGrade(history_, handle, Working()->Document(),
                                             alcedo::NodeId{"grade.extra"}, &error))
      << error;
  EXPECT_EQ(Working()->Document().Graph().FindNode(alcedo::NodeId{"grade.extra"}), nullptr);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  const auto* restored = WorkingGrade(alcedo::NodeId{"grade.extra"});
  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(restored->ToJson().dump(), node_json.dump());
  EXPECT_EQ(alcedo::FindSceneImagePredecessor(Working()->Document().Graph(),
                                              alcedo::NodeId{"grade.extra"})
                ->from_node,
            incoming.from_node);
  EXPECT_EQ(alcedo::FindSceneImagePredecessor(Working()->Document().Graph(),
                                              alcedo::NodeId{"grade.extra"})
                ->to_node,
            incoming.to_node);
  EXPECT_EQ(
      alcedo::FindSceneImageSuccessor(Working()->Document().Graph(), alcedo::NodeId{"grade.extra"})
          ->to_node,
      outgoing.to_node);
}

TEST_F(EditorDocumentHistoryTest, ReconnectUndoRedoRestoresBackboneOrder) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_TRUE(CommitCapturedAddColorGrade(history_, handle, Working()->Document(),
                                          alcedo::NodeId{"drt"}, alcedo::NodeId{"grade.a"}, &error))
      << error;
  ASSERT_TRUE(CommitCapturedAddColorGrade(history_, handle, Working()->Document(),
                                          alcedo::NodeId{"drt"}, alcedo::NodeId{"grade.b"}, &error))
      << error;
  const auto before = BackboneNodeIds(Working()->Document());
  ASSERT_TRUE(CommitCapturedReconnectColorGrade(
      history_, handle, Working()->Document(), alcedo::NodeId{"grade.b"}, alcedo::NodeId{"develop"},
      alcedo::NodeId{"grade.primary"}, &error))
      << error;
  const auto moved = BackboneNodeIds(Working()->Document());
  EXPECT_NE(moved, before);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(BackboneNodeIds(Working()->Document()), before);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_EQ(BackboneNodeIds(Working()->Document()), moved);
}

TEST_F(EditorDocumentHistoryTest, InvalidReconnectLeavesDocumentHashAndHistoryHeadUnchanged) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_TRUE(CommitCapturedAddColorGrade(history_, handle, Working()->Document(),
                                          alcedo::NodeId{"drt"}, alcedo::NodeId{"grade.b"}, &error))
      << error;
  const auto before_hash  = alcedo::CanonicalPipelineDocumentJson(Working()->Document());
  const auto before_count = Graph()->CommitCount();
  const auto before_head  = Head();
  EXPECT_FALSE(CommitCapturedReconnectColorGrade(
      history_, handle, Working()->Document(), alcedo::NodeId{"grade.primary"},
      alcedo::NodeId{"develop"}, alcedo::NodeId{"drt"}, &error));
  EXPECT_FALSE(error.empty());
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), before_hash);
  EXPECT_EQ(Graph()->CommitCount(), before_count);
  EXPECT_EQ(Head(), before_head);
}

TEST_F(EditorDocumentHistoryTest, RenameCreatesHistoryWithoutRenderIntent) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto count = Graph()->CommitCount();
  ASSERT_TRUE(history_.RenameColorGrade(handle, alcedo::NodeId{"grade.primary"}, "Look A", &error))
      << error;
  EXPECT_EQ(Graph()->CommitCount(), count + 1);
  const auto* grade = WorkingGrade(alcedo::NodeId{"grade.primary"});
  ASSERT_NE(grade, nullptr);
  EXPECT_EQ(grade->DisplayName(), "Look A");
  EXPECT_FALSE(history_.LastPublishedRenderReason().has_value());
}

TEST_F(EditorDocumentHistoryTest, NodeDeletionLockHistoryRoundTripHasNoRenderIntent) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto count    = Graph()->CommitCount();
  const auto grade_id = alcedo::NodeId{"grade.primary"};
  ASSERT_TRUE(history_.SetColorGradeDeletionProtected(handle, grade_id, false, &error)) << error;
  const auto* grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_FALSE(grade->DeletionProtected());
  EXPECT_EQ(Graph()->CommitCount(), count + 1);
  EXPECT_FALSE(history_.LastPublishedRenderReason().has_value());
  ASSERT_TRUE(history_.SetColorGradeDeletionProtected(handle, grade_id, true, &error)) << error;
  EXPECT_EQ(Graph()->CommitCount(), count + 2);
  EXPECT_FALSE(history_.LastPublishedRenderReason().has_value());
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_FALSE(grade->DeletionProtected());
  EXPECT_EQ(Graph()->CommitCount(), count + 2);
  EXPECT_FALSE(history_.LastPublishedRenderReason().has_value());
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_TRUE(grade->DeletionProtected());
  EXPECT_EQ(Graph()->CommitCount(), count + 2);
  EXPECT_FALSE(history_.LastPublishedRenderReason().has_value());
}

TEST_F(EditorDocumentHistoryTest, SameValueNodeLockPreservesHistoryAndClearsStaleRenderReason) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto count        = Graph()->CommitCount();
  const auto before_head  = Head();
  bool       changed      = true;
  ASSERT_TRUE(history_.SetColorGradeDeletionProtected(
      handle, alcedo::NodeId{"grade.primary"}, true, &error, &changed)) << error;
  EXPECT_FALSE(changed);
  EXPECT_EQ(Graph()->CommitCount(), count);
  EXPECT_EQ(Head(), before_head);
  EXPECT_FALSE(history_.LastPublishedRenderReason().has_value());
}

// Issue #930: hiding a Color Grade is one commit that renders, keeps the node on the backbone,
// and round-trips through Undo/Redo; an equal value is a no-op that clears a stale render reason.
TEST_F(EditorDocumentHistoryTest, NodeVisibilityHistoryRoundTripRendersAndSkipsEqualValues) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto count       = Graph()->CommitCount();
  const auto grade_id    = alcedo::NodeId{"grade.primary"};
  const auto before_head = Head();
  bool       changed     = true;
  ASSERT_TRUE(history_.SetColorGradeEnabled(handle, grade_id, true, &error, &changed)) << error;
  EXPECT_FALSE(changed);
  EXPECT_EQ(Graph()->CommitCount(), count);
  EXPECT_EQ(Head(), before_head);
  EXPECT_FALSE(history_.LastPublishedRenderReason().has_value());

  ASSERT_TRUE(history_.SetColorGradeEnabled(handle, grade_id, false, &error, &changed)) << error;
  EXPECT_TRUE(changed);
  EXPECT_EQ(Graph()->CommitCount(), count + 1);
  const auto* grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_FALSE(grade->Enabled());
  const auto backbone = Working()->Document().Graph().ImageBackboneNodeIds();
  EXPECT_NE(std::find(backbone.begin(), backbone.end(), grade_id), backbone.end());
  ASSERT_TRUE(history_.LastPublishedRenderReason().has_value());
  EXPECT_EQ(*history_.LastPublishedRenderReason(), alcedo::EditorRenderReason::SettledAdjustment);

  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_TRUE(grade->Enabled());
  EXPECT_TRUE(history_.LastPublishedRenderReason().has_value());
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_FALSE(grade->Enabled());
  EXPECT_EQ(Graph()->CommitCount(), count + 1);
}

TEST_F(EditorDocumentHistoryTest, MaskCreationUndoRedoRestoresExactIdentity) {
  std::string error;
  const auto handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto   grade_id = Working()->Document().DefaultGradeId();
  const MaskId mask_id{"mask.created"};
  ASSERT_TRUE(history_.AddMask(handle, grade_id,
                               grade_mask_test::MakeRadialMask(mask_id), 0, &error)) << error;
  // Masks are never deletion-protected; only the owning Color Grade can lock.
  EXPECT_FALSE(Working()->Document().PrimaryGrade()->FindMask(mask_id)->deletion_protected);
  const auto created = Working()->Document().ToJson();
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().PrimaryGrade()->FindMask(mask_id), nullptr);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().ToJson(), created);
}

TEST_F(EditorDocumentHistoryTest, MixedLockAndPixelBatchRequestsRenderThroughUndoRedo) {
  std::string error;
  const auto handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto grade_id = Working()->Document().DefaultGradeId();
  auto batch = PipelineEditBatch::Make(PipelineEditOperationKind::Paste,
      {SetNodeDeletionProtectionChange{grade_id, true, false},
       SetNodeMixChange{grade_id, 1.0f, 0.5f}}, "history.operation.paste");
  ASSERT_TRUE(history_.CommitPipelineEditBatch(handle, std::move(batch), &error)) << error;
  EXPECT_FALSE(Working()->Document().PrimaryGrade()->DeletionProtected());
  EXPECT_FLOAT_EQ(Working()->Document().PrimaryGrade()->Mix(), 0.5f);
  EXPECT_TRUE(history_.LastPublishedRenderReason().has_value());
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_TRUE(Working()->Document().PrimaryGrade()->DeletionProtected());
  EXPECT_FLOAT_EQ(Working()->Document().PrimaryGrade()->Mix(), 1.0f);
  EXPECT_TRUE(history_.LastPublishedRenderReason().has_value());
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_FALSE(Working()->Document().PrimaryGrade()->DeletionProtected());
  EXPECT_FLOAT_EQ(Working()->Document().PrimaryGrade()->Mix(), 0.5f);
  EXPECT_TRUE(history_.LastPublishedRenderReason().has_value());
}

TEST_F(EditorDocumentHistoryTest, MultipleMaskRemovalRejectsBeforePartialMutation) {
  std::string error;
  const auto handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto   grade_id = Working()->Document().DefaultGradeId();
  const MaskId first{"mask.first"};
  const MaskId second{"mask.second"};
  ASSERT_TRUE(history_.AddMask(handle, grade_id,
                               grade_mask_test::MakeRadialMask(first), 0, &error)) << error;
  ASSERT_TRUE(history_.AddMask(handle, grade_id,
                               grade_mask_test::MakeRadialMask(second), 1, &error)) << error;
  const auto* grade  = WorkingGrade(grade_id);
  const auto  before = Working()->Document().ToJson();
  const auto  head   = Head();
  const auto  count  = Graph()->CommitCount();
  // A batch that removes an unknown Mask must reject atomically before any
  // mutation is applied.
  const auto missing_json =
      MaskModelToJson(grade_mask_test::MakeRadialMask(MaskId{"mask.missing"}));
  auto batch = PipelineEditBatch::Make(PipelineEditOperationKind::Paste,
      {RemoveMaskChange{grade_id, first, MaskModelToJson(*grade->FindMask(first)), 0},
       RemoveMaskChange{grade_id, MaskId{"mask.missing"}, missing_json, 0}},
      "history.operation.paste");
  EXPECT_FALSE(history_.CommitPipelineEditBatch(handle, std::move(batch), &error));
  EXPECT_NE(error.find("mask.missing"), std::string::npos);
  EXPECT_EQ(Working()->Document().ToJson(), before);
  EXPECT_EQ(Head(), head);
  EXPECT_EQ(Graph()->CommitCount(), count);
}

TEST_F(EditorDocumentHistoryTest, MaskProtectionFlagRoundTripsAcrossUndoAndRedo) {
  // The persisted Mask flag is inert for deletion, but documents and history
  // keep round-tripping it so older projects replay faithfully.
  std::string error;
  const auto handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto grade_id = alcedo::NodeId{"grade.primary"};
  const auto mask_id = alcedo::MaskId{"mask.radial"};
  ASSERT_TRUE(history_.AddMask(handle, grade_id,
                               alcedo::grade_mask_test::MakeRadialMask(mask_id), 0, &error)) << error;
  const auto* grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  const auto revision = grade->MaskContentRevision(mask_id);
  const auto count    = Graph()->CommitCount();
  ASSERT_TRUE(history_.LastPublishedRenderReason().has_value());
  EXPECT_FALSE(grade->FindMask(mask_id)->deletion_protected);

  ASSERT_TRUE(history_.SetMaskField(handle, grade_id, mask_id,
                                    "deletion_protected", true, &error)) << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_TRUE(grade->FindMask(mask_id)->deletion_protected);
  EXPECT_EQ(grade->MaskContentRevision(mask_id), revision);
  EXPECT_EQ(Graph()->CommitCount(), count + 1);
  EXPECT_FALSE(history_.LastPublishedRenderReason().has_value());
  const auto flagged_head = Head();
  // A same-value write is a no-op: no commit, no render reason.
  ASSERT_TRUE(history_.SetMaskField(handle, grade_id, mask_id,
                                    "deletion_protected", true, &error)) << error;
  EXPECT_EQ(Graph()->CommitCount(), count + 1);
  EXPECT_EQ(Head(), flagged_head);
  EXPECT_FALSE(history_.LastPublishedRenderReason().has_value());

  ASSERT_TRUE(history_.SetMaskField(handle, grade_id, mask_id,
                                    "deletion_protected", false, &error)) << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_FALSE(grade->FindMask(mask_id)->deletion_protected);
  EXPECT_EQ(grade->MaskContentRevision(mask_id), revision);
  EXPECT_EQ(Graph()->CommitCount(), count + 2);
  EXPECT_FALSE(history_.LastPublishedRenderReason().has_value());

  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_TRUE(grade->FindMask(mask_id)->deletion_protected);
  EXPECT_EQ(grade->MaskContentRevision(mask_id), revision);
  EXPECT_EQ(Graph()->CommitCount(), count + 2);
  EXPECT_FALSE(history_.LastPublishedRenderReason().has_value());
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_FALSE(grade->FindMask(mask_id)->deletion_protected);
  EXPECT_EQ(grade->MaskContentRevision(mask_id), revision);
  EXPECT_EQ(Graph()->CommitCount(), count + 2);
  EXPECT_FALSE(history_.LastPublishedRenderReason().has_value());
}

TEST_F(EditorDocumentHistoryTest, MaskRangeFieldsCommitRenderAndRoundTripAcrossUndoAndRedo) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto grade_id = alcedo::NodeId{"grade.primary"};
  const auto mask_id  = alcedo::MaskId{"mask.radial"};
  ASSERT_TRUE(history_.AddMask(handle, grade_id, alcedo::grade_mask_test::MakeRadialMask(mask_id),
                               0, &error))
      << error;
  const auto* grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  const auto                        revision = grade->MaskContentRevision(mask_id);
  const auto                        count    = Graph()->CommitCount();

  const alcedo::LuminanceRangeModel luminance{0.25f, 0.75f, 0.05f};
  const alcedo::ColorRangeModel     hue{330.0f, 30.0f, 12.0f};
  ASSERT_TRUE(history_.SetMaskField(handle, grade_id, mask_id, "luminance_range",
                                    alcedo::LuminanceRangeToJson(luminance), &error))
      << error;
  EXPECT_EQ(history_.LastPublishedRenderReason(), alcedo::EditorRenderReason::SettledMaskEdit);
  ASSERT_TRUE(history_.SetMaskField(handle, grade_id, mask_id, "color_range",
                                    alcedo::ColorRangeToJson(hue), &error))
      << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_EQ(grade->FindMask(mask_id)->luminance_range, luminance);
  EXPECT_EQ(grade->FindMask(mask_id)->color_range, hue);
  EXPECT_NE(grade->MaskContentRevision(mask_id), revision);
  EXPECT_EQ(Graph()->CommitCount(), count + 2);

  // An invalid range fails without a commit; writing the stored value again is a no-op.
  const auto head = Head();
  EXPECT_FALSE(history_.SetMaskField(handle, grade_id, mask_id, "luminance_range",
                                     {{"low", 0.75}, {"high", 0.25}, {"softness", 0.05}}, &error));
  ASSERT_TRUE(history_.SetMaskField(handle, grade_id, mask_id, "color_range",
                                    alcedo::ColorRangeToJson(hue), &error))
      << error;
  EXPECT_EQ(Head(), head);
  EXPECT_EQ(Graph()->CommitCount(), count + 2);

  // Both hue handles at the ends: the full range is stored as null.
  ASSERT_TRUE(history_.SetMaskField(handle, grade_id, mask_id, "color_range",
                                    {{"hue_start", 0.0}, {"hue_end", 360.0}, {"softness", 12.0}},
                                    &error))
      << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_FALSE(grade->FindMask(mask_id)->color_range.has_value());
  EXPECT_EQ(Graph()->CommitCount(), count + 3);

  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_EQ(grade->FindMask(mask_id)->color_range, hue);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_FALSE(grade->FindMask(mask_id)->luminance_range.has_value());
  EXPECT_FALSE(grade->FindMask(mask_id)->color_range.has_value());
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_EQ(grade->FindMask(mask_id)->luminance_range, luminance);
  EXPECT_EQ(grade->FindMask(mask_id)->color_range, hue);
}

TEST_F(EditorDocumentHistoryTest, AddRenameAndDeleteSnapshotsPresentTypedHistoryTitles) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_TRUE(CommitCapturedAddColorGrade(history_, handle, Working()->Document(),
                                          alcedo::NodeId{"drt"}, alcedo::NodeId{"grade.extra"},
                                          &error))
      << error;
  alcedo::EditorHistorySnapshot added;
  ASSERT_TRUE(history_.ReadHistorySnapshot(handle, &added, &error)) << error;
  ASSERT_FALSE(added.commits.empty());
  const auto add_pres = PresentEditorHistoryCommit(added.commits.front());
  EXPECT_EQ(added.commits.front().presentation_key, "history.operation.add_color_grade");
  EXPECT_EQ(add_pres.display_name.toStdString(), "Add Color Grade");
  EXPECT_EQ(add_pres.after_text.toStdString(), "Color Grade 2");

  ASSERT_TRUE(history_.RenameColorGrade(handle, alcedo::NodeId{"grade.extra"}, "Sky", &error))
      << error;
  alcedo::EditorHistorySnapshot renamed;
  ASSERT_TRUE(history_.ReadHistorySnapshot(handle, &renamed, &error)) << error;
  ASSERT_FALSE(renamed.commits.empty());
  const auto rename_pres = PresentEditorHistoryCommit(renamed.commits.front());
  EXPECT_EQ(renamed.commits.front().presentation_key, "history.operation.rename_color_grade");
  EXPECT_EQ(rename_pres.display_name.toStdString(), "Rename Color Grade");
  EXPECT_EQ(rename_pres.after_text.toStdString(), "Sky");

  ASSERT_TRUE(CommitCapturedRemoveColorGrade(history_, handle, Working()->Document(),
                                             alcedo::NodeId{"grade.extra"}, &error))
      << error;
  alcedo::EditorHistorySnapshot removed;
  ASSERT_TRUE(history_.ReadHistorySnapshot(handle, &removed, &error)) << error;
  ASSERT_FALSE(removed.commits.empty());
  const auto remove_pres = PresentEditorHistoryCommit(removed.commits.front());
  EXPECT_EQ(removed.commits.front().presentation_key, "history.operation.remove_color_grade");
  EXPECT_EQ(remove_pres.display_name.toStdString(), "Delete Color Grade");
  EXPECT_EQ(remove_pres.delta_text.toStdString(), "Sky");
}

TEST_F(EditorDocumentHistoryTest,
       AddJournalFailureRestoresDocumentHeadCounterAndPublishedRenderReason) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before_document = alcedo::CanonicalPipelineDocumentJson(Working()->Document());
  const auto before_head     = Head();
  const auto before_count    = Graph()->CommitCount();
  const auto before_counter  = Working()->Document().NextColorGradeNameNumber();
  const auto before_reason   = history_.LastPublishedRenderReason();
  ASSERT_TRUE(std::filesystem::create_directory(journal_path_));

  EXPECT_FALSE(CommitCapturedAddColorGrade(history_, handle, Working()->Document(),
                                           alcedo::NodeId{"drt"}, alcedo::NodeId{"grade.failed"},
                                           &error));
  EXPECT_EQ(error, "mini-Git journal file could not be opened for append");
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), before_document);
  EXPECT_EQ(Head(), before_head);
  EXPECT_EQ(Graph()->CommitCount(), before_count);
  EXPECT_EQ(Working()->Document().NextColorGradeNameNumber(), before_counter);
  EXPECT_EQ(Working()->Document().Graph().FindNode(alcedo::NodeId{"grade.failed"}), nullptr);
  EXPECT_EQ(history_.LastPublishedRenderReason(), before_reason);
}

TEST_F(EditorDocumentHistoryTest, MaskAddRemoveUndoRestoresValueAndDisplayIndex) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto grade_id = alcedo::NodeId{"grade.primary"};
  ASSERT_TRUE(history_.AddMask(handle, grade_id,
                               alcedo::grade_mask_test::MakeRadialMask(
                                   alcedo::MaskId{"mask.first"}),
                               0, &error))
      << error;
  ASSERT_TRUE(history_.AddMask(handle, grade_id,
                               alcedo::grade_mask_test::MakeRadialMask(alcedo::MaskId{"mask.radial"}),
                               1, &error))
      << error;
  ASSERT_TRUE(history_.AddMask(
      handle, grade_id, alcedo::grade_mask_test::MakeLinearGradientMask(alcedo::MaskId{"mask.linear"}),
      2, &error))
      << error;
  const auto* grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  ASSERT_EQ(grade->MaskCount(), 3u);
  EXPECT_EQ(grade->MaskAt(1).id, alcedo::MaskId{"mask.radial"});
  const auto radial_json = alcedo::MaskModelToJson(grade->MaskAt(1));
  ASSERT_TRUE(history_.RemoveMask(handle, grade_id, alcedo::MaskId{"mask.radial"}, &error)) << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_EQ(grade->MaskCount(), 2u);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  grade = WorkingGrade(grade_id);
  ASSERT_EQ(grade->MaskCount(), 3u);
  EXPECT_EQ(grade->MaskAt(1).id, alcedo::MaskId{"mask.radial"});
  EXPECT_EQ(alcedo::MaskModelToJson(grade->MaskAt(1)).dump(), radial_json.dump());
}

TEST_F(EditorDocumentHistoryTest, MaskSourceUndoRestoresExactVariantValues) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto grade_id = alcedo::NodeId{"grade.primary"};
  alcedo::RadialMaskSource radial;
  radial.center_x     = 0.25f;
  radial.major_radius = 0.4f;
  ASSERT_TRUE(history_.AddMask(handle, grade_id,
                               alcedo::grade_mask_test::MakeRadialMask(alcedo::MaskId{"mask.geo"},
                                                                      radial),
                               0, &error))
      << error;
  const auto* grade         = WorkingGrade(grade_id);
  const auto before_source = alcedo::MaskModelToJson(grade->MaskAt(0)).at("source");
  alcedo::LinearGradientMaskSource linear;
  linear.origin_x            = 0.1f;
  linear.transition_distance = 0.35f;
  auto linear_mask = alcedo::grade_mask_test::MakeLinearGradientMask(
      alcedo::MaskId{"mask.geo"}, linear);
  const auto after_source = alcedo::MaskModelToJson(linear_mask).at("source");
  ASSERT_TRUE(history_.ReplaceMaskSource(handle, grade_id, alcedo::MaskId{"mask.geo"}, after_source,
                                         &error))
      << error;
  grade = WorkingGrade(grade_id);
  ASSERT_NE(grade, nullptr);
  EXPECT_EQ(alcedo::MaskModelToJson(grade->MaskAt(0)).at("source").dump(), after_source.dump());
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  grade = WorkingGrade(grade_id);
  EXPECT_EQ(alcedo::MaskModelToJson(grade->MaskAt(0)).at("source").dump(), before_source.dump());
}

TEST_F(EditorDocumentHistoryTest, MultiChangeActionCreatesOneCommitAndOneChainFold) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto     before_count = Graph()->CommitCount();
  const auto     before_chain = Chain();
  nlohmann::json exposure;
  nlohmann::json contrast;
  ASSERT_TRUE(alcedo::ReadEditorParameterJson(Working()->Document(),
                                              ColorGradeFieldTarget("exposure"), &exposure, &error))
      << error;
  ASSERT_TRUE(alcedo::ReadEditorParameterJson(Working()->Document(),
                                              ColorGradeFieldTarget("contrast"), &contrast, &error))
      << error;
  alcedo::SetParameterChange first;
  first.target         = alcedo::ToPipelineParameterTarget(ColorGradeFieldTarget("exposure"));
  first.before_value   = exposure;
  first.after_value    = exposure;
  first.after_value["exposure_ev"] = 3.0;
  first.before_enabled = true;
  first.after_enabled  = true;
  alcedo::SetParameterChange second;
  second.target         = alcedo::ToPipelineParameterTarget(ColorGradeFieldTarget("contrast"));
  second.before_value   = contrast;
  second.after_value    = contrast;
  second.after_value["contrast"] = 0.3;
  second.before_enabled = true;
  second.after_enabled  = true;
  auto batch = alcedo::PipelineEditBatch::Make(
      alcedo::PipelineEditOperationKind::Paste, {first, second},
      alcedo::PresentationKeyForOperation(alcedo::PipelineEditOperationKind::Paste));
  ASSERT_TRUE(history_.CommitPipelineEditBatch(handle, batch, &error)) << error;
  EXPECT_EQ(Graph()->CommitCount(), before_count + 1);
  EXPECT_NE(Chain(), before_chain);
  EXPECT_EQ(batch.changes.size(), 2u);
}

TEST_F(EditorDocumentHistoryTest, UndoRedoAppliesTypedBatchesInRequiredOrder) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  auto first = WithColorGradeTarget({"exposure", R"({"exposure_ev":2.0})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, first, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, first, &error)) << error;
  auto second = WithColorGradeTarget({"exposure", R"({"exposure_ev":3.0})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, second, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, second, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 3.0f);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 2.0f);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 1.5f);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 2.0f);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_FLOAT_EQ(DocumentExposureEv(Working()->Document(), "grade.primary"), 3.0f);
}

TEST_F(EditorDocumentHistoryTest, MoveToAncestorAndRedoChildUsesStoredDirections) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto root_hash = alcedo::CanonicalPipelineDocumentJson(Working()->Document());
  auto first = WithColorGradeTarget({"exposure", R"({"exposure_ev":2.0})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, first, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, first, &error)) << error;
  const auto first_head = *Head();
  const auto first_hash = alcedo::CanonicalPipelineDocumentJson(Working()->Document());
  auto second = WithColorGradeTarget({"exposure", R"({"exposure_ev":3.0})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, second, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, second, &error)) << error;
  const auto second_hash = alcedo::CanonicalPipelineDocumentJson(Working()->Document());
  ASSERT_TRUE(history_.MoveHeadToCommit(handle, first_head, &error)) << error;
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), first_hash);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), second_hash);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), root_hash);
}

// L4: one encoding selection is one commit. Undo restores the previous encoding and the LUT table
// the render samples (the source cube again); redo applies the encoding and its 65^3 composite
// table again. The stored LMT Model JSON replays through the `lut` field write.
TEST_F(EditorDocumentHistoryTest, LutEncodingChangeIsOneCommitAndUndoRedoRestoreSampledTable) {
  const auto cube = journal_path_.parent_path() / (journal_path_.stem().string() + "_look.cube");
  {
    std::ofstream out(cube, std::ios::trunc);
    out << "LUT_3D_SIZE 2\n";
    for (int b = 0; b <= 1; ++b) {
      for (int g = 0; g <= 1; ++g) {
        for (int r = 0; r <= 1; ++r) {
          out << 0.1 + 0.8 * r << ' ' << 0.15 + 0.7 * g << ' ' << 0.2 + 0.6 * b << '\n';
        }
      }
    }
  }
  auto root_document = CreateDefaultPipelineDocument();
  dynamic_cast<LmtModel&>(*root_document.PrimaryGrade()->FindAdjustmentByType(type_ids::Lmt()))
      .SetCubePath(cube.string());
  lease_ = test::MakeInMemoryEditorLease(42, std::move(root_document));

  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto resources = DefaultLutResourceResolver();
  const auto sampled_lmt =
      [&]() -> std::pair<const LmtModel*, std::shared_ptr<const PackedGradeLut>> {
    const auto* grade = WorkingGrade(NodeId{"grade.primary"});
    if (grade == nullptr) return {nullptr, nullptr};
    return {dynamic_cast<const LmtModel*>(grade->FindAdjustmentByType(type_ids::Lmt())),
            TryPackGradeLut(*grade, *resources)};
  };
  const auto [lmt_before, table_before] = sampled_lmt();
  ASSERT_NE(lmt_before, nullptr);
  ASSERT_NE(table_before, nullptr);
  EXPECT_EQ(table_before->edge, 2u) << "ACEScc to ACEScc samples the source cube";

  const auto target = CompleteCurrentPanelParameterTarget(Working()->Document(), "lut", &error);
  ASSERT_TRUE(target.has_value()) << error;
  EditorLutWrite write;
  write.output_encoding = "rec709_bt1886";
  EditorAdjustmentPatch patch;
  patch.field_key = "lut";
  patch.write     = write;
  patch.settled   = true;
  patch.target    = *target;
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, patch, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, patch, &error)) << error;
  ASSERT_EQ(Graph()->CommitCount(), 1u);

  const auto [lmt_changed, table_changed] = sampled_lmt();
  ASSERT_NE(lmt_changed, nullptr);
  ASSERT_NE(table_changed, nullptr);
  EXPECT_EQ(lmt_changed->OutputEncoding(), "rec709_bt1886");
  EXPECT_EQ(lmt_changed->InputEncoding(), "acescc");
  EXPECT_EQ(lmt_changed->CubePath(), cube.string());
  EXPECT_EQ(table_changed->edge, 65u) << "a display output is baked into the composite table";
  EXPECT_NE(table_changed->key, table_before->key);

  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  const auto [lmt_undone, table_undone] = sampled_lmt();
  ASSERT_NE(lmt_undone, nullptr);
  EXPECT_EQ(lmt_undone->OutputEncoding(), "acescc");
  EXPECT_EQ(lmt_undone->CubePath(), cube.string());
  ASSERT_NE(table_undone, nullptr);
  EXPECT_EQ(table_undone->key, table_before->key);
  EXPECT_FALSE(Head().has_value());

  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  const auto [lmt_redone, table_redone] = sampled_lmt();
  ASSERT_NE(lmt_redone, nullptr);
  EXPECT_EQ(lmt_redone->OutputEncoding(), "rec709_bt1886");
  ASSERT_NE(table_redone, nullptr);
  EXPECT_EQ(table_redone->key, table_changed->key);
  EXPECT_EQ(Graph()->CommitCount(), 1u);

  std::error_code ec;
  std::filesystem::remove(cube, ec);
}

// L5: applying a LUT with remembered encodings is one `lut` write that carries the reference and
// both encodings. It is one commit, and one undo restores the previous LUT and encodings.
TEST_F(EditorDocumentHistoryTest, LutApplyWithEncodingsIsOneCommitAndUndoRestoresPreviousLut) {
  auto  root_document = CreateDefaultPipelineDocument();
  auto& root_lmt =
      dynamic_cast<LmtModel&>(*root_document.PrimaryGrade()->FindAdjustmentByType(type_ids::Lmt()));
  LmtUpdate previous;
  previous.reference       = LibraryLutReference{"general/previous.cube"};
  previous.output_encoding = "rec709_bt1886";
  root_lmt.ApplyUpdate(previous);
  lease_ = test::MakeInMemoryEditorLease(42, std::move(root_document));

  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto lmt = [&]() -> const LmtModel* {
    const auto* grade = WorkingGrade(NodeId{"grade.primary"});
    return grade == nullptr
               ? nullptr
               : dynamic_cast<const LmtModel*>(grade->FindAdjustmentByType(type_ids::Lmt()));
  };

  const auto target = CompleteCurrentPanelParameterTarget(Working()->Document(), "lut", &error);
  ASSERT_TRUE(target.has_value()) << error;
  EditorLutWrite write;
  write.reference       = LibraryLutReference{"general/teal.cube"};
  write.display_name    = "teal";
  write.input_encoding  = "sony_slog3_sgamut3cine";
  write.output_encoding = "rec2100_pq1000";
  EditorAdjustmentPatch patch;
  patch.field_key = "lut";
  patch.write     = write;
  patch.settled   = true;
  patch.target    = *target;
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, patch, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, patch, &error)) << error;
  ASSERT_EQ(Graph()->CommitCount(), 1u);
  ASSERT_NE(lmt(), nullptr);
  EXPECT_EQ(lmt()->Reference(), LutReference{LibraryLutReference{"general/teal.cube"}});
  EXPECT_EQ(lmt()->InputEncoding(), "sony_slog3_sgamut3cine");
  EXPECT_EQ(lmt()->OutputEncoding(), "rec2100_pq1000");

  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  ASSERT_NE(lmt(), nullptr);
  EXPECT_EQ(lmt()->Reference(), LutReference{LibraryLutReference{"general/previous.cube"}});
  EXPECT_EQ(lmt()->InputEncoding(), "acescc");
  EXPECT_EQ(lmt()->OutputEncoding(), "rec709_bt1886");

  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  ASSERT_NE(lmt(), nullptr);
  EXPECT_EQ(lmt()->Reference(), LutReference{LibraryLutReference{"general/teal.cube"}});
  EXPECT_EQ(lmt()->InputEncoding(), "sony_slog3_sgamut3cine");
  EXPECT_EQ(lmt()->OutputEncoding(), "rec2100_pq1000");
  EXPECT_EQ(Graph()->CommitCount(), 1u);
}

}  // namespace
}  // namespace alcedo::ui
