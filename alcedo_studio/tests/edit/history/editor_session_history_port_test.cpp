//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/editor_session_history_port.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "../../support/storage_test_access.hpp"
#include "app/adjustment_transfer_service.hpp"
#include "app/document_transfer_planner.hpp"
#include "app/editor_adjustment_pipeline.hpp"
#include "app/editor_aldrt_fields.hpp"
#include "app/editor_history_types.hpp"
#include "app/editor_mini_git_materializer.hpp"
#include "app/editor_pending_input.hpp"
#include "app/editor_parameter_write.hpp"
#include "app/editor_pipeline_command_service.hpp"
#include "app/editor_session_edit_controller.hpp"
#include "app/pipeline_document_history.hpp"
#include "app/pipeline_service.hpp"
#include "app/project_service.hpp"
#include "edit/graph/aldrt_params.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_commands.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/history/commit_clock_test_access.hpp"
#include "edit/history/edit_commit_attribution.hpp"
#include "edit/history/mini_git_working_history.hpp"
#include "edit/history/pipeline_document_checkpoint.hpp"
#include "edit/history/pipeline_history_format.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/curve_model.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "json.hpp"
#include "storage/store/edit_history/commit_graph_store.hpp"
#include "support/document_transfer_test_support.hpp"
#include "support/editor_history_port_test_reads.hpp"
#include "support/editor_lease_test_support.hpp"
#include "support/editor_parameter_target_test.hpp"
#include "support/editor_parameter_write_test.hpp"
#include "support/stored_open_drt_params.hpp"
#include "ui/alcedo_main/album_backend/editor_history_commit_presentation.hpp"
#include "ui/alcedo_main/album_backend/editor_history_shared_helpers.hpp"
#include "utils/clock/time_provider.hpp"

namespace alcedo::ui {
namespace {

using alcedo::test::CopyEditorLease;
using alcedo::test::EditorHistoryGraph;
using alcedo::test::EditorWorkingChain;
using alcedo::test::EditorWorkingHead;
using alcedo::test::EditorWorkingPreview;
using alcedo::test::WithColorGradeTarget;

auto ColorGradeTargetForField(const std::string& field, std::string node_id = "grade.primary")
    -> alcedo::EditorParameterTarget {
  alcedo::EditorParameterTarget target;
  target.owner_kind              = alcedo::EditorParameterOwnerKind::ColorGrade;
  target.node_id                 = alcedo::NodeId{node_id};
  target.adjustment_instance_id  = alcedo::AdjustmentInstanceId{node_id + "." + field};
  target.field_key               = field;
  return target;
}

auto CommitSettled(EditorSessionHistoryPort& port, const alcedo::EditorHistoryGuardHandle& handle,
                   const std::string& field, const std::string& after_json, std::string* error)
    -> bool {
  alcedo::EditorAdjustmentPatch preview = WithColorGradeTarget({field, after_json, false});
  if (!port.CaptureAdjustmentBeforePreview(handle, preview, error)) return false;
  alcedo::EditorAdjustmentPatch settled = WithColorGradeTarget({field, after_json, true});
  return port.CommitAdjustment(handle, settled, error);
}

/// One settled write of @p field of the document DRT node (an ALDRT value): a preview, then the
/// settled write, as the panel slider submits them.
auto CommitSettledDrt(EditorSessionHistoryPort&               port,
                      const alcedo::EditorHistoryGuardHandle& handle, const std::string& field,
                      const std::string& after_json, std::string* error) -> bool {
  alcedo::EditorParameterTarget target;
  target.owner_kind = alcedo::EditorParameterOwnerKind::DrtPost;
  target.node_id    = alcedo::NodeId{"drt"};
  target.field_key  = field;
  auto preview      = alcedo::test::PatchFromJson(field, after_json, false);
  preview.target    = target;
  if (!port.CaptureAdjustmentBeforePreview(handle, preview, error)) return false;
  auto settled   = alcedo::test::PatchFromJson(field, after_json, true);
  settled.target = target;
  return port.CommitAdjustment(handle, settled, error);
}

auto ReadJsonNumber(const std::string& serialized, const std::string& key)
    -> std::optional<double> {
  if (serialized.empty()) {
    return std::nullopt;
  }
  try {
    return nlohmann::json::parse(serialized).at(key).get<double>();
  } catch (const nlohmann::json::exception&) {
    return std::nullopt;
  }
}

/// Read one current-panel field from the live document, the only parameter store. Returns
/// nullopt when the field owner or the Model key is missing.
auto DocumentFieldValue(const alcedo::PipelineDocument& document, const std::string& field,
                        const std::string& model_key) -> std::optional<nlohmann::json> {
  std::string error;
  const auto  target = alcedo::CompleteCurrentPanelParameterTarget(document, field, &error);
  if (!target.has_value()) {
    return std::nullopt;
  }
  nlohmann::json json;
  if (!alcedo::ReadEditorParameterJson(document, *target, &json, &error) ||
      !json.contains(model_key)) {
    return std::nullopt;
  }
  return json.at(model_key);
}

auto DocumentFieldNumber(const alcedo::PipelineDocument& document, const std::string& field,
                         const std::string& model_key) -> std::optional<double> {
  const auto value = DocumentFieldValue(document, field, model_key);
  if (!value.has_value() || !value->is_number()) {
    return std::nullopt;
  }
  return value->get<double>();
}

auto DocumentExposureEv(const alcedo::PipelineDocument& document) -> std::optional<double> {
  return DocumentFieldNumber(document, "exposure", "exposure_ev");
}

/// Scalar panel value published to QML for @p field, or nullopt when not projected.
auto PanelScalarValue(EditorSessionHistoryPort& port, const alcedo::EditorHistoryGuardHandle& handle,
                      const std::string& field) -> std::optional<float> {
  alcedo::EditorPanelProjection projection;
  std::string                   error;
  if (!port.ReadPanelProjection(handle, &projection, &error)) {
    return std::nullopt;
  }
  for (const auto& presented : projection.fields) {
    if (presented.field_key != field) {
      continue;
    }
    if (const auto* scalar = std::get_if<alcedo::EditorPanelScalarValue>(&presented.value)) {
      return scalar->value;
    }
  }
  return std::nullopt;
}

auto MakeExposureTransferPackage(double exposure) -> alcedo::AdjustmentTransferPackage {
  return alcedo::test::MakeExposureTransferPackage(exposure);
}

auto MakeLutTransferPackage(std::string lut_path) -> alcedo::AdjustmentTransferPackage {
  return alcedo::test::MakeLutTransferPackage(std::move(lut_path));
}

auto DocumentLutPath(const alcedo::PipelineDocument& document) -> std::string {
  const auto value = DocumentFieldValue(document, "lut", "cube_path");
  return value.has_value() && value->is_string() ? value->get<std::string>() : std::string{};
}

/// Same steps as AdjustmentTransferApplyCoordinator::ApplyPackageToTargets for one library
/// image: paste a root-relative Version on a private copy of the stored history, then persist it
/// with the checkpoint of the replayed document in one transaction.
auto LibraryPaste(alcedo::PipelineMgmtService& pipeline_service, sl_element_id_t element_id,
                  const alcedo::AdjustmentTransferPackage& package, std::string* error) -> bool {
  try {
    const auto          base   = pipeline_service.LoadHistorySnapshot(element_id);
    alcedo::CommitGraph graph  = *base.graph_;
    const auto          pasted = alcedo::AdjustmentTransferService::PasteAsRootRelativeVersion(
        graph, base.root_->document, package, "Pasted Adjustments");
    if (!pasted.pasted) {
      if (error) *error = pasted.error.empty() ? "Library paste failed" : pasted.error;
      return false;
    }
    (void)pipeline_service.PersistHistory(base, graph);
    return true;
  } catch (const std::exception& e) {
    if (error) *error = e.what();
    return false;
  }
}

/// Clear the stored checkpoint of @p element_id so the next editor open replays its history.
void ClearStoredCheckpoint(alcedo::ProjectService& project, sl_element_id_t element_id) {
  auto db_guard = StorageTestAccess::GetDatabase(*project.GetStorage()).GetConnectionGuard();
  auto                     db_lock  = db_guard.Lock();
  alcedo::CommitGraphStore graph_service(db_guard.conn_);
  const auto               graph = graph_service.LoadGraph(element_id);
  ASSERT_TRUE(graph.has_value());
  graph_service.Materialize(graph->CaptureMaterializationClearingSerializedPipelineState());
}

/// Stored checkpoint of @p element_id, or nullopt when storage holds none.
auto StoredCheckpoint(alcedo::ProjectService& project, sl_element_id_t element_id)
    -> std::optional<alcedo::PipelineDocumentCheckpoint> {
  auto db_guard = StorageTestAccess::GetDatabase(*project.GetStorage()).GetConnectionGuard();
  auto                     db_lock  = db_guard.Lock();
  alcedo::CommitGraphStore graph_service(db_guard.conn_);
  const auto               graph = graph_service.LoadGraph(element_id);
  if (!graph.has_value() || !graph->GetImageEditState().serialized_pipeline_state.has_value()) {
    return std::nullopt;
  }
  return alcedo::DecodePipelineDocumentCheckpoint(
      *graph->GetImageEditState().serialized_pipeline_state);
}

class EditorSessionHistoryPortTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto stamp =
        std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count());
    journal_path_ = std::filesystem::temp_directory_path() / ("session_history_" + stamp + ".wal");
    lease_        = alcedo::test::MakeInMemoryEditorLease(42);
    pipeline_     = std::make_shared<EditorSessionPipelinePort>();
    pipeline_->SetServices(EditorSessionPipelineMappers{
        {}, [this](sl_element_id_t) { return CopyEditorLease(lease_); }});
    history_.SetServices(
        EditorSessionHistoryPort::Services{[this](sl_element_id_t) { return journal_path_; }});
    history_.SetPipelinePort(pipeline_);
  }

  void TearDown() override {
    history_.Release({42, true});
    std::error_code ec;
    std::filesystem::remove(journal_path_, ec);
  }

  /// Submit one settled crop edit through the working history and document owners.
  auto ApplyCropEdit(const alcedo::EditorHistoryGuardHandle& handle,
                     alcedo::EditorParameterWrite            write) -> alcedo::EditorEditOutcome {
    alcedo::EditorSessionEditController edit(
        {std::shared_ptr<alcedo::IEditorHistoryPort>(&history_, [](auto*) {})});
    alcedo::EditorAdjustmentPatch patch;
    patch.field_key = "crop_rotate";
    patch.target    = {.owner_kind = alcedo::EditorParameterOwnerKind::Document,
                       .field_key  = patch.field_key};
    patch.write     = std::move(write);
    return edit.HandlePatch(patch, true, handle, {.element_id = 42});
  }

  auto Graph() -> std::shared_ptr<const alcedo::CommitGraph> {
    return EditorHistoryGraph(history_, 42);
  }
  auto Head() -> alcedo::head_commit_hash_t { return EditorWorkingHead(history_, 42); }
  auto Chain() -> alcedo::transaction_chain_hash_t { return EditorWorkingChain(history_, 42); }
  auto Working() -> std::shared_ptr<const alcedo::PipelineGraphSnapshot> {
    return EditorWorkingPreview(*pipeline_, 42);
  }
  /// Apply a transform control input through the production parser and history owner.
  auto TransformPatch(const EditorHistoryGuardHandle& handle, const nlohmann::json& params,
                      bool settled, std::string* error) -> bool {
    EditorAdjustmentPatch patch;
    patch.field_key = "geometry_transform";
    patch.target = {.owner_kind = EditorParameterOwnerKind::Document, .field_key = patch.field_key};
    patch.write  = ParseEditorParameterWrite(patch.field_key, params, error);
    patch.settled       = settled;
    patch.source_extent = {1200, 800};
    return patch.write && history_.CaptureAdjustmentBeforePreview(handle, patch, error) &&
           (!settled || history_.CommitAdjustment(handle, patch, error));
  }

  std::filesystem::path                      journal_path_;
  /// History and documents that the next Acquire of image 42 takes (as a copy).
  alcedo::EditorHistoryLease                 lease_;
  std::shared_ptr<EditorSessionPipelinePort> pipeline_;
  EditorSessionHistoryPort                   history_;
};

TEST_F(EditorSessionHistoryPortTest, ActiveVersionIdentityReadReturnsOnlyTheCheckedOutRef) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  alcedo::version_ref_id_t active_version_id;

  ASSERT_TRUE(history_.ReadActiveVersionId(handle, &active_version_id, &error)) << error;

  EXPECT_EQ(active_version_id, Graph()->GetActiveVersionId());
}

TEST_F(EditorSessionHistoryPortTest, TransformAndConstrainedCropUndoTogether) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto            before = Working()->Document().Geometry().ToJson();
  EditorAdjustmentPatch patch;
  patch.field_key = "geometry_transform";
  patch.target = {.owner_kind = EditorParameterOwnerKind::Document, .field_key = patch.field_key};
  patch.write =
      ParseEditorParameterWrite(patch.field_key, {{"horizontal", 30.0}, {"scale", 65.0}}, &error);
  ASSERT_TRUE(patch.write) << error;
  patch.settled       = true;
  patch.source_extent = {1200, 800};
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, patch, &error)) << error;
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), before);
  ASSERT_TRUE(history_.CommitAdjustment(handle, patch, &error)) << error;
  const auto accepted = Working()->Document().Geometry().ToJson();
  EXPECT_EQ(accepted.at("horizontal"), 30.0);
  EXPECT_EQ(accepted.at("scale"), 65.0);
  EXPECT_LT(accepted.at("crop_rect").at(2).get<double>(), 0.66);
  EXPECT_NE(accepted.at("crop_rect"), before.at("crop_rect"));
  const auto capture = history_.CaptureSaveCheckpoint(handle, &error);
  ASSERT_NE(capture, nullptr) << error;
  ASSERT_EQ(capture->journal_records.size(), 1u);
  const auto head = Head();
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), before);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_EQ(Head(), head);
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), accepted);

  history_.Release(handle);
  const auto reopened = history_.Acquire(42, &error);
  ASSERT_TRUE(reopened.valid) << error;
  EXPECT_EQ(Head(), head);
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), accepted);

  const auto       edited_version = Graph()->GetActiveVersionId();
  version_ref_id_t root_version;
  ASSERT_TRUE(history_.CreateRootVersionAndCheckout(reopened, "Root crop", &root_version, &error))
      << error;
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), before);
  ASSERT_TRUE(history_.CheckoutVersion(reopened, edited_version, &error)) << error;
  EXPECT_EQ(Head(), head);
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), accepted);
}

TEST_F(EditorSessionHistoryPortTest, TransformJournalFailureRetainsPublishedCropAndHead) {
  history_.SetServices(EditorSessionHistoryPort::Services{
      [this](sl_element_id_t) { return journal_path_ / "image-42.wal"; }});
  {
    std::ofstream blocked_parent(journal_path_, std::ios::binary);
    ASSERT_TRUE(blocked_parent.is_open());
    blocked_parent << "The journal parent is a file.";
  }
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto            before = Working()->Document().ToJson();
  EditorAdjustmentPatch patch;
  patch.field_key = "geometry_transform";
  patch.target = {.owner_kind = EditorParameterOwnerKind::Document, .field_key = patch.field_key};
  patch.write  = ParseEditorParameterWrite(patch.field_key, {{"scale", 70.0}}, &error);
  ASSERT_TRUE(patch.write) << error;
  patch.settled       = true;
  patch.source_extent = {1200, 800};
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, patch, &error)) << error;
  EXPECT_EQ(Working()->Document().ToJson(), before);
  EXPECT_FALSE(history_.CommitAdjustment(handle, patch, &error));
  EXPECT_FALSE(error.empty());
  EXPECT_FALSE(Head().has_value());
  EXPECT_EQ(Working()->Document().ToJson(), before);
}

TEST_F(EditorSessionHistoryPortTest, TransformDragCreatesOneSettledHistoryEntry) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before = Working()->Document().Geometry().ToJson();
  ASSERT_TRUE(TransformPatch(handle, {{"scale", 60.0}}, false, &error)) << error;
  EXPECT_DOUBLE_EQ(Working()->Document().Geometry().RenderParams().scale, 60.0);
  EXPECT_LT(Working()->Document().Geometry().CropRect().w, 0.65f);
  EXPECT_FALSE(Head().has_value());

  ASSERT_TRUE(TransformPatch(handle, {{"scale", 80.0}}, true, &error)) << error;
  const auto& accepted = Working()->Document().Geometry();
  EXPECT_DOUBLE_EQ(accepted.RenderParams().scale, 80.0);
  EXPECT_NEAR(accepted.CropRect().w, 0.8f, 1e-5f);
  const auto capture = history_.CaptureSaveCheckpoint(handle, &error);
  ASSERT_NE(capture, nullptr) << error;
  EXPECT_EQ(capture->journal_records.size(), 1u);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), before);
}

TEST_F(EditorSessionHistoryPortTest, ResetTransformPreservesCropAndRotation) {
  lease_.document_->Geometry().ApplyUpdate({
      .crop_rect        = NormalizedRect{0.2f, 0.25f, 0.5f, 0.5f},
      .rotation_degrees = 7.0f,
      .aspect_preset    = "custom",
      .aspect_ratio     = CropAspectRatio{3.0f, 2.0f},
      .vertical         = -24.0,
      .scale            = 130.0,
      .offset_y         = 5.0,
      .constrain_crop   = false,
  });
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before = Working()->Document().Geometry().ToJson();

  ASSERT_TRUE(TransformPatch(handle, {{"reset", "transform"}}, true, &error)) << error;
  auto expected = ImageGeometryModel{}.ToJson();
  for (const auto* key : {"crop_rect", "rotation_degrees", "aspect_preset", "aspect_ratio"}) {
    expected[key] = before.at(key);
  }
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), expected);
  const auto head = Head();
  ASSERT_TRUE(head.has_value());
  ASSERT_TRUE(TransformPatch(handle, {{"reset", "transform"}}, true, &error)) << error;
  EXPECT_EQ(Head(), head);
  const auto capture = history_.CaptureSaveCheckpoint(handle, &error);
  ASSERT_NE(capture, nullptr) << error;
  EXPECT_EQ(capture->journal_records.size(), 1u);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), before);
}

TEST_F(EditorSessionHistoryPortTest, ResetCropWithManualTransformsKeepsConstrainedCoverage) {
  lease_.document_->Geometry().ApplyUpdate({
      .crop_rect        = NormalizedRect{0.4f, 0.3f, 0.3f, 0.45f},
      .rotation_degrees = 10.0f,
      .aspect_preset    = "custom",
      .scale            = 80.0,
  });
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before = Working()->Document().Geometry().ToJson();

  ASSERT_TRUE(TransformPatch(handle, {{"reset", "crop_and_rotate"}}, true, &error)) << error;
  const auto accepted = Working()->Document().Geometry().ToJson();
  EXPECT_EQ(accepted.at("aspect_preset"), "free");
  EXPECT_EQ(accepted.at("aspect_ratio"), nlohmann::json::array({1.0, 1.0}));
  EXPECT_EQ(accepted.at("rotation_degrees"), 0.0);
  EXPECT_EQ(accepted.at("scale"), 80.0);
  EXPECT_EQ(accepted.at("constrain_crop"), true);
  const auto& crop = accepted.at("crop_rect");
  for (const auto index : {0, 1}) EXPECT_NEAR(crop.at(index).get<double>(), 0.1, 1e-5);
  for (const auto index : {2, 3}) EXPECT_NEAR(crop.at(index).get<double>(), 0.8, 1e-5);
  const auto head = Head();
  ASSERT_TRUE(head.has_value());
  ASSERT_TRUE(TransformPatch(handle, {{"reset", "crop_and_rotate"}}, true, &error)) << error;
  EXPECT_EQ(Head(), head);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), before);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), accepted);
  ASSERT_TRUE(TransformPatch(handle, {{"constrain_crop", false}}, true, &error)) << error;
  ASSERT_TRUE(TransformPatch(handle, {{"reset", "crop_and_rotate"}}, true, &error)) << error;
  const auto& uncovered = Working()->Document().Geometry();
  EXPECT_TRUE(uncovered.CropRect().IsFullFrame());
  EXPECT_DOUBLE_EQ(uncovered.RenderParams().scale, 80.0);
  EXPECT_FALSE(uncovered.RenderParams().constrain_crop);
}

TEST_F(EditorSessionHistoryPortTest, GeometryResetPreservesImportLookAndGradeVisibility) {
  ASSERT_TRUE(AddCleanColorGrade(*lease_.document_, NodeId{"drt"}, NodeId{"grade.sky"}).empty());
  auto* sky =
      dynamic_cast<ColorGradeNodeModel*>(lease_.document_->Graph().FindNode(NodeId{"grade.sky"}));
  ASSERT_NE(sky, nullptr);
  sky->SetEnabled(false);
  lease_.document_->Geometry().ApplyUpdate({
      .crop_rect        = NormalizedRect{0.15f, 0.1f, 0.6f, 0.7f},
      .rotation_degrees = -9.0f,
      .horizontal       = 4.0,
      .constrain_crop   = false,
  });
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before    = Working()->Document().ToJson();
  auto       expected  = before;
  expected["geometry"] = ImageGeometryModel{}.ToJson();

  ASSERT_TRUE(TransformPatch(handle, {{"reset", "all"}}, true, &error)) << error;
  EXPECT_EQ(Working()->Document().ToJson(), expected);
  const auto head = Head();
  ASSERT_TRUE(head.has_value());
  ASSERT_TRUE(TransformPatch(handle, {{"reset", "all"}}, true, &error)) << error;
  EXPECT_EQ(Head(), head);
  const auto capture = history_.CaptureSaveCheckpoint(handle, &error);
  ASSERT_NE(capture, nullptr) << error;
  EXPECT_EQ(capture->journal_records.size(), 1u);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().ToJson(), before);
}

TEST_F(EditorSessionHistoryPortTest, HistoryOfAnUnacquiredImageIsNeverLoaded) {
  // Only Acquire binds an image's history. A stale caller (an input batch or
  // render that outlived its image) must fail instead of loading it again.
  std::string error;
  const auto  preview = WithColorGradeTarget({"exposure", R"({"exposure":0.25})", false});
  EXPECT_FALSE(history_.CaptureAdjustmentBeforePreview({42, true}, preview, &error));
  EXPECT_NE(error.find("not acquired"), std::string::npos) << error;
  EXPECT_EQ(pipeline_->CurrentPreview(42), nullptr) << "the editor lease was never taken";
}

// The P2625433 data loss saved an empty head next to an edited document because the save read one
// CommitGraph and the WAL-backed history appended to another. The working state now owns the only
// CommitGraph, so the save capture and the history read must describe the same commits.
TEST_F(EditorSessionHistoryPortTest, SaveCaptureAndHistoryReadDescribeTheSameWorkingHead) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto preview = WithColorGradeTarget({"exposure", R"({"exposure":0.25})", false});
  const auto settled = WithColorGradeTarget({"exposure", R"({"exposure":0.75})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, preview, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;

  alcedo::EditorHistorySnapshot snapshot;
  ASSERT_TRUE(history_.ReadHistorySnapshot(handle, &snapshot, &error)) << error;
  ASSERT_TRUE(snapshot.active_head.has_value());
  ASSERT_EQ(snapshot.commits.size(), 1u);
  EXPECT_EQ(snapshot.commits.front().commit_hash, *snapshot.active_head);

  const auto capture = history_.CaptureSaveCheckpoint(handle, &error);
  ASSERT_NE(capture, nullptr) << error;
  EXPECT_EQ(capture->materialization.image_state.materialized_head_commit_hash,
            snapshot.active_head);
  EXPECT_EQ(capture->working_head, snapshot.active_head);
  EXPECT_EQ(capture->transaction_chain_hash, Chain());
  ASSERT_EQ(capture->journal_records.size(), 1u);
  EXPECT_EQ(capture->journal_records.front().target_head, snapshot.active_head);
}

TEST_F(EditorSessionHistoryPortTest, SettledAdjustmentCreatesOneCommitAndUndoRedoMovesHead) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto preview = WithColorGradeTarget({"exposure", R"({"exposure":0.25})", false});
  const auto settled = WithColorGradeTarget({"exposure", R"({"exposure":0.75})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, preview, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;
  ASSERT_EQ(Graph()->CommitCount(), 1u);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_FALSE(Head().has_value());
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_TRUE(Head().has_value());
}

TEST_F(EditorSessionHistoryPortTest,
       OrientationActionsPreserveExistingCropContentAndStraightening) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  auto history =
      std::shared_ptr<alcedo::IEditorHistoryPort>(&history_, [](alcedo::IEditorHistoryPort*) {});
  alcedo::EditorSessionEditController edit({history});
  alcedo::EditorSessionIdentity       identity;
  identity.element_id = 42;

  alcedo::EditorAdjustmentPatch patch;
  patch.field_key         = "crop_rotate";
  patch.target.field_key  = patch.field_key;
  patch.target.owner_kind = alcedo::EditorParameterOwnerKind::Document;
  patch.write = alcedo::ImageGeometryUpdate{alcedo::NormalizedRect{0.1f, 0.2f, 0.6f, 0.4f}, 7.0f,
                                            "custom", alcedo::CropAspectRatio{2.0f, 1.0f}};
  const auto apply = [&] { return edit.HandlePatch(patch, true, handle, identity); };
  ASSERT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto crop_head = Head();
  const auto crop_json = Working()->Document().Geometry().ToJson(false);

  patch.write          = alcedo::EditorRotateImageWrite{alcedo::QuarterTurnDirection::Right, {}};
  EXPECT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::Rejected);
  EXPECT_EQ(Head(), crop_head);
  EXPECT_EQ(Graph()->CommitCount(), 1u);

  patch.write = alcedo::EditorRotateImageWrite{alcedo::QuarterTurnDirection::Right, {750, 500}};
  ASSERT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto rotated_head = Head();
  EXPECT_NE(rotated_head, crop_head);
  EXPECT_EQ(Graph()->CommitCount(), 2u);
  EXPECT_EQ(Working()->Document().Geometry().ToJson(false), crop_json);
  EXPECT_EQ(Working()->Document().Geometry().Orientation(),
            alcedo::FrameOrientation::Rotate90Clockwise);

  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().Geometry().Orientation(), alcedo::FrameOrientation::Identity);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_EQ(Head(), rotated_head);
  EXPECT_EQ(Working()->Document().Geometry().Orientation(),
            alcedo::FrameOrientation::Rotate90Clockwise);

  alcedo::version_ref_id_t rotated_version{};
  alcedo::version_ref_id_t root_version{};
  ASSERT_TRUE(history_.ReadActiveVersionId(handle, &rotated_version, &error)) << error;
  ASSERT_TRUE(history_.CreateRootVersionAndCheckout(handle, "Unrotated", &root_version, &error))
      << error;
  EXPECT_EQ(Working()->Document().Geometry().Orientation(), alcedo::FrameOrientation::Identity);
  ASSERT_TRUE(history_.CheckoutVersion(handle, rotated_version, &error)) << error;
  EXPECT_EQ(Working()->Document().Geometry().Orientation(),
            alcedo::FrameOrientation::Rotate90Clockwise);
  EXPECT_EQ(Working()->Document().Geometry().ToJson(false), crop_json);

  patch.write = alcedo::EditorResetCropRotateWrite{};
  ASSERT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), alcedo::ImageGeometryModel{}.ToJson());
  EXPECT_EQ(Graph()->CommitCount(), 3u);
  ASSERT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  EXPECT_EQ(Graph()->CommitCount(), 3u);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Head(), rotated_head);
}

TEST_F(EditorSessionHistoryPortTest, SwapAspectChangesFrameWithoutRotatingImage) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  alcedo::EditorSessionEditController edit(
      {std::shared_ptr<alcedo::IEditorHistoryPort>(&history_, [](auto*) {})});
  const alcedo::EditorSessionIdentity identity{.element_id = 42};
  alcedo::EditorAdjustmentPatch       patch;
  patch.field_key = "crop_rotate";
  patch.target    = {.owner_kind = alcedo::EditorParameterOwnerKind::Document,
                     .field_key  = patch.field_key};
  patch.write =
      alcedo::ImageGeometryUpdate{.crop_rect = alcedo::NormalizedRect{0.25f, 0.25f, 0.5f, 0.5f},
                                  .rotation_degrees = 7.0f,
                                  .orientation      = alcedo::FrameOrientation::Transpose};
  const auto apply = [&] { return edit.HandlePatch(patch, true, handle, identity); };
  ASSERT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto before      = Working()->Document().Geometry().ToJson();
  const auto before_head = Head();

  patch.write            = alcedo::EditorSwapCropAspectWrite{{}};
  EXPECT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::Rejected);
  EXPECT_EQ(Head(), before_head);
  patch.write = alcedo::EditorSwapCropAspectWrite{{1000, 1000}};
  ASSERT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  EXPECT_EQ(Head(), before_head);
  EXPECT_EQ(Graph()->CommitCount(), 1u);

  patch.write = alcedo::EditorSwapCropAspectWrite{{800, 400}};
  ASSERT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto& geometry = Working()->Document().Geometry();
  const auto  crop     = geometry.CropRect();
  EXPECT_NEAR(crop.w * 2.0 / crop.h, 0.5, 1e-6);
  EXPECT_NEAR(crop.x + crop.w * 0.5, 0.5, 1e-6);
  EXPECT_NEAR(crop.y + crop.h * 0.5, 0.5, 1e-6);
  EXPECT_EQ(geometry.AspectPreset(), "free");
  EXPECT_FLOAT_EQ(geometry.RotationDegrees(), 7.0f);
  EXPECT_EQ(geometry.Orientation(), alcedo::FrameOrientation::Transpose);
  const auto after = geometry.ToJson();
  EXPECT_EQ(Graph()->CommitCount(), 2u);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), before);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), after);
}

TEST_F(EditorSessionHistoryPortTest, FixedPresetSwapSurvivesFurtherCropEditsAndReopen) {
  const auto defaults = alcedo::CreateDefaultPipelineDocument();
  auto legacy_json = defaults.ToJson();
  legacy_json["format_version"] = alcedo::kOrientationDocumentFormatVersion;
  legacy_json["geometry"] = defaults.Geometry().ToJson(true, false);
  auto& legacy_geometry = legacy_json["geometry"];
  legacy_geometry["aspect_preset"] = "ratio_16_9";
  legacy_geometry["aspect_ratio"]  = {16.0, 9.0};
  legacy_geometry["crop_rect"]     = {0.25, 0.125, 0.5, 0.75};
  legacy_geometry["orientation"]   = "transpose";
  lease_ =
      alcedo::test::MakeInMemoryEditorLease(42, alcedo::PipelineDocument::FromJson(legacy_json));
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  EXPECT_EQ(Working()->Document().ToJson().at("geometry"), legacy_geometry);
  alcedo::EditorSessionEditController edit(
      {std::shared_ptr<alcedo::IEditorHistoryPort>(&history_, [](auto*) {})});
  const alcedo::EditorSessionIdentity identity{.element_id = 42};
  alcedo::EditorAdjustmentPatch       patch;
  patch.field_key  = "crop_rotate";
  patch.target     = {.owner_kind = alcedo::EditorParameterOwnerKind::Document,
                      .field_key  = patch.field_key};
  patch.write      = alcedo::EditorSwapCropAspectWrite{{3000, 4000}};
  const auto apply = [&] { return edit.HandlePatch(patch, true, handle, identity); };
  ASSERT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto swapped = Working()->Document().ToJson();
  EXPECT_EQ(swapped.at("format_version"), alcedo::kPipelineDocumentFormatVersion);
  EXPECT_EQ(swapped.at("geometry").at("aspect_ratio"), nlohmann::json::array({16.0, 9.0}));
  EXPECT_EQ(swapped.at("geometry").at("aspect_preset"), "ratio_16_9");
  EXPECT_EQ(swapped.at("geometry").at("orientation"), "transpose");
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().FormatVersion(), alcedo::kOrientationDocumentFormatVersion);
  EXPECT_EQ(Working()->Document().ToJson().at("geometry"), legacy_geometry);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().ToJson(), swapped);

  const auto rect = Working()->Document().Geometry().CropRect();
  const auto x = rect.x * 0.5f;
  patch.write = alcedo::ParseEditorParameterWrite(
      "crop_rotate", {{"crop_rect", {{"x", x}, {"y", rect.y}, {"w", rect.w}, {"h", rect.h}}}},
      &error);
  ASSERT_TRUE(patch.write) << error;
  ASSERT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto expected = Working()->Document().ToJson();
  const auto moved_crop = Working()->Document().Geometry().CropRect();
  EXPECT_FLOAT_EQ(moved_crop.x, x);
  EXPECT_NEAR(moved_crop.w * 0.75 / moved_crop.h, 16.0 / 9.0, 1e-6);
  EXPECT_EQ(Working()->Document().Geometry().Orientation(), alcedo::FrameOrientation::Transpose);
  const auto save = history_.CaptureSaveCheckpoint(handle, &error);
  ASSERT_TRUE(save) << error;
  ASSERT_TRUE(save->materialization.image_state.serialized_pipeline_state);
  const auto saved = alcedo::DecodePipelineDocumentCheckpoint(
      *save->materialization.image_state.serialized_pipeline_state);
  EXPECT_EQ(saved.document.ToJson(), expected);

  // Reacquire from the original lease and replay the committed journal.
  const auto head = Head();
  history_.Release(handle);
  const auto reopened = history_.Acquire(42, &error);
  ASSERT_TRUE(reopened.valid) << error;
  EXPECT_EQ(Head(), head);
  EXPECT_EQ(Working()->Document().ToJson(), expected);
}

TEST_F(EditorSessionHistoryPortTest, OriginalReactivationResetsResizedCropOnce) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto original = alcedo::EditorResetOriginalCropWrite{{6000, 4000}};
  ASSERT_EQ(ApplyCropEdit(handle, original).kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto full = Working()->Document().Geometry().ToJson();
  ASSERT_EQ(ApplyCropEdit(handle,
                          alcedo::ImageGeometryUpdate{
                              .crop_rect = alcedo::NormalizedRect{0.125f, 0.25f, 0.5f, 0.5f}})
                .kind,
            alcedo::EditorEditOutcome::Kind::RenderRouted);
  EXPECT_EQ(Working()->Document().Geometry().AspectPreset(), "original");
  EXPECT_NE(Working()->Document().Geometry().ToJson(), full);
  const auto resized_head = Head();
  const auto before_reset = Graph()->CommitCount();

  ASSERT_EQ(ApplyCropEdit(handle, original).kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), full);
  EXPECT_NE(Head(), resized_head);
  EXPECT_EQ(Graph()->CommitCount(), before_reset + 1);
  const auto reset_head = Head();
  ASSERT_EQ(ApplyCropEdit(handle, original).kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  EXPECT_EQ(Head(), reset_head);
  EXPECT_EQ(Graph()->CommitCount(), before_reset + 1);
}

TEST_F(EditorSessionHistoryPortTest, OriginalWithMissingSourceExtentKeepsCropSelectionAndHistory) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_EQ(ApplyCropEdit(handle,
                          alcedo::ImageGeometryUpdate{
                              .crop_rect        = alcedo::NormalizedRect{0.125f, 0.25f, 0.5f, 0.5f},
                              .rotation_degrees = 45.0f,
                              .aspect_preset    = "custom",
                              .aspect_ratio     = alcedo::CropAspectRatio{4.0f, 3.0f}})
                .kind,
            alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto before      = Working()->Document().ToJson();
  const auto before_head = Head();

  for (const alcedo::Extent2D source : {alcedo::Extent2D{0, 4000}, {6000, 0}, {50000, 1}}) {
    const auto result = ApplyCropEdit(handle, alcedo::EditorResetOriginalCropWrite{source});
    EXPECT_EQ(result.kind, alcedo::EditorEditOutcome::Kind::Rejected);
    EXPECT_NE(result.message.find(source.Empty() ? "source dimensions" : "rotated source"),
              std::string::npos);
    EXPECT_EQ(Working()->Document().ToJson(), before);
    EXPECT_EQ(Head(), before_head);
    EXPECT_EQ(Graph()->CommitCount(), 1u);
  }
}

TEST_F(EditorSessionHistoryPortTest, OriginalSelectionAndAcceptedCropSurviveUndoRedoAndReopen) {
  const auto defaults = alcedo::CreateDefaultPipelineDocument();
  auto legacy = defaults.ToJson();
  legacy["format_version"] = alcedo::kEffectiveCropAspectDocumentFormatVersion;
  legacy["geometry"] = defaults.Geometry().ToJson(true, false);
  auto& old_geometry = legacy.at("geometry");
  old_geometry["crop_rect"]        = {0.125, 0.25, 0.5, 0.5};
  old_geometry["rotation_degrees"] = 15.0;
  old_geometry["orientation"]      = "rotate_90_cw";
  lease_ = alcedo::test::MakeInMemoryEditorLease(42, alcedo::PipelineDocument::FromJson(legacy));

  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before = Working()->Document().ToJson();
  ASSERT_EQ(ApplyCropEdit(handle, alcedo::EditorResetOriginalCropWrite{{4000, 3000}}).kind,
            alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto  after    = Working()->Document().ToJson();
  const auto& geometry = after.at("geometry");
  EXPECT_EQ(after.at("format_version"), alcedo::kOriginalCropDocumentFormatVersion);
  EXPECT_EQ(geometry.at("aspect_preset"), "original");
  EXPECT_NEAR(geometry.at("aspect_ratio").at(0).get<double>(), 4.0 / 3.0, 1e-6);
  EXPECT_EQ(geometry.at("aspect_ratio").at(1), 1.0);
  EXPECT_EQ(geometry.at("orientation"), "rotate_90_cw");
  EXPECT_EQ(geometry.at("rotation_degrees"), 15.0);
  EXPECT_NE(geometry.at("crop_rect"), old_geometry.at("crop_rect"));

  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().ToJson(), before);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().ToJson(), after);
  const auto save = history_.CaptureSaveCheckpoint(handle, &error);
  ASSERT_TRUE(save) << error;
  ASSERT_TRUE(save->materialization.image_state.serialized_pipeline_state);
  const auto saved = alcedo::DecodePipelineDocumentCheckpoint(
      *save->materialization.image_state.serialized_pipeline_state);
  EXPECT_EQ(saved.document.ToJson(), after);

  const auto head = Head();
  history_.Release(handle);
  const auto reopened = history_.Acquire(42, &error);
  ASSERT_TRUE(reopened.valid) << error;
  EXPECT_EQ(Head(), head);
  EXPECT_EQ(Working()->Document().ToJson(), after);
  EXPECT_EQ(Graph()->CommitCount(), 1u);
}

TEST_F(EditorSessionHistoryPortTest, SwapFromOriginalSelectsCustomExceptForSquareFrames) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_EQ(ApplyCropEdit(handle, alcedo::EditorResetOriginalCropWrite{{4000, 4000}}).kind,
            alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto square      = Working()->Document().Geometry().ToJson();
  const auto square_head = Head();
  ASSERT_EQ(ApplyCropEdit(handle, alcedo::EditorSwapCropAspectWrite{{4000, 4000}}).kind,
            alcedo::EditorEditOutcome::Kind::RenderRouted);
  EXPECT_EQ(Head(), square_head);
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), square);

  ASSERT_EQ(ApplyCropEdit(handle, alcedo::EditorResetOriginalCropWrite{{6000, 4000}}).kind,
            alcedo::EditorEditOutcome::Kind::RenderRouted);
  ASSERT_EQ(ApplyCropEdit(handle, alcedo::EditorSwapCropAspectWrite{{6000, 4000}}).kind,
            alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto swapped = Working()->Document().Geometry().ToJson();
  EXPECT_EQ(swapped.at("aspect_preset"), "custom");
  EXPECT_EQ(swapped.at("aspect_ratio"), nlohmann::json::array({1.0, 1.5}));
  EXPECT_EQ(Graph()->CommitCount(), 3u);
}

TEST_F(EditorSessionHistoryPortTest, LockToggleKeepsFrameAndUsesFreeOrCustomPreset) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  alcedo::EditorSessionEditController edit(
      {std::shared_ptr<alcedo::IEditorHistoryPort>(&history_, [](auto*) {})});
  const alcedo::EditorSessionIdentity identity{.element_id = 42};
  alcedo::EditorAdjustmentPatch       patch;
  patch.field_key   = "crop_rotate";
  patch.target      = {.owner_kind = alcedo::EditorParameterOwnerKind::Document,
                       .field_key  = patch.field_key};
  const auto before = Working()->Document().Geometry().ToJson();
  patch.write       = alcedo::EditorSetCropAspectLockWrite{{6000, 4000}, true};
  ASSERT_EQ(edit.HandlePatch(patch, true, handle, identity).kind,
            alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto locked = Working()->Document().Geometry().ToJson();
  EXPECT_EQ(locked.at("crop_rect"), before.at("crop_rect"));
  EXPECT_EQ(locked.at("aspect_preset"), "custom");
  EXPECT_EQ(locked.at("aspect_ratio"), nlohmann::json::array({1.5, 1.0}));
  EXPECT_EQ(Graph()->CommitCount(), 1u);

  patch.write = alcedo::EditorSetCropAspectLockWrite{{6000, 4000}, false};
  ASSERT_EQ(edit.HandlePatch(patch, true, handle, identity).kind,
            alcedo::EditorEditOutcome::Kind::RenderRouted);
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), before);
  EXPECT_EQ(Graph()->CommitCount(), 2u);
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), locked);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_EQ(Working()->Document().Geometry().ToJson(), before);
}

TEST_F(EditorSessionHistoryPortTest, QueuedFlipsCommitSeparatelyAndUndoRedoRestoreOrientation) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  auto history =
      std::shared_ptr<alcedo::IEditorHistoryPort>(&history_, [](alcedo::IEditorHistoryPort*) {});
  alcedo::EditorSessionEditController edit({history});
  const alcedo::EditorSessionIdentity identity{.element_id = 42, .image_id = 1};

  alcedo::EditorAdjustmentPatch       patch;
  patch.field_key         = "crop_rotate";
  patch.target.field_key  = patch.field_key;
  patch.target.owner_kind = alcedo::EditorParameterOwnerKind::Document;
  patch.settled           = true;
  alcedo::EditorPendingInputQueue pending;
  const auto                      enqueue = [&](const alcedo::EditorParameterWrite& write) {
    patch.write         = write;
    const auto admitted = pending.AdmitFieldChange(identity, patch);
    ASSERT_TRUE(admitted.accepted) << admitted.error;
  };
  const auto apply = [&] {
    const auto sequence = pending.TakeReadyBatch();
    return edit.HandlePendingSequence(sequence.value(), handle, identity);
  };
  ASSERT_NO_FATAL_FAILURE(enqueue(
      alcedo::ImageGeometryUpdate{.crop_rect = alcedo::NormalizedRect{0.1f, 0.2f, 0.6f, 0.4f},
                                  .rotation_degrees = 7.0f,
                                  .aspect_preset    = "custom",
                                  .aspect_ratio     = alcedo::CropAspectRatio{2.0f, 1.0f},
                                  .orientation = alcedo::FrameOrientation::Rotate90Clockwise}));
  ASSERT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto crop_head = Head();
  const auto crop      = Working()->Document().Geometry().ToJson(false);

  using alcedo::FrameOrientation;
  using alcedo::ImageFlipAxis;
  constexpr alcedo::Extent2D source{750, 500};
  for (const auto invalid_write :
       {alcedo::EditorFlipImageWrite{ImageFlipAxis::Horizontal, {}},
        alcedo::EditorFlipImageWrite{static_cast<ImageFlipAxis>(-1), source}}) {
    ASSERT_NO_FATAL_FAILURE(enqueue(invalid_write));
    EXPECT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::Rejected);
    EXPECT_EQ(Head(), crop_head);
    EXPECT_EQ(Graph()->CommitCount(), 1u);
    EXPECT_EQ(Working()->Document().Geometry().Orientation(), FrameOrientation::Rotate90Clockwise);
    EXPECT_EQ(Working()->Document().Geometry().ToJson(false), crop);
  }

  const alcedo::EditorFlipImageWrite flip{ImageFlipAxis::Horizontal, source};
  ASSERT_NO_FATAL_FAILURE(enqueue(flip));
  ASSERT_NO_FATAL_FAILURE(enqueue(flip));
  ASSERT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto flipped_head = Head();
  EXPECT_NE(flipped_head, crop_head);
  EXPECT_EQ(Graph()->CommitCount(), 2u);
  EXPECT_EQ(Working()->Document().Geometry().Orientation(), FrameOrientation::Transpose);
  EXPECT_EQ(Working()->Document().Geometry().ToJson(false), crop);

  ASSERT_EQ(apply().kind, alcedo::EditorEditOutcome::Kind::RenderRouted);
  const auto restored_head = Head();
  EXPECT_TRUE(pending.empty());
  EXPECT_EQ(Graph()->CommitCount(), 3u);
  EXPECT_EQ(Working()->Document().Geometry().Orientation(), FrameOrientation::Rotate90Clockwise);
  EXPECT_EQ(Working()->Document().Geometry().ToJson(false), crop);

  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Head(), flipped_head);
  EXPECT_EQ(Working()->Document().Geometry().Orientation(), FrameOrientation::Transpose);
  EXPECT_EQ(Working()->Document().Geometry().ToJson(false), crop);
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_EQ(Head(), restored_head);
  EXPECT_EQ(Working()->Document().Geometry().Orientation(), FrameOrientation::Rotate90Clockwise);
  EXPECT_EQ(Working()->Document().Geometry().ToJson(false), crop);
}

/// The revision 7 Default document with the RAW import look before #891. The pinned hashes
/// below include the prior contrast of 15 and the identity curve.
auto DefaultDocumentWithTheImportLookBeforeFilmLike() -> alcedo::PipelineDocument {
  auto  document = alcedo::CreateDefaultPipelineDocument();
  auto* grade    = document.PrimaryGrade();
  grade->FindAdjustmentByType(alcedo::type_ids::Contrast())
      ->LoadJson({{"contrast", alcedo::kImportLookContrastBeforeFilmLike}});
  dynamic_cast<alcedo::CurveModel*>(grade->FindAdjustmentByType(alcedo::type_ids::Curve()))
      ->SetPoints(alcedo::IdentityCurvePoints());
  auto stored = document.ToJson();
  stored["format_version"] = alcedo::kCropRotateDocumentFormatVersion;
  stored["geometry"] = document.Geometry().ToJson(false, false);
  return alcedo::PipelineDocument::FromJson(stored);
}

/// The package of a whole Default document with the import look before #891 and exposure
/// @p exposure_ev: the source of the pinned paste hashes.
auto ExposurePackageWithTheImportLookBeforeFilmLike(double exposure_ev)
    -> alcedo::AdjustmentTransferPackage {
  auto document = DefaultDocumentWithTheImportLookBeforeFilmLike();
  alcedo::test::PatchDocumentField(&document, alcedo::test::ColorGradeFieldTarget("exposure"),
                                   nlohmann::json{{"exposure_ev", exposure_ev}});
  return alcedo::test::CaptureDocumentPackage(document);
}

// Commit hashes fold root id, parent, created_at_ns, and the canonical batch payload. The test pins
// the root id and the CommitClock so the hashes depend only on the edit payloads. The expected
// values were recorded at fd7dae19 (after G10.1, before G10.2 removed the stage mirror); the
// contrast hashes were re-recorded when the product Default look gained contrast +15, which the
// contrast commit payload folds in as its prior value. The root keeps that look since the
// Film-like curve replaced it (#891).
TEST_F(EditorSessionHistoryPortTest, ExposureEditSequenceProducesUnchangedCommitAndChainHashes) {
  lease_ =
      alcedo::test::MakeInMemoryEditorLease(42, DefaultDocumentWithTheImportLookBeforeFilmLike());
  const auto root_id = alcedo::Hash128::FromString("0123456789abcdef0fedcba987654321");
  lease_.graph_      = alcedo::CommitGraph::CreateEmptyWithRootId(42, root_id);
  // A previous timestamp far after the wall clock makes NextGlobal return previous + 1.
  constexpr std::uint64_t kPinnedPreviousNs = 0x7000'0000'0000'0000ULL;
  alcedo::edit_history_test::CommitClockAccess::ResetGlobal(kPinnedPreviousNs);

  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_TRUE(CommitSettled(history_, handle, "exposure", R"({"exposure":0.5})", &error)) << error;
  const auto exposure_head  = Head();
  const auto exposure_chain = Chain();
  ASSERT_TRUE(CommitSettled(history_, handle, "contrast", R"({"contrast":10})", &error)) << error;
  const auto contrast_head  = Head();
  const auto contrast_chain = Chain();
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  const auto undo_head  = Head();
  const auto undo_chain = Chain();
  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  const auto redo_head  = Head();
  const auto redo_chain = Chain();
  alcedo::edit_history_test::CommitClockAccess::ResetGlobal();

  ASSERT_TRUE(exposure_head.has_value());
  ASSERT_TRUE(contrast_head.has_value());
  EXPECT_EQ(exposure_head->ToString(), "b6cf9394111073bfab5f5020f7c5c9c3");
  EXPECT_EQ(exposure_chain.ToString(), "e89bc194d74eae2ca7e4e4f1b6fec12a");
  EXPECT_EQ(contrast_head->ToString(), "b60e5bc54c5fe26494f7cda891eb2ad8");
  EXPECT_EQ(contrast_chain.ToString(), "b721581fca24fb5ec96280d8b42b01b5");
  EXPECT_EQ(undo_head, exposure_head);
  EXPECT_EQ(undo_chain, exposure_chain);
  EXPECT_EQ(redo_head, contrast_head);
  EXPECT_EQ(redo_chain, contrast_chain);
}

// G10.3 changed Checkout and Paste to build-then-swap. The pinned root id and CommitClock make the
// hashes depend only on the payloads. The exposure hashes are from cd0a4f2e. Paste serializes
// the current Grade Models. The Windows Release history test built before the combined
// geometry phases produces the pinned paste hashes below. The root keeps the import look
// before the Film-like curve (#891).
TEST_F(EditorSessionHistoryPortTest, CheckoutAndPasteHashesAreUnchanged) {
  lease_ =
      alcedo::test::MakeInMemoryEditorLease(42, DefaultDocumentWithTheImportLookBeforeFilmLike());
  const auto root_id = alcedo::Hash128::FromString("0123456789abcdef0fedcba987654321");
  lease_.graph_      = alcedo::CommitGraph::CreateEmptyWithRootId(42, root_id);
  constexpr std::uint64_t kPinnedPreviousNs = 0x7000'0000'0000'0000ULL;
  alcedo::edit_history_test::CommitClockAccess::ResetGlobal(kPinnedPreviousNs);

  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto default_version = Graph()->GetActiveVersionId();
  ASSERT_TRUE(CommitSettled(history_, handle, "exposure", R"({"exposure":0.5})", &error)) << error;
  const auto                             edit_head  = Head();
  const auto                             edit_chain = Chain();

  // Paste folds newly generated node ids into its batch; a counting source makes them fixed.
  alcedo::CountingTransferIdentitySource identities;
  alcedo::SetDocumentTransferIdentitySourceForTesting(&identities);
  alcedo::AdjustmentPasteResult paste_result;
  const bool                    pasted = history_.PasteLiveRootRelativeVersion(
      handle, ExposurePackageWithTheImportLookBeforeFilmLike(1.25), "Pasted", &paste_result,
      &error);
  alcedo::SetDocumentTransferIdentitySourceForTesting(nullptr);
  ASSERT_TRUE(pasted) << error;
  const auto paste_head  = Head();
  const auto paste_chain = Chain();

  ASSERT_TRUE(history_.CheckoutVersion(handle, default_version, &error)) << error;
  const auto checkout_default_head  = Head();
  const auto checkout_default_chain = Chain();
  const auto default_exposure       = DocumentExposureEv(Working()->Document());
  ASSERT_TRUE(history_.CheckoutVersion(handle, paste_result.new_version_id, &error)) << error;
  const auto checkout_pasted_head  = Head();
  const auto checkout_pasted_chain = Chain();
  const auto pasted_exposure       = DocumentExposureEv(Working()->Document());
  alcedo::edit_history_test::CommitClockAccess::ResetGlobal();

  ASSERT_TRUE(edit_head.has_value());
  ASSERT_TRUE(paste_head.has_value());
  EXPECT_EQ(edit_head->ToString(), "b6cf9394111073bfab5f5020f7c5c9c3");
  EXPECT_EQ(edit_chain.ToString(), "e89bc194d74eae2ca7e4e4f1b6fec12a");
  EXPECT_EQ(paste_head->ToString(), "c609b37491b4f7a2af7d146f7d0694c7");
  EXPECT_EQ(paste_chain.ToString(), "6066b2afb0170a803d22c19dca59cfa2");
  EXPECT_EQ(checkout_default_head, edit_head);
  EXPECT_EQ(checkout_default_chain, edit_chain);
  EXPECT_EQ(checkout_pasted_head, paste_head);
  EXPECT_EQ(checkout_pasted_chain, paste_chain);
  ASSERT_TRUE(default_exposure.has_value());
  ASSERT_TRUE(pasted_exposure.has_value());
  EXPECT_DOUBLE_EQ(*default_exposure, 0.5);
  EXPECT_DOUBLE_EQ(*pasted_exposure, 1.25);
}

TEST_F(EditorSessionHistoryPortTest, LivePreviewWriteChangesOnlyDocument) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;

  const auto preview = WithColorGradeTarget({"exposure", R"({"exposure":0.6})", false});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, preview, &error)) << error;
  const auto preview_exposure = DocumentExposureEv(Working()->Document());
  ASSERT_TRUE(preview_exposure.has_value());
  EXPECT_NEAR(*preview_exposure, 0.6, 1e-6);
  EXPECT_EQ(Graph()->CommitCount(), 0u);

  const auto settled = WithColorGradeTarget({"exposure", R"({"exposure":0.6})", true});
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;
  EXPECT_EQ(Graph()->CommitCount(), 1u);
}

TEST_F(EditorSessionHistoryPortTest, UndoRedoRestoresDocumentValuesAndHead) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto contrast_before = DocumentFieldNumber(Working()->Document(), "contrast", "contrast");
  ASSERT_TRUE(contrast_before.has_value());

  ASSERT_TRUE(CommitSettled(history_, handle, "exposure", R"({"exposure":0.5})", &error)) << error;
  const auto exposure_head = Head();
  ASSERT_TRUE(CommitSettled(history_, handle, "contrast", R"({"contrast":10})", &error)) << error;
  const auto contrast_head = Head();
  ASSERT_NE(exposure_head, contrast_head);

  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Head(), exposure_head);
  EXPECT_EQ(DocumentFieldNumber(Working()->Document(), "contrast", "contrast"), contrast_before);
  const auto exposure_after_undo = DocumentExposureEv(Working()->Document());
  ASSERT_TRUE(exposure_after_undo.has_value());
  EXPECT_NEAR(*exposure_after_undo, 0.5, 1e-6);
  const auto panel_contrast_after_undo = PanelScalarValue(history_, handle, "contrast");
  ASSERT_TRUE(panel_contrast_after_undo.has_value());
  EXPECT_FLOAT_EQ(*panel_contrast_after_undo, static_cast<float>(*contrast_before));

  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_EQ(Head(), contrast_head);
  const auto contrast_after_redo =
      DocumentFieldNumber(Working()->Document(), "contrast", "contrast");
  ASSERT_TRUE(contrast_after_redo.has_value());
  EXPECT_NEAR(*contrast_after_redo, 10.0, 1e-6);
  const auto panel_contrast_after_redo = PanelScalarValue(history_, handle, "contrast");
  ASSERT_TRUE(panel_contrast_after_redo.has_value());
  EXPECT_FLOAT_EQ(*panel_contrast_after_redo, 10.0f);
}

// A curve field accepts only a curve write. The Model rejects the scalar write before it changes
// any value, so the document and the commit graph stay as they were.
TEST_F(EditorSessionHistoryPortTest, RejectedWriteKeepsDocumentAndCreatesNoCommit) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  auto history = std::shared_ptr<alcedo::IEditorHistoryPort>(
      static_cast<alcedo::IEditorHistoryPort*>(&history_), [](alcedo::IEditorHistoryPort*) {});
  alcedo::EditorSessionEditController edit({history});
  alcedo::EditorSessionIdentity       identity;
  identity.element_id = 42;

  const auto document_before = alcedo::CanonicalPipelineDocumentJson(Working()->Document());
  auto       rejected        = alcedo::test::ScalarPatch("curve", 0.5f, true);
  rejected.target            = ColorGradeTargetForField("curve");
  const auto outcome         = edit.HandlePatch(rejected, true, handle, identity);

  EXPECT_EQ(outcome.kind, alcedo::EditorEditOutcome::Kind::Rejected);
  EXPECT_FALSE(outcome.message.empty());
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), document_before);
  EXPECT_EQ(Graph()->CommitCount(), 0u);
  EXPECT_FALSE(Head().has_value());
}

// The preview write reaches the document; the settled commit then fails at WAL append. The history
// owner restores the before value and keeps the previous head.
TEST_F(EditorSessionHistoryPortTest, WalAppendFailureRestoresBeforeValue) {
  const auto blocker_path = journal_path_.parent_path() / ("not-a-directory-" +
                                                          journal_path_.stem().string());
  history_.SetServices(EditorSessionHistoryPort::Services{
      [blocker_path](sl_element_id_t) { return blocker_path / "image-42.wal"; }});
  {
    std::ofstream blocker(blocker_path, std::ios::binary);
    ASSERT_TRUE(blocker.is_open());
    blocker << "block";
  }
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto exposure_before = DocumentExposureEv(Working()->Document());
  ASSERT_TRUE(exposure_before.has_value());
  const auto head_before = Head();

  const auto preview = WithColorGradeTarget({"exposure", R"({"exposure":1.25})", false});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, preview, &error)) << error;
  const auto preview_exposure = DocumentExposureEv(Working()->Document());
  ASSERT_TRUE(preview_exposure.has_value());
  EXPECT_NEAR(*preview_exposure, 1.25, 1e-6);

  const auto settled = WithColorGradeTarget({"exposure", R"({"exposure":1.25})", true});
  EXPECT_FALSE(history_.CommitAdjustment(handle, settled, &error));
  EXPECT_FALSE(error.empty());
  EXPECT_EQ(DocumentExposureEv(Working()->Document()), exposure_before);
  EXPECT_EQ(Head(), head_before);
  EXPECT_EQ(Graph()->CommitCount(), 0u);

  std::error_code ec;
  std::filesystem::remove(blocker_path, ec);
}

TEST_F(EditorSessionHistoryPortTest, LiveWriteProjectsTypedExposureWithoutReadingParamsJson) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto preview = WithColorGradeTarget({"exposure", R"({"exposure":0.75})", false});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, preview, &error)) << error;

  alcedo::EditorPanelProjection projection;
  ASSERT_TRUE(history_.ReadPanelProjection(handle, &projection, &error)) << error;
  const alcedo::EditorPanelFieldPresentation* exposure = nullptr;
  for (const auto& field : projection.fields) {
    if (field.field_key == "exposure") {
      exposure = &field;
      break;
    }
  }
  ASSERT_NE(exposure, nullptr);
  const auto* scalar = std::get_if<alcedo::EditorPanelScalarValue>(&exposure->value);
  ASSERT_NE(scalar, nullptr);
  EXPECT_FLOAT_EQ(scalar->value, 0.75f);
  EXPECT_EQ(exposure->source.adjustment_instance_id.Value(), "grade.primary.exposure");
}

TEST_F(EditorSessionHistoryPortTest, UnspecifiedWriteUsesSelectedProjectionNodeNotPrimaryGrade) {
  auto root_document = alcedo::CreateDefaultPipelineDocument();
  ASSERT_TRUE(
      alcedo::AddCleanColorGrade(root_document, alcedo::NodeId{"drt"}, alcedo::NodeId{"grade.b"})
          .empty());
  lease_ = alcedo::test::MakeInMemoryEditorLease(42, std::move(root_document));
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_TRUE(history_.SetPanelProjectionNode(handle, alcedo::NodeId{"grade.b"}, 1, &error))
      << error;

  alcedo::EditorAdjustmentPatch patch;
  patch.field_key = "exposure";
  patch.write     = alcedo::EditorScalarWrite{0.25f};
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, patch, &error)) << error;

  const auto  working = Working();
  const auto* extra   = dynamic_cast<const alcedo::ColorGradeNodeModel*>(
      working->Document().Graph().FindNode(alcedo::NodeId{"grade.b"}));
  const auto* primary = working->Document().PrimaryGrade();
  ASSERT_NE(extra, nullptr);
  ASSERT_NE(primary, nullptr);
  const auto* extra_exposure = dynamic_cast<const alcedo::ExposureModel*>(
      extra->FindAdjustmentByType(alcedo::type_ids::Exposure()));
  const auto* primary_exposure = dynamic_cast<const alcedo::ExposureModel*>(
      primary->FindAdjustmentByType(alcedo::type_ids::Exposure()));
  ASSERT_NE(extra_exposure, nullptr);
  ASSERT_NE(primary_exposure, nullptr);
  EXPECT_FLOAT_EQ(extra_exposure->Value(), 0.25f);
  EXPECT_FLOAT_EQ(primary_exposure->Value(), alcedo::kDefaultPipelineExposureEv);

  alcedo::EditorPanelProjection projection;
  ASSERT_TRUE(history_.ReadPanelProjection(handle, &projection, &error)) << error;
  const alcedo::EditorPanelFieldPresentation* exposure = nullptr;
  for (const auto& field : projection.fields) {
    if (field.field_key == "exposure") {
      exposure = &field;
      break;
    }
  }
  ASSERT_NE(exposure, nullptr);
  const auto* scalar = std::get_if<alcedo::EditorPanelScalarValue>(&exposure->value);
  ASSERT_NE(scalar, nullptr);
  EXPECT_FLOAT_EQ(scalar->value, 0.25f);
  EXPECT_EQ(exposure->source.node_id, alcedo::NodeId{"grade.b"});
  EXPECT_NE(exposure->source.adjustment_instance_id.Value(), "grade.primary.exposure");
}

TEST_F(EditorSessionHistoryPortTest, BranchingVersionHistoryAllowsSwitchingWithoutMergeCommits) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;

  // Commit settled edit on main version.
  const auto preview = WithColorGradeTarget({"exposure", R"({"exposure":0.0})", true});
  const auto settled = WithColorGradeTarget({"exposure", R"({"exposure":0.5})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, preview, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;
  const auto main_head = Head();
  ASSERT_TRUE(main_head.has_value());

  alcedo::version_ref_id_t main_version{};
  ASSERT_TRUE(history_.ReadActiveVersionId(handle, &main_version, &error)) << error;

  // Create branch version at root.
  alcedo::version_ref_id_t branch_version{};
  ASSERT_TRUE(history_.CreateRootVersionAndCheckout(handle, "Branch", &branch_version, &error))
      << error;
  EXPECT_FALSE(Head().has_value());

  // Commit on branch version.
  const auto preview2 = WithColorGradeTarget({"contrast", R"({"contrast":0.3})", false});
  const auto settled2 = WithColorGradeTarget({"contrast", R"({"contrast":0.3})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, preview2, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled2, &error)) << error;
  const auto branch_head = Head();
  ASSERT_TRUE(branch_head.has_value());
  EXPECT_NE(*branch_head, *main_head);

  // First-parent chain for branch only contains branch commit.
  const auto branch_chain = Graph()->FirstParentChain(*branch_head);
  ASSERT_EQ(branch_chain.size(), 1u);
  EXPECT_EQ(branch_chain[0], *branch_head);

  // Switching back to the main Version restores its head without a merge commit.
  ASSERT_TRUE(history_.CheckoutVersion(handle, main_version, &error)) << error;
  EXPECT_EQ(Head(), main_head);
  EXPECT_EQ(Graph()->CommitCount(), 2u);
}

template <typename T, typename = void>
struct HasBeginLiveMerge : std::false_type {};
template <typename T>
struct HasBeginLiveMerge<T, std::void_t<decltype(&T::BeginLiveMerge)>> : std::true_type {};

TEST_F(EditorSessionHistoryPortTest, HistoryPortSurfaceHasNoMergeMethods) {
  static_assert(!HasBeginLiveMerge<alcedo::IEditorHistoryPort>::value,
                "IEditorHistoryPort must not contain BeginLiveMerge");
}

TEST_F(EditorSessionHistoryPortTest, TransferCandidateBuildFailureLeavesPublishedGraphUntouched) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;

  const auto                    active_version = Graph()->GetActiveVersionId();
  const auto                    commit_count   = Graph()->CommitCount();
  alcedo::AdjustmentPasteResult paste_result;
  EXPECT_FALSE(history_.PasteLiveRootRelativeVersion(
      handle, alcedo::AdjustmentTransferPackage{}, "Pasted", &paste_result, &error));
  EXPECT_FALSE(error.empty());
  EXPECT_FALSE(paste_result.pasted);
  EXPECT_EQ(Graph()->GetActiveVersionId(), active_version);
  EXPECT_EQ(Graph()->CommitCount(), commit_count);
  EXPECT_FALSE(Head().has_value());
}

TEST_F(EditorSessionHistoryPortTest, PasteCreatesNewVersionAndLiveDocumentReceivesPastedValue) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;

  const auto                    prior_version = Graph()->GetActiveVersionId();
  const auto package = MakeExposureTransferPackage(1.5);
  alcedo::AdjustmentPasteResult paste_result;
  ASSERT_TRUE(history_.PasteLiveRootRelativeVersion(handle, package, "Pasted Live", &paste_result,
                                                    &error))
      << error;
  ASSERT_TRUE(paste_result.pasted);
  EXPECT_EQ(paste_result.prior_version_id, prior_version);
  EXPECT_NE(Graph()->GetActiveVersionId(), prior_version);
  EXPECT_EQ(Graph()->GetActiveVersionId(), paste_result.new_version_id);
  ASSERT_TRUE(Head().has_value());
  EXPECT_EQ(*Head(), paste_result.new_head);

  const auto exposure = DocumentExposureEv(Working()->Document());
  ASSERT_TRUE(exposure.has_value());
  EXPECT_DOUBLE_EQ(*exposure, 1.5);

  EXPECT_EQ(Graph()->CommitCount(), 1u);
  // A Paste without attribution is a commit of the user.
  EXPECT_EQ(Graph()->FindCommitAttribution(paste_result.new_head), nullptr);
}

TEST_F(EditorSessionHistoryPortTest, AgentPasteCommitCarriesAgentAttribution) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;

  const alcedo::EditCommitAttribution attribution{std::string(alcedo::kEditCommitAuthorAgent),
                                                  "apply the look"};
  alcedo::AdjustmentPasteResult       paste_result;
  ASSERT_TRUE(history_.PasteLiveRootRelativeVersion(
      handle, MakeExposureTransferPackage(1.5), "Pasted Live", &paste_result, &error, attribution))
      << error;
  ASSERT_TRUE(paste_result.pasted);
  const auto  graph  = Graph();
  const auto* stored = graph->FindCommitAttribution(paste_result.new_head);
  ASSERT_NE(stored, nullptr);
  EXPECT_EQ(*stored, attribution);
}

TEST_F(EditorSessionHistoryPortTest, TypedEditChangesDocumentBeforeOrWithWalAppend) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;

  ASSERT_TRUE(CommitSettled(history_, handle, "exposure", R"({"exposure":0.5})", &error))
      << error;
  nlohmann::json actual;
  ASSERT_TRUE(ReadEditorParameterJson(Working()->Document(), ColorGradeTargetForField("exposure"),
                                      &actual, &error))
      << error;
  EXPECT_FLOAT_EQ(actual.at("exposure_ev").get<float>(), 0.5f);

  alcedo::MiniGitJournal journal(journal_path_);
  ASSERT_TRUE(journal.Load(&error)) << error;
  EXPECT_FALSE(journal.records().empty());
}

TEST_F(EditorSessionHistoryPortTest, SettledEditPublishesDocumentValueToPanelProjection) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;

  ASSERT_TRUE(CommitSettled(history_, handle, "exposure", R"({"exposure":0.75})", &error))
      << error;
  const auto panel_exposure = PanelScalarValue(history_, handle, "exposure");
  ASSERT_TRUE(panel_exposure.has_value());
  EXPECT_FLOAT_EQ(*panel_exposure, 0.75f);

  nlohmann::json actual;
  ASSERT_TRUE(ReadEditorParameterJson(Working()->Document(), ColorGradeTargetForField("exposure"),
                                      &actual, &error))
      << error;
  EXPECT_FLOAT_EQ(actual.at("exposure_ev").get<float>(), 0.75f);
}

TEST_F(EditorSessionHistoryPortTest, LivePasteRefreshesPanelProjectionFromPastedDocument) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_TRUE(CommitSettled(history_, handle, "exposure", R"({"exposure":0.25})", &error))
      << error;
  ASSERT_EQ(PanelScalarValue(history_, handle, "exposure"), std::optional<float>{0.25f});

  // The pasted Version replaces every Grade identity. The panels must show the
  // pasted values right after the paste, as they do after a Version checkout.
  alcedo::AdjustmentPasteResult paste_result;
  ASSERT_TRUE(history_.PasteLiveRootRelativeVersion(handle, MakeExposureTransferPackage(0.85),
                                                    "Pasted Version", &paste_result, &error))
      << error;
  ASSERT_TRUE(paste_result.pasted);
  const auto panel_exposure = PanelScalarValue(history_, handle, "exposure");
  ASSERT_TRUE(panel_exposure.has_value());
  EXPECT_FLOAT_EQ(*panel_exposure, 0.85f);
  const auto document_exposure = DocumentExposureEv(Working()->Document());
  ASSERT_TRUE(document_exposure.has_value());
  EXPECT_NEAR(*document_exposure, 0.85, 1e-5);
}

TEST_F(EditorSessionHistoryPortTest,
       PublishedPasteCaptureReopensWithExactVersionHeadChainAndAdjustment) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;

  const auto package = MakeExposureTransferPackage(0.85);
  alcedo::AdjustmentPasteResult paste_result;
  ASSERT_TRUE(history_.PasteLiveRootRelativeVersion(handle, package, "Pasted Version",
                                                    &paste_result, &error))
      << error;
  ASSERT_TRUE(paste_result.pasted);
  auto capture = history_.CaptureSaveCheckpoint(handle, &error);
  ASSERT_TRUE(static_cast<bool>(capture)) << error;
  EXPECT_FALSE(capture->journal_records.empty());
  // Simulate successful materialize: truncate the WAL so reopen only loads the
  // captured graph (journal fold already reflected in materialization commits).
  ASSERT_TRUE(history_.DiscardMaterializedJournalThrough(
      handle, *capture->last_journal_sequence, &error))
      << error;

  const auto published_version  = Graph()->GetActiveVersionId();
  const auto published_head     = Head();
  const auto published_chain    = Chain();
  const auto published_exposure = DocumentExposureEv(Working()->Document());
  history_.Release(handle);

  // Rebuild a fresh history port from the live capture materialization.
  ASSERT_TRUE(capture->materialization.image_state.serialized_pipeline_state.has_value());
  const auto checkpoint = alcedo::DecodePipelineDocumentCheckpoint(
      *capture->materialization.image_state.serialized_pipeline_state);
  nlohmann::json captured_exposure;
  std::string    target_error;
  const auto exposure_target =
      alcedo::CompleteCurrentPanelParameterTarget(checkpoint.document, "exposure", &target_error);
  ASSERT_TRUE(exposure_target.has_value()) << target_error;
  ASSERT_TRUE(alcedo::ReadEditorParameterJson(checkpoint.document, *exposure_target,
                                              &captured_exposure, &error))
      << error;
  ASSERT_TRUE(captured_exposure.contains("exposure_ev"));
  EXPECT_NEAR(captured_exposure.at("exposure_ev").get<double>(), 0.85, 1e-5);
  const alcedo::EditorHistoryLease reopened_lease{
      .graph_    = alcedo::CommitGraph::FromParts(capture->materialization.image_state,
                                                  capture->materialization.version_refs,
                                                  capture->materialization.commits),
      .root_     = lease_.root_,
      .document_ = std::make_shared<alcedo::PipelineDocument>(
          alcedo::ClonePipelineDocument(checkpoint.document)),
  };
  auto reopened_pipeline = std::make_shared<EditorSessionPipelinePort>();
  reopened_pipeline->SetServices(EditorSessionPipelineMappers{
      {}, [&reopened_lease](sl_element_id_t) { return CopyEditorLease(reopened_lease); }});
  EditorSessionHistoryPort reopened;
  reopened.SetServices(
      EditorSessionHistoryPort::Services{[this](sl_element_id_t) { return journal_path_; }});
  reopened.SetPipelinePort(reopened_pipeline);
  const auto reopened_handle = reopened.Acquire(42, &error);
  ASSERT_TRUE(reopened_handle.valid) << error;

  const auto reopened_graph = EditorHistoryGraph(reopened, 42);
  ASSERT_NE(reopened_graph, nullptr);
  EXPECT_EQ(reopened_graph->GetActiveVersionId(), published_version);
  EXPECT_EQ(EditorWorkingHead(reopened, 42), published_head);
  EXPECT_EQ(EditorWorkingChain(reopened, 42), published_chain);
  const auto reopened_exposure =
      DocumentExposureEv(EditorWorkingPreview(*reopened_pipeline, 42)->Document());
  ASSERT_TRUE(published_exposure.has_value());
  ASSERT_TRUE(reopened_exposure.has_value());
  EXPECT_NEAR(*reopened_exposure, *published_exposure, 1e-5);
  EXPECT_EQ(reopened_graph->CommitCount(), capture->materialization.commits.size());
  reopened.Release(reopened_handle);
}

TEST_F(EditorSessionHistoryPortTest,
       UnsupportedAdjustmentFieldFailsBeforeMiniGitPublication) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto commit_count_before = Graph()->CommitCount();

  const auto unsupported =
      WithColorGradeTarget({"not_a_supported_adjustment", R"({})", false});
  EXPECT_FALSE(history_.CaptureAdjustmentBeforePreview(handle, unsupported, &error));
  EXPECT_FALSE(error.empty());
  EXPECT_EQ(Graph()->CommitCount(), commit_count_before);
  EXPECT_FALSE(Head().has_value());

  alcedo::MiniGitJournal journal(journal_path_);
  std::string            journal_error;
  ASSERT_TRUE(journal.Load(&journal_error)) << journal_error;
  EXPECT_TRUE(journal.records().empty());
}

// The save capture runs on the session owner thread, the only writer of the working document, so
// it serializes the working document directly. It must hold the committed values, and a capture
// while a preview value is on the document must fail instead of saving the preview.
TEST_F(EditorSessionHistoryPortTest, SaveCaptureSerializesTheWorkingDocumentOfTheCommittedHead) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_TRUE(CommitSettled(history_, handle, "exposure", R"({"exposure":0.8})", &error)) << error;

  const auto capture = history_.CaptureSaveCheckpoint(handle, &error);
  ASSERT_NE(capture, nullptr) << error;
  ASSERT_TRUE(capture->materialization.image_state.serialized_pipeline_state.has_value());
  const auto checkpoint = alcedo::DecodePipelineDocumentCheckpoint(
      *capture->materialization.image_state.serialized_pipeline_state);
  EXPECT_EQ(checkpoint.head_commit_hash, Head());
  EXPECT_EQ(checkpoint.transaction_chain_hash, Chain());
  const auto captured_exposure = DocumentExposureEv(checkpoint.document);
  ASSERT_TRUE(captured_exposure.has_value());
  EXPECT_NEAR(*captured_exposure, 0.8, 1e-6);
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(checkpoint.document),
            alcedo::CanonicalPipelineDocumentJson(Working()->Document()));

  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(
      handle, WithColorGradeTarget({"exposure", R"({"exposure":1.3})", false}), &error))
      << error;
  error.clear();
  EXPECT_EQ(history_.CaptureSaveCheckpoint(handle, &error), nullptr);
  EXPECT_NE(error.find("unsettled"), std::string::npos) << error;
}

TEST_F(EditorSessionHistoryPortTest,
       ProductionHistoryPortCaptureContainsElementVersionRootHeadHashStateSequenceRangeAndRecords) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto first = WithColorGradeTarget({"exposure", R"({"exposure":0.5})", true});
  const auto second = WithColorGradeTarget({"exposure", R"({"exposure":1.25})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, first, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, first, &error)) << error;
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, second, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, second, &error)) << error;

  // Production entry surface — not the project fixture helper.
  auto capture = history_.CaptureSaveCheckpoint(handle, &error);
  ASSERT_TRUE(static_cast<bool>(capture)) << error;
  EXPECT_EQ(capture->element_id, 42u);
  EXPECT_EQ(capture->version_id, Graph()->GetActiveVersionId());
  EXPECT_EQ(capture->root_id, Graph()->GetRootId());
  EXPECT_EQ(capture->version_id, capture->materialization.image_state.active_version_id);
  EXPECT_EQ(capture->root_id, capture->materialization.image_state.root_id);
  EXPECT_EQ(capture->journal_path, journal_path_);
  ASSERT_EQ(capture->journal_records.size(), 2u);
  ASSERT_TRUE(capture->has_journal_range());
  EXPECT_EQ(*capture->first_journal_sequence, 1u);
  EXPECT_EQ(*capture->last_journal_sequence, 2u);
  EXPECT_EQ(capture->journal_records.front().sequence, 1u);
  EXPECT_EQ(capture->journal_records.back().sequence, 2u);
  EXPECT_EQ(capture->working_head, Head());
  EXPECT_EQ(capture->transaction_chain_hash, Chain());
  EXPECT_EQ(capture->materialization.image_state.element_id, 42u);
  ASSERT_TRUE(capture->materialization.image_state.serialized_pipeline_state.has_value());
}

TEST_F(EditorSessionHistoryPortTest,
       DiscardMaterializedJournalThroughDropsLivePrefixForSameSessionCapture) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto settled = WithColorGradeTarget({"exposure", R"({"exposure":0.9})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, settled, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;

  auto first = history_.CaptureSaveCheckpoint(handle, &error);
  ASSERT_TRUE(static_cast<bool>(first)) << error;
  ASSERT_TRUE(first->has_journal_range());
  ASSERT_TRUE(history_.DiscardMaterializedJournalThrough(handle, *first->last_journal_sequence,
                                                         &error))
      << error;

  auto second = history_.CaptureSaveCheckpoint(handle, &error);
  ASSERT_TRUE(static_cast<bool>(second)) << error;
  EXPECT_TRUE(second->journal_records.empty());
  EXPECT_FALSE(second->has_journal_range());
}

TEST_F(EditorSessionHistoryPortTest,
       DiscardReturnsToMaterializedHeadAndClearsUnmaterializedHistory) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;

  const auto first = WithColorGradeTarget({"exposure", R"({"exposure":0.4})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, first, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, first, &error)) << error;
  ASSERT_TRUE(history_.SyncMaterializedStateAfterCheckpoint(handle, &error)) << error;

  const auto materialized_exposure = DocumentExposureEv(Working()->Document());
  ASSERT_TRUE(materialized_exposure.has_value());
  const auto materialized_head = Graph()->GetImageEditState().materialized_head_commit_hash;

  const auto second = WithColorGradeTarget({"exposure", R"({"exposure":0.9})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, second, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, second, &error)) << error;
  EXPECT_TRUE(history_.HasUnmaterializedChanges(handle, &error)) << error;

  ASSERT_TRUE(history_.DiscardUnmaterializedChanges(handle, &error)) << error;
  EXPECT_FALSE(history_.HasUnmaterializedChanges(handle, &error)) << error;
  EXPECT_EQ(Head(), materialized_head);
  EXPECT_TRUE(Graph()->GetImageEditState().materialized_head_commit_hash.has_value());

  EXPECT_EQ(DocumentExposureEv(Working()->Document()), materialized_exposure);
  const auto panel_exposure = PanelScalarValue(history_, handle, "exposure");
  ASSERT_TRUE(panel_exposure.has_value());
  EXPECT_FLOAT_EQ(*panel_exposure, static_cast<float>(*materialized_exposure));
  EXPECT_TRUE(history_.CaptureSaveCheckpoint(handle, &error)->journal_records.empty());
}

TEST_F(EditorSessionHistoryPortTest,
       SyncMaterializedStateAfterCheckpointMirrorsActiveHeadIntoInMemoryState) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto settled = WithColorGradeTarget({"exposure", R"({"exposure":0.4})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, settled, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;

  const auto active_head = Graph()->GetActiveVersionRef().head_commit_hash;
  ASSERT_TRUE(active_head.has_value()) << "a settled commit must advance the working head";
  // The checkpoint has not reconciled yet; the in-memory materialized head stays at root.
  EXPECT_FALSE(Graph()->GetImageEditState().materialized_head_commit_hash.has_value())
      << "materialized head must stay at root until a checkpoint materializes it";

  ASSERT_TRUE(history_.SyncMaterializedStateAfterCheckpoint(handle, &error)) << error;
  EXPECT_EQ(Graph()->GetImageEditState().materialized_head_commit_hash, active_head);
  EXPECT_EQ(Graph()->GetImageEditState().materialized_transaction_chain_hash,
            Graph()->ChainHashForHead(active_head));
}

TEST_F(EditorSessionHistoryPortTest, JournalAppendFailureKeepsWorkingHeadAtRoot) {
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
  const auto settled = WithColorGradeTarget({"exposure", R"({"exposure":1.25})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, settled, &error)) << error;
  EXPECT_FALSE(history_.CommitAdjustment(handle, settled, &error));
  EXPECT_FALSE(error.empty());
  EXPECT_FALSE(Head().has_value());
  std::error_code ec;
  std::filesystem::remove(journal_path_.parent_path() / "not-a-directory", ec);
}

TEST_F(EditorSessionHistoryPortTest, JournalAppendFailureRestoresDocumentHeadAndProjection) {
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
  const auto before_hash = alcedo::CanonicalPipelineDocumentJson(Working()->Document());
  const auto before_head = Head();
  const auto settled     = WithColorGradeTarget({"exposure", R"({"exposure":1.25})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, settled, &error)) << error;
  EXPECT_FALSE(history_.CommitAdjustment(handle, settled, &error));
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), before_hash);
  EXPECT_EQ(Head(), before_head);
  alcedo::EditorHistorySnapshot snapshot;
  ASSERT_TRUE(history_.ReadHistorySnapshot(handle, &snapshot, &error)) << error;
  EXPECT_TRUE(snapshot.commits.empty());
  EXPECT_FALSE(snapshot.can_undo);
  std::error_code ec;
  std::filesystem::remove(journal_path_.parent_path() / "not-a-directory", ec);
}

TEST_F(EditorSessionHistoryPortTest, ReopenReplaysJournalIntoWorkingPipeline) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto settled = WithColorGradeTarget({"exposure", R"({"exposure":1.25})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, settled, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;
  history_.Release(handle);

  // The reopened lease holds the history without the journaled commit, as storage does after a
  // crash before the save.
  auto reopened_pipeline = std::make_shared<EditorSessionPipelinePort>();
  reopened_pipeline->SetServices(EditorSessionPipelineMappers{
      {}, [this](sl_element_id_t) { return CopyEditorLease(lease_); }});
  EditorSessionHistoryPort reopened;
  reopened.SetServices(
      EditorSessionHistoryPort::Services{[this](sl_element_id_t) { return journal_path_; }});
  reopened.SetPipelinePort(reopened_pipeline);
  const auto reopened_handle = reopened.Acquire(42, &error);
  ASSERT_TRUE(reopened_handle.valid) << error;
  const auto reopened_graph = EditorHistoryGraph(reopened, 42);
  ASSERT_NE(reopened_graph, nullptr);
  EXPECT_EQ(reopened_graph->CommitCount(), 1u);
  EXPECT_TRUE(EditorWorkingHead(reopened, 42).has_value());
  const auto reopened_exposure =
      DocumentExposureEv(EditorWorkingPreview(*reopened_pipeline, 42)->Document());
  ASSERT_TRUE(reopened_exposure.has_value());
  EXPECT_NEAR(*reopened_exposure, 1.25, 1e-6);
  reopened.Release(reopened_handle);
}

/// Phase 4A: capture returns an owned value; a second capture does not require a
/// side-map TakeSaveCapture, and the same shared_ptr identity reaches a store.
TEST_F(EditorSessionHistoryPortTest, ProductionCaptureValueReachesCheckpointStoreWithoutSideMap) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto settled = WithColorGradeTarget({"exposure", R"({"exposure":0.85})", true});
  ASSERT_TRUE(history_.CaptureAdjustmentBeforePreview(handle, settled, &error)) << error;
  ASSERT_TRUE(history_.CommitAdjustment(handle, settled, &error)) << error;

  auto first = history_.CaptureSaveCheckpoint(handle, &error);
  ASSERT_TRUE(static_cast<bool>(first)) << error;
  ASSERT_TRUE(first->has_journal_range());
  const auto* first_raw = first.get();
  const auto  first_head = first->working_head;
  const auto  first_last = *first->last_journal_sequence;

  // Ownership travels as a function argument. The history port keeps no
  // element-ID side map: a second capture returns an independent value.
  auto second = history_.CaptureSaveCheckpoint(handle, &error);
  ASSERT_TRUE(static_cast<bool>(second)) << error;
  EXPECT_NE(second.get(), first_raw);
  EXPECT_EQ(second->working_head, first_head);
  EXPECT_EQ(*second->last_journal_sequence, first_last);
  // First capture remains valid after the second (no Take/rendezvous).
  EXPECT_EQ(first.get(), first_raw);
  EXPECT_EQ(first->journal_records.size(), second->journal_records.size());
}

TEST_F(EditorSessionHistoryPortTest, HistoryProjectionPublishesDisplayNameBeforeValueAndAfterValue) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_TRUE(CommitSettled(history_, handle, "exposure", R"({"exposure":0.35})", &error)) << error;
  ASSERT_TRUE(CommitSettled(history_, handle, "exposure", R"({"exposure":0.46})", &error)) << error;

  alcedo::EditorHistorySnapshot snapshot;
  ASSERT_TRUE(history_.ReadHistorySnapshot(handle, &snapshot, &error)) << error;
  ASSERT_EQ(snapshot.commits.size(), 2u);
  // Newest-first: the head commit is the second exposure edit.
  const auto& head = snapshot.commits.front();
  EXPECT_EQ(head.field_key, "exposure");
  EXPECT_EQ(head.position, alcedo::EditorHistoryTimelinePosition::Current);
  const auto before_exposure = ReadJsonNumber(head.before_value_json, "exposure_ev").has_value()
                                   ? ReadJsonNumber(head.before_value_json, "exposure_ev")
                                   : ReadJsonNumber(head.before_value_json, "exposure");
  const auto after_exposure  = ReadJsonNumber(head.after_value_json, "exposure_ev").has_value()
                                   ? ReadJsonNumber(head.after_value_json, "exposure_ev")
                                   : ReadJsonNumber(head.after_value_json, "exposure");
  ASSERT_TRUE(before_exposure.has_value());
  ASSERT_TRUE(after_exposure.has_value());
  EXPECT_NEAR(*before_exposure, 0.35, 1e-6);
  EXPECT_NEAR(*after_exposure, 0.46, 1e-6);

  const auto pres = PresentEditorHistoryCommit(head.field_key, head.before_value_json,
                                               head.after_value_json, head.before_enabled,
                                               head.after_enabled);
  EXPECT_EQ(pres.display_name.toStdString(), "Exposure");
  EXPECT_EQ(pres.before_text.toStdString(), "+0.35");
  EXPECT_EQ(pres.after_text.toStdString(), "+0.46");
  EXPECT_FALSE(pres.icon_key.isEmpty());
}

TEST_F(EditorSessionHistoryPortTest, AldrtFieldWriteMakesOneHistoryRowWithItsLabel) {
  // Each ALDRT value is its own adjustment item (ALDRT plan, phase AL3): a settled slider write is
  // one history row with the label of the slider, the value before, and the value after.
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_TRUE(CommitSettledDrt(history_, handle, "aldrt_purity", R"({"purity":1.4})", &error))
      << error;

  alcedo::EditorHistorySnapshot snapshot;
  ASSERT_TRUE(history_.ReadHistorySnapshot(handle, &snapshot, &error)) << error;
  ASSERT_EQ(snapshot.commits.size(), 1u);
  const auto& head = snapshot.commits.front();
  EXPECT_EQ(head.field_key, "aldrt_purity");
  EXPECT_NEAR(*ReadJsonNumber(head.before_value_json, "purity"), 1.28, 1e-6);
  EXPECT_NEAR(*ReadJsonNumber(head.after_value_json, "purity"), 1.4, 1e-6);
  const auto pres =
      PresentEditorHistoryCommit(head.field_key, head.before_value_json, head.after_value_json,
                                 head.before_enabled, head.after_enabled);
  EXPECT_EQ(pres.display_name.toStdString(), "Purity");
  EXPECT_EQ(pres.before_text.toStdString(), "1.28");
  EXPECT_EQ(pres.after_text.toStdString(), "1.40");
  EXPECT_EQ(pres.icon_key.toStdString(), ":/history_icons/monitor.svg");

  // Each of the 7 fields presents with its own label and the decimals of its slider.
  for (const auto& aldrt : alcedo::kAldrtFields) {
    const std::string key{alcedo::EditorAldrtModelKey(aldrt)};
    const auto        row =
        PresentEditorHistoryCommit(std::string{aldrt.field_key}, nlohmann::json{{key, 0.1}}.dump(),
                                   nlohmann::json{{key, 0.125}}.dump(), true, true);
    EXPECT_EQ(row.display_name.toStdString(), std::string{aldrt.label}) << aldrt.field_key;
    EXPECT_EQ(row.after_text, QString::number(0.125, 'f', aldrt.decimals)) << aldrt.field_key;
  }
}

// A Clarity or Sharpen row reads its value from the Model JSON of its side. The Model omits detail
// at its default, so a side without the key reads 50; the amounts show with a sign (#1494).
TEST(EditorHistoryCommitPresentationTest, DetailRowsReadTheirValueAndTheOmittedDefault) {
  const auto detail = PresentEditorHistoryCommit(
      "grade_sharpen_detail", R"({"amount":-20.0,"radius":3.0,"threshold":0.0})",
      R"({"amount":-20.0,"radius":3.0,"threshold":0.0,"detail":70.0})", true, true);
  EXPECT_EQ(detail.display_name.toStdString(), "Sharpen Detail");
  EXPECT_EQ(detail.before_text.toStdString(), "50");
  EXPECT_EQ(detail.after_text.toStdString(), "70");
  EXPECT_EQ(detail.delta_text.toStdString(), "50 → 70");

  const auto radius = PresentEditorHistoryCommit(
      "sharpen_radius", R"({"amount":10.0,"radius":3.0,"threshold":0.0})",
      R"({"amount":10.0,"radius":1.5,"threshold":0.0})", true, true);
  EXPECT_EQ(radius.before_text.toStdString(), "3.0");
  EXPECT_EQ(radius.after_text.toStdString(), "1.5");

  // The DRT/Post Sharpen amount: the Model key `amount`, which the row before #1494 did not read.
  const auto amount =
      PresentEditorHistoryCommit("sharpen", R"({"amount":0.0,"radius":3.0,"threshold":0.0})",
                                 R"({"amount":35.0,"radius":3.0,"threshold":0.0})", true, true);
  EXPECT_FALSE(amount.after_text.isEmpty());
  EXPECT_NE(amount.delta_text.toStdString().find("35"), std::string::npos)
      << amount.delta_text.toStdString();
  const auto clarity = PresentEditorHistoryCommit("grade_clarity", R"({"clarity":0.0})",
                                                  R"({"clarity":-30.0})", true, true);
  EXPECT_NE(clarity.after_text.toStdString().find("30"), std::string::npos)
      << clarity.after_text.toStdString();
}

TEST_F(EditorSessionHistoryPortTest, UndoOfAnAldrtFieldRestoresTheEarlierValueAndTheDocumentBytes) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before_bytes = alcedo::CanonicalPipelineDocumentJson(Working()->Document());
  const auto before_head  = Head();
  ASSERT_TRUE(
      CommitSettledDrt(history_, handle, "aldrt_mid_grey", R"({"mid_grey_out":0.12})", &error))
      << error;
  EXPECT_FLOAT_EQ(Working()->Document().Drt()->Params().Aldrt().mid_grey_out, 0.12f);
  EXPECT_NE(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), before_bytes);

  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(Head(), before_head);
  EXPECT_FLOAT_EQ(Working()->Document().Drt()->Params().Aldrt().mid_grey_out, 0.1f);
  // The default writes no key, so the document has the bytes of before.
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), before_bytes);

  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_FLOAT_EQ(Working()->Document().Drt()->Params().Aldrt().mid_grey_out, 0.12f);
}

TEST_F(EditorSessionHistoryPortTest, AldrtFieldValueOutsideItsRangeIsRejectedAndTheModelStays) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before_bytes = alcedo::CanonicalPipelineDocumentJson(Working()->Document());
  // The parse of the write is the range check of the Model, before any Model changes.
  EXPECT_FALSE(
      alcedo::ParseEditorParameterWrite("aldrt_purity", {{"purity", 9.0}}, &error).has_value());
  EXPECT_EQ(error, "aldrt.purity is 9, outside [0.5, 2]");
  EXPECT_FALSE(
      alcedo::ParseEditorParameterWrite("aldrt_purity", {{"contrast", 1.0}}, &error).has_value());
  EXPECT_FALSE(CommitSettledDrt(history_, handle, "aldrt_purity", R"({"purity":9.0})", &error));
  alcedo::EditorHistorySnapshot snapshot;
  ASSERT_TRUE(history_.ReadHistorySnapshot(handle, &snapshot, &error)) << error;
  EXPECT_TRUE(snapshot.commits.empty());
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), before_bytes);
}

/// A RAW document whose DRT has the stored params of a 0.3.8 document (method `open_drt`).
auto StoredOpenDrtDocument() -> alcedo::PipelineDocument {
  auto document = alcedo::CreateDefaultPipelineDocument();
  document.Drt()->Params().LoadJson(alcedo::test::StoredOpenDrtParamsJson());
  return document;
}

/// The DRT params JSON of the working document of image 42.
auto WorkingDrtJson(const std::shared_ptr<const alcedo::PipelineGraphSnapshot>& working)
    -> nlohmann::json {
  return working->Document().Drt()->Params().ToJson();
}

// ALDRT plan, section 2.3, rule 5: an `odt` write of the panel has no object `open_drt`, so the
// first one removes the stored object and the document writes `aldrt`; Undo restores the object
// from the history value, and the document has its bytes of before.
TEST_F(EditorSessionHistoryPortTest, FirstOdtWriteRemovesTheStoredObjectAndUndoRestoresIt) {
  lease_ = alcedo::test::MakeInMemoryEditorLease(42, StoredOpenDrtDocument());
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before_bytes = alcedo::CanonicalPipelineDocumentJson(Working()->Document());
  EXPECT_EQ(WorkingDrtJson(Working()).at("method"), "open_drt");

  // The panel writes the method and the encoding (OdtUiToModel), here with the same values.
  ASSERT_TRUE(CommitSettledDrt(history_, handle, "odt",
                               R"({"odt":{"method":"aldrt","encoding_space":"rec2020",)"
                               R"("encoding_eotf":"st2084","peak_luminance":1000.0}})",
                               &error))
      << error;
  auto drt = WorkingDrtJson(Working());
  EXPECT_EQ(drt.at("method"), "aldrt");
  EXPECT_FALSE(drt.contains("open_drt"));
  EXPECT_EQ(drt.at("encoding_eotf"), "st2084");

  alcedo::EditorHistorySnapshot snapshot;
  ASSERT_TRUE(history_.ReadHistorySnapshot(handle, &snapshot, &error)) << error;
  ASSERT_EQ(snapshot.commits.size(), 1u);
  EXPECT_EQ(snapshot.commits.front().field_key, "odt");
  EXPECT_TRUE(
      nlohmann::json::parse(snapshot.commits.front().before_value_json).contains("open_drt"));

  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(WorkingDrtJson(Working()).at("open_drt"),
            alcedo::test::StoredOpenDrtParamsJson().at("open_drt"));
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), before_bytes);

  ASSERT_TRUE(history_.Redo(handle, &error)) << error;
  EXPECT_FALSE(WorkingDrtJson(Working()).contains("open_drt"));
  EXPECT_EQ(WorkingDrtJson(Working()).at("method"), "aldrt");
}

// Rule 6: an ALDRT slider write keeps the stored object and the method string `open_drt`.
TEST_F(EditorSessionHistoryPortTest, AldrtSliderWriteKeepsTheStoredObject) {
  lease_ = alcedo::test::MakeInMemoryEditorLease(42, StoredOpenDrtDocument());
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto before_bytes = alcedo::CanonicalPipelineDocumentJson(Working()->Document());

  ASSERT_TRUE(CommitSettledDrt(history_, handle, "aldrt_purity", R"({"purity":1.4})", &error))
      << error;
  const auto drt = WorkingDrtJson(Working());
  EXPECT_EQ(drt.at("method"), "open_drt");
  EXPECT_EQ(drt.at("open_drt"), alcedo::test::StoredOpenDrtParamsJson().at("open_drt"));
  EXPECT_FLOAT_EQ(drt.at("aldrt").at("purity").get<float>(), 1.4f);
  EXPECT_EQ(Working()->Document().Drt()->Params().Method(), alcedo::DrtMethod::Aldrt);

  ASSERT_TRUE(history_.Undo(handle, &error)) << error;
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), before_bytes);
}

// The history rows of a 0.3.8 document have `odt` values with the object `open_drt` (the output
// transform of that version). Their values apply through the same parse, so each position of Undo
// and Redo has the document bytes that the row recorded.
TEST_F(EditorSessionHistoryPortTest, UndoAndRedoAcrossStoredOdtHistoryRowsKeepTheDocumentBytes) {
  lease_ = alcedo::test::MakeInMemoryEditorLease(42, StoredOpenDrtDocument());
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;

  auto umbra                               = alcedo::test::StoredOpenDrtParamsJson();
  umbra["open_drt"]["look_preset"]         = "umbra";
  umbra["peak_luminance"]                  = 600.0;
  auto aces                                = umbra;
  aces["method"]                           = "aces_2_0";
  const std::vector<nlohmann::json> values = {umbra, aces};

  std::vector<std::string> bytes = {alcedo::CanonicalPipelineDocumentJson(Working()->Document())};
  for (const auto& value : values) {
    ASSERT_TRUE(
        CommitSettledDrt(history_, handle, "odt", nlohmann::json{{"odt", value}}.dump(), &error))
        << error;
    // The document has the bytes of the 0.3.8 output transform of the row.
    EXPECT_EQ(WorkingDrtJson(Working()).dump(), value.dump());
    bytes.push_back(alcedo::CanonicalPipelineDocumentJson(Working()->Document()));
  }
  EXPECT_EQ(Working()->Document().Drt()->Params().Method(), alcedo::DrtMethod::Aces20);
  // A panel write after them removes the object.
  ASSERT_TRUE(CommitSettledDrt(history_, handle, "odt",
                               R"({"odt":{"method":"aldrt","encoding_space":"rec2020",)"
                               R"("encoding_eotf":"st2084","peak_luminance":600.0}})",
                               &error))
      << error;
  bytes.push_back(alcedo::CanonicalPipelineDocumentJson(Working()->Document()));

  for (std::size_t position = bytes.size() - 1; position > 0; --position) {
    ASSERT_TRUE(history_.Undo(handle, &error)) << error;
    EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), bytes[position - 1])
        << "undo to position " << position - 1;
  }
  for (std::size_t position = 1; position < bytes.size(); ++position) {
    ASSERT_TRUE(history_.Redo(handle, &error)) << error;
    EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(Working()->Document()), bytes[position])
        << "redo to position " << position;
  }
}

TEST_F(EditorSessionHistoryPortTest,
       HistoryProjectionMarksOnlyWorkingHeadCurrentAndIncludesRedoSuffix) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_TRUE(CommitSettled(history_, handle, "exposure", R"({"exposure":0.35})", &error)) << error;
  ASSERT_TRUE(CommitSettled(history_, handle, "contrast", R"({"contrast":12.0})", &error)) << error;
  ASSERT_TRUE(CommitSettled(history_, handle, "saturation", R"({"saturation":8.0})", &error)) << error;
  // Move back one hop: head = contrast, saturation enters the redo suffix.
  ASSERT_TRUE(history_.Undo(handle, &error)) << error;

  alcedo::EditorHistorySnapshot snapshot;
  ASSERT_TRUE(history_.ReadHistorySnapshot(handle, &snapshot, &error)) << error;
  EXPECT_TRUE(snapshot.can_undo);
  EXPECT_TRUE(snapshot.can_redo);
  std::size_t current_count = 0;
  std::size_t future_count  = 0;
  std::size_t applied_count = 0;
  alcedo::commit_hash_t current_hash;
  for (const auto& row : snapshot.commits) {
    switch (row.position) {
      case alcedo::EditorHistoryTimelinePosition::Current:
        ++current_count;
        current_hash = row.commit_hash;
        break;
      case alcedo::EditorHistoryTimelinePosition::Future:
        ++future_count;
        break;
      case alcedo::EditorHistoryTimelinePosition::Applied:
        ++applied_count;
        break;
    }
  }
  EXPECT_EQ(current_count, 1u);
  EXPECT_EQ(future_count, 1u);
  EXPECT_EQ(applied_count, 1u);
  // The single Current row is the actual working head (contrast), not the root.
  ASSERT_TRUE(Head().has_value());
  EXPECT_EQ(current_hash, *Head());
}

TEST_F(EditorSessionHistoryPortTest,
       MoveHeadToAncestorThenRedoDescendantPublishesFinalDocumentValues) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_TRUE(CommitSettled(history_, handle, "exposure", R"({"exposure":0.35})", &error)) << error;
  ASSERT_TRUE(CommitSettled(history_, handle, "contrast", R"({"contrast":12.0})", &error)) << error;
  ASSERT_TRUE(CommitSettled(history_, handle, "saturation", R"({"saturation":8.0})", &error)) << error;
  // Walk the first-parent chain (root -> head) to find the ancestor and head hashes.
  const auto chain = Graph()->FirstParentChain(Head());
  ASSERT_FALSE(chain.empty());
  const auto exposure_id     = Graph()->GetCommit(chain.front()).GetCommitHash();
  const auto saturation_id   = Graph()->GetCommit(chain.back()).GetCommitHash();

  auto count_positions = [](const alcedo::EditorHistorySnapshot& s) {
    struct Counts {
      std::size_t current = 0, future = 0, applied = 0;
    } counts;
    for (const auto& row : s.commits) {
      switch (row.position) {
        case alcedo::EditorHistoryTimelinePosition::Current: ++counts.current; break;
        case alcedo::EditorHistoryTimelinePosition::Future: ++counts.future; break;
        case alcedo::EditorHistoryTimelinePosition::Applied: ++counts.applied; break;
      }
    }
    return counts;
  };

  // Backward multi-step: head -> exposure in one operation. The redo suffix
  // keeps contrast + saturation as Future rows.
  ASSERT_TRUE(history_.MoveHeadToCommit(handle, exposure_id, &error)) << error;
  EXPECT_EQ(Head().value(), exposure_id);
  alcedo::EditorHistorySnapshot backward_projection;
  ASSERT_TRUE(history_.ReadHistorySnapshot(handle, &backward_projection, &error)) << error;
  const auto backward_counts = count_positions(backward_projection);
  EXPECT_EQ(backward_counts.current, 1u);
  EXPECT_EQ(backward_counts.future, 2u);
  EXPECT_EQ(backward_counts.applied, 0u);
  const auto backward_exposure = DocumentExposureEv(Working()->Document());
  ASSERT_TRUE(backward_exposure.has_value());
  EXPECT_NEAR(*backward_exposure, 0.35, 1e-6);

  // Forward multi-step: head -> saturation in one operation, consuming the suffix.
  ASSERT_TRUE(history_.MoveHeadToCommit(handle, saturation_id, &error)) << error;
  EXPECT_EQ(Head().value(), saturation_id);
  alcedo::EditorHistorySnapshot forward_projection;
  ASSERT_TRUE(history_.ReadHistorySnapshot(handle, &forward_projection, &error)) << error;
  const auto forward_counts = count_positions(forward_projection);
  EXPECT_EQ(forward_counts.current, 1u);
  EXPECT_EQ(forward_counts.future, 0u);
  EXPECT_EQ(forward_counts.applied, 2u);
  const auto forward_saturation =
      DocumentFieldNumber(Working()->Document(), "saturation", "saturation");
  const auto forward_contrast = DocumentFieldNumber(Working()->Document(), "contrast", "contrast");
  ASSERT_TRUE(forward_saturation.has_value());
  ASSERT_TRUE(forward_contrast.has_value());
  EXPECT_NEAR(*forward_saturation, 4.0, 1e-6);  // Model clamps its multiplier to 4.
  EXPECT_NEAR(*forward_contrast, 12.0, 1e-6);
}

TEST(EditorHistoryCommitPresentationTest, FormatsNumericBooleanPathEnumAndCompoundAdjustments) {
  // Numeric slider.
  auto exposure = PresentEditorHistoryCommit("exposure", R"({"exposure":0.0})", R"({"exposure":0.35})",
                                             true, true);
  EXPECT_EQ(exposure.display_name.toStdString(), "Exposure");
  EXPECT_EQ(exposure.before_text.toStdString(), "0");
  EXPECT_EQ(exposure.after_text.toStdString(), "+0.35");

  // Boolean toggle (RAW highlights reconstruct).
  auto raw =
      PresentEditorHistoryCommit("raw_decode", R"({"raw":{"highlights_reconstruct":false}})",
                                 R"({"raw":{"highlights_reconstruct":true}})", true, true);
  // Path (LUT file).
  auto lut = PresentEditorHistoryCommit("lut", R"({"ocio_lmt":"C:/looks/old.cube"})",
                                        R"({"ocio_lmt":"C:/looks/teal.cube"})", true, true);
  EXPECT_EQ(lut.display_name.toStdString(), "LUT");
  EXPECT_EQ(lut.before_text.toStdString(), "old.cube");
  EXPECT_EQ(lut.after_text.toStdString(), "teal.cube");

  // Enum (ODT output target).
  auto odt = PresentEditorHistoryCommit(
      "odt", R"({"odt":{"encoding_space":"REC709","encoding_eotf":"GAMMA_2_2","peak_luminance":1000}})",
      R"({"odt":{"encoding_space":"DISPLAY_P3","encoding_eotf":"GAMMA_2_4","peak_luminance":1000}})",
      true, true);
  EXPECT_EQ(odt.display_name.toStdString(), "ODT");
  EXPECT_EQ(odt.before_text.toStdString(), "Rec.709 / Gamma 2.2");
  EXPECT_EQ(odt.after_text.toStdString(), "Display P3 / Gamma 2.4");

  // Film print: the selection of the method, then a slider of the method.
  const auto film_print_method = PresentEditorHistoryCommit(
      "odt", R"({"odt":{"method":"open_drt","encoding_space":"rec709","encoding_eotf":"gamma_2_2"}})",
      R"({"odt":{"method":"film_print","encoding_space":"rec709","encoding_eotf":"gamma_2_2","film_print":{"halation":1.0}}})",
      true, true);
  EXPECT_EQ(film_print_method.after_text.toStdString(), "Film Print");
  const auto film_print_slider = PresentEditorHistoryCommit(
      "odt", R"({"odt":{"method":"film_print","film_print":{"negative":"kodak_5207","halation":1.0}}})",
      R"({"odt":{"method":"film_print","film_print":{"negative":"kodak_5207","halation":2.5}}})", true,
      true);
  EXPECT_EQ(film_print_slider.before_text.toStdString(), "1");
  EXPECT_EQ(film_print_slider.after_text.toStdString(), "2.5");

  // Compound (crop/rotate angle). A crop commit stores the geometry model JSON; the before value
  // is a geometry written before the aspect fields existed.
  auto crop = PresentEditorHistoryCommit(
      "crop_rotate",
      R"({"crop_rect":[0.0,0.0,1.0,1.0],"expand_to_fit":true,"rotation_degrees":0.0})",
      R"({"aspect_preset":"free","aspect_ratio":[1.0,1.0],"crop_rect":[0.0,0.0,1.0,1.0],"rotation_degrees":12.0})",
      true, true);
  EXPECT_EQ(crop.display_name.toStdString(), "Crop / Rotate");
  EXPECT_EQ(crop.after_text.toStdString(), "+12\u00b0");
}

// Titles and icons were recorded from the operator-type lookup at 5708f139, before the history
// row presentation moved to the field-key table. Aliases must keep the title of their field.
TEST(EditorHistoryCommitPresentationTest, HistoryRowTitlesAndIconsAreUnchangedForEveryFieldKey) {
  struct RecordedRow {
    const char* field_key;
    const char* title;
    const char* icon;
  };
  constexpr RecordedRow kRecordedRows[] = {
      {"exposure", "Exposure", ":/history_icons/sun-medium.svg"},
      {"contrast", "Contrast", ":/history_icons/contrast.svg"},
      {"white", "Whites", ":/history_icons/sun.svg"},
      {"whites", "Whites", ":/history_icons/sun.svg"},
      {"black", "Blacks", ":/history_icons/moon.svg"},
      {"blacks", "Blacks", ":/history_icons/moon.svg"},
      {"shadows", "Shadows", ":/history_icons/square-split-horizontal.svg"},
      {"highlights", "Highlights", ":/history_icons/sparkles.svg"},
      {"curve", "Curve", ":/history_icons/chart-spline.svg"},
      {"saturation", "Saturation", ":/history_icons/droplets.svg"},
      {"vibrance", "Vibrance", ":/history_icons/sparkles.svg"},
      {"grade_white_balance", "Grade White Balance", ":/history_icons/pipette.svg"},
      {"hls", "HSL", ":/history_icons/swatch-book.svg"},
      {"HLS", "HSL", ":/history_icons/swatch-book.svg"},
      {"color_wheel", "Color Wheel", ":/history_icons/palette.svg"},
      {"lut", "LUT", ":/history_icons/file-sliders.svg"},
      {"ocio_lmt", "LUT", ":/history_icons/file-sliders.svg"},
      {"clarity", "Clarity", ":/history_icons/focus.svg"},
      {"sharpen", "Sharpen", ":/history_icons/scan-line.svg"},
      {"clarity_edge_protection", "Clarity Edge Protection", ":/history_icons/focus.svg"},
      {"sharpen_radius", "Sharpen Radius", ":/history_icons/scan-line.svg"},
      {"grade_clarity", "Clarity", ":/history_icons/focus.svg"},
      {"grade_clarity_scale", "Clarity Scale", ":/history_icons/focus.svg"},
      {"grade_sharpen", "Sharpen", ":/history_icons/scan-line.svg"},
      {"grade_sharpen_edge_masking", "Sharpen Edge Masking", ":/history_icons/scan-line.svg"},
      {"odt", "ODT", ":/history_icons/monitor.svg"},
      {"film_grain", "Grain", ":/history_icons/scan-line.svg"},
      {"halation", "Halation", ":/history_icons/sun.svg"},
      {"crop_rotate", "Crop / Rotate", ":/history_icons/crop.svg"},
      {"raw_decode", "RAW Decode", ":/history_icons/scan-search.svg"},
      {"lens_calib", "Lens Profile", ":/history_icons/aperture.svg"},
      {"color_temp", "Color Temp", ":/history_icons/thermometer.svg"},
      {"not_a_field", "Edit", ":/history_icons/sliders-horizontal.svg"},
  };
  for (const auto& row : kRecordedRows) {
    const auto presentation = PresentEditorHistoryCommit(row.field_key, "{}", "{}", true, true);
    EXPECT_EQ(presentation.display_name.toStdString(), row.title) << row.field_key;
    EXPECT_EQ(presentation.icon_key.toStdString(), row.icon) << row.field_key;
  }
}

TEST(EditorHistoryCommitPresentationTest, TypedGraphOperationsUseSavedNamesAndKeepAdjustmentRows) {
  using alcedo::EditorHistoryCommit;
  using alcedo::PipelineEditOperationKind;
  using alcedo::PresentationKeyForOperation;

  EditorHistoryCommit add;
  add.presentation_key  = PresentationKeyForOperation(PipelineEditOperationKind::AddColorGrade);
  add.node_display_name = "Color Grade 2";
  add.after_value_json  = R"({"display_name":"Color Grade 2"})";
  const auto add_pres   = PresentEditorHistoryCommit(add);
  EXPECT_EQ(add_pres.display_name.toStdString(), "Add Color Grade");
  EXPECT_EQ(add_pres.after_text.toStdString(), "Color Grade 2");
  EXPECT_EQ(add_pres.delta_text.toStdString(), "Color Grade 2");

  EditorHistoryCommit rename;
  rename.presentation_key  = PresentationKeyForOperation(PipelineEditOperationKind::RenameColorGrade);
  rename.node_display_name = "Sky";
  rename.before_value_json = R"("Color Grade 1")";
  rename.after_value_json  = R"("Sky")";
  const auto rename_pres   = PresentEditorHistoryCommit(rename);
  EXPECT_EQ(rename_pres.display_name.toStdString(), "Rename Color Grade");
  EXPECT_EQ(rename_pres.before_text.toStdString(), "Color Grade 1");
  EXPECT_EQ(rename_pres.after_text.toStdString(), "Sky");
  EXPECT_EQ(rename_pres.delta_text.toStdString(), "Color Grade 1 \u2192 Sky");

  EditorHistoryCommit remove;
  remove.presentation_key  = PresentationKeyForOperation(PipelineEditOperationKind::RemoveColorGrade);
  remove.node_display_name = "Color Grade 2";
  remove.after_value_json  = R"({"display_name":"Color Grade 2"})";
  const auto remove_pres   = PresentEditorHistoryCommit(remove);
  EXPECT_EQ(remove_pres.display_name.toStdString(), "Delete Color Grade");
  EXPECT_EQ(remove_pres.delta_text.toStdString(), "Color Grade 2");

  EditorHistoryCommit hide;
  hide.presentation_key  = PresentationKeyForOperation(PipelineEditOperationKind::SetNodeEnabled);
  hide.node_display_name = "Sky";
  hide.before_value_json = "true";
  hide.after_value_json  = "false";
  const auto hide_pres   = PresentEditorHistoryCommit(hide);
  EXPECT_EQ(hide_pres.display_name.toStdString(), "Hide Color Grade");
  EXPECT_EQ(hide_pres.delta_text.toStdString(), "Sky");

  EditorHistoryCommit show = hide;
  show.before_value_json = "false";
  show.after_value_json  = "true";
  EXPECT_EQ(PresentEditorHistoryCommit(show).display_name.toStdString(), "Show Color Grade");

  EditorHistoryCommit exposure;
  exposure.field_key         = "exposure";
  exposure.presentation_key  = PresentationKeyForOperation(PipelineEditOperationKind::SetParameter);
  exposure.before_value_json = R"({"exposure":0.0})";
  exposure.after_value_json  = R"({"exposure":0.35})";
  exposure.before_enabled    = true;
  exposure.after_enabled     = true;
  const auto exposure_pres   = PresentEditorHistoryCommit(exposure);
  EXPECT_EQ(exposure_pres.display_name.toStdString(), "Exposure");
  EXPECT_EQ(exposure_pres.after_text.toStdString(), "+0.35");
}

// ---------------------------------------------------------------------------
// History without same-session document targets must be rejected before WAL publication.
// Typed merge and cross-session replay are outside the document parameter edit boundary.
// ---------------------------------------------------------------------------

TEST_F(EditorSessionHistoryPortTest, UnmappedHeadMovePreservesHeadDocumentProjectionAndJournal) {
  std::string error;
  alcedo::commit_hash_t c1{};
  {
    const auto first_handle = history_.Acquire(42, &error);
    ASSERT_TRUE(first_handle.valid) << error;

    // Commit one settled exposure edit so the working head and panel projection
    // are well-defined before the failing move.
    ASSERT_TRUE(CommitSettled(history_, first_handle, "exposure", R"({"exposure":0.5})", &error))
        << error;
    c1 = *Head();
    ASSERT_TRUE(Graph()->FindCommit(c1) != nullptr);
    lease_.graph_    = *Graph();
    lease_.document_ = std::make_shared<alcedo::PipelineDocument>(
        alcedo::ClonePipelineDocument(Working()->Document()));
    history_.Release(first_handle);
    std::error_code ec;
    std::filesystem::remove(journal_path_, ec);
  }

  // Insert a typed batch commit whose target does not map to any
  // document adjustment instance.
  alcedo::PipelineEditBatch bad_batch;
  alcedo::SetParameterChange bad_change;
  bad_change.target.owner_kind             = alcedo::PipelineParameterOwnerKind::ColorGrade;
  bad_change.target.node_id                = alcedo::NodeId{"grade.primary"};
  bad_change.target.adjustment_instance_id = alcedo::AdjustmentInstanceId{"grade.primary.bogus"};
  bad_change.target.field_key              = "bogus_field";
  bad_change.before_value                  = nlohmann::json{{"bogus_param", 0.0}};
  bad_change.after_value                   = nlohmann::json{{"bogus_param", 1.0}};
  bad_change.before_enabled                = true;
  bad_change.after_enabled                 = true;
  bad_batch.operation_kind                 = alcedo::PipelineEditOperationKind::SetParameter;
  bad_batch.presentation_key               = "history.operation.set_parameter";
  bad_batch.changes.push_back(std::move(bad_change));
  auto bad_commit =
      alcedo::EditCommit::MakePipelineEdit(lease_.graph_.GetRootId(), c1, std::move(bad_batch));
  const auto bad_head = bad_commit.GetCommitHash();
  ASSERT_TRUE(lease_.graph_.InsertCommit(std::move(bad_commit)));
  lease_.graph_.MoveWorkingHead(lease_.graph_.GetActiveVersionId(), bad_head);

  // Reopen on the history whose head is the unmapped commit.
  const auto handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;
  ASSERT_EQ(Head(), bad_head);
  const auto     before_document = Working()->Document().ToJson();
  const auto     before_head     = Head();
  const auto before_panel    = PanelScalarValue(history_, handle, "exposure");
  MiniGitJournal before_journal(journal_path_);
  ASSERT_TRUE(before_journal.Load(&error)) << error;
  const auto records = before_journal.records().size();
  EXPECT_FALSE(history_.MoveHeadToCommit(handle, c1, &error));
  EXPECT_NE(error.find("SetParameter"), std::string::npos);
  EXPECT_EQ(Head(), before_head);
  EXPECT_EQ(Working()->Document().ToJson(), before_document);
  EXPECT_EQ(PanelScalarValue(history_, handle, "exposure"), before_panel);
  MiniGitJournal after_journal(journal_path_);
  ASSERT_TRUE(after_journal.Load(&error)) << error;
  EXPECT_EQ(after_journal.records().size(), records);
}

TEST_F(EditorSessionHistoryPortTest, FirstParentChainNavigationPreservesStateAcrossMultipleCommits) {
  std::string error;
  const auto  handle = history_.Acquire(42, &error);
  ASSERT_TRUE(handle.valid) << error;

  // Commit C1 (exposure = 0.5)
  ASSERT_TRUE(CommitSettled(history_, handle, "exposure", R"({"exposure":0.5})", &error))
      << error;
  const auto c1 = *Head();

  // Commit C2 (exposure = 0.9)
  ASSERT_TRUE(CommitSettled(history_, handle, "exposure", R"({"exposure":0.9})", &error))
      << error;
  const auto c2 = *Head();
  EXPECT_NE(c1, c2);

  // Navigate back to C1
  ASSERT_TRUE(history_.MoveHeadToCommit(handle, c1, &error)) << error;
  EXPECT_EQ(Head(), c1);

  const auto c1_exposure = DocumentExposureEv(Working()->Document());
  ASSERT_TRUE(c1_exposure.has_value());
  EXPECT_NEAR(*c1_exposure, 0.5, 1e-6);

  // Navigate forward to C2
  ASSERT_TRUE(history_.MoveHeadToCommit(handle, c2, &error)) << error;
  EXPECT_EQ(Head(), c2);

  const auto c2_exposure = DocumentExposureEv(Working()->Document());
  ASSERT_TRUE(c2_exposure.has_value());
  EXPECT_NEAR(*c2_exposure, 0.9, 1e-6);
}

TEST(EditorSessionHistoryPortPersistTest,
     CheckoutDefaultAfterPastePersistsWithoutLiveIdentityError) {
  alcedo::TimeProvider::Refresh();

  const auto stamp =
      std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count());
  const auto db_path =
      std::filesystem::temp_directory_path() / ("paste_checkout_default_" + stamp + ".db");
  const auto meta_path =
      std::filesystem::temp_directory_path() / ("paste_checkout_default_" + stamp + ".json");
  const auto journal_path =
      std::filesystem::temp_directory_path() / ("paste_checkout_default_" + stamp + ".wal");
  std::error_code ec;
  std::filesystem::remove(db_path, ec);
  std::filesystem::remove(meta_path, ec);
  std::filesystem::remove(journal_path, ec);

  constexpr sl_element_id_t element_id = 821;
  alcedo::ProjectService project(db_path, meta_path, alcedo::ProjectOpenMode::kCreateNew);
  auto pipeline_service =
      std::make_shared<alcedo::PipelineMgmtService>(project.GetStorage());

  pipeline_service->InitializeImageRoot(element_id, alcedo::CreateDefaultPipelineDocument(),
                                        nullptr);

  auto pipeline = std::make_shared<EditorSessionPipelinePort>();
  pipeline->SetServices(
      EditorSessionPipelineMappers{[pipeline_service]() { return pipeline_service; }, {}});

  EditorSessionHistoryPort history;
  history.SetServices(
      EditorSessionHistoryPort::Services{[journal_path](sl_element_id_t) { return journal_path; }});
  history.SetPipelinePort(pipeline);

  std::string error;
  const auto handle = history.Acquire(element_id, &error);
  ASSERT_TRUE(handle.valid) << error;
  const auto opened_graph = EditorHistoryGraph(history, element_id);
  ASSERT_NE(opened_graph, nullptr);
  const auto default_version_id = opened_graph->GetActiveVersionId();
  EXPECT_EQ(opened_graph->GetVersionRef(default_version_id).display_name, "Default");

  const auto baseline_exposure =
      DocumentExposureEv(EditorWorkingPreview(*pipeline, element_id)->Document());
  ASSERT_TRUE(baseline_exposure.has_value());

  const auto package = MakeExposureTransferPackage(0.85);
  alcedo::AdjustmentPasteResult paste_result;
  ASSERT_TRUE(history.PasteLiveRootRelativeVersion(handle, package, "Pasted Adjustments",
                                                   &paste_result, &error))
      << error;
  ASSERT_TRUE(paste_result.pasted);

  auto capture = history.CaptureSaveCheckpoint(handle, &error);
  ASSERT_TRUE(static_cast<bool>(capture)) << error;
  {
    auto db_guard = StorageTestAccess::GetDatabase(*project.GetStorage()).GetConnectionGuard();
    auto db_lock  = db_guard.Lock();
    alcedo::CommitGraphStore graph_service(db_guard.conn_);
    graph_service.Materialize(capture->materialization);
  }
  ASSERT_TRUE(history.DiscardMaterializedJournalThrough(handle, *capture->last_journal_sequence,
                                                        &error))
      << error;
  ASSERT_TRUE(history.SyncMaterializedStateAfterCheckpoint(handle, &error)) << error;

  const auto pasted_graph = EditorHistoryGraph(history, element_id);
  ASSERT_NE(pasted_graph, nullptr);
  EXPECT_NE(pasted_graph->GetActiveVersionId(), default_version_id);
  EXPECT_EQ(pasted_graph->GetActiveVersionRef().display_name, "Pasted Adjustments");
  ASSERT_TRUE(EditorWorkingHead(history, element_id).has_value());

  const auto pasted_ev =
      DocumentExposureEv(EditorWorkingPreview(*pipeline, element_id)->Document());
  ASSERT_TRUE(pasted_ev.has_value());
  EXPECT_NEAR(*pasted_ev, 0.85, 1e-5);

  // Regression: checkout Default after Paste must persist without
  // "live history identity changed before editor history persistence".
  ASSERT_TRUE(history.CheckoutVersion(handle, default_version_id, &error)) << error;
  EXPECT_EQ(EditorHistoryGraph(history, element_id)->GetActiveVersionId(), default_version_id);
  EXPECT_FALSE(EditorWorkingHead(history, element_id).has_value());

  EXPECT_EQ(DocumentExposureEv(EditorWorkingPreview(*pipeline, element_id)->Document()),
            baseline_exposure);

  // The checkout persists the checkpoint of the checked-out head's document.
  const auto checkpoint = StoredCheckpoint(project, element_id);
  ASSERT_TRUE(checkpoint.has_value());
  EXPECT_FALSE(checkpoint->head_commit_hash.has_value());
  EXPECT_EQ(alcedo::CanonicalPipelineDocumentJson(checkpoint->document),
            alcedo::CanonicalPipelineDocumentJson(
                EditorWorkingPreview(*pipeline, element_id)->Document()));

  history.Release(handle);

  std::filesystem::remove(db_path, ec);
  std::filesystem::remove(meta_path, ec);
  std::filesystem::remove(journal_path, ec);
}

TEST(EditorSessionHistoryPortProjectTest,
     PasteCrashRecoveryReplaysWalOntoLogicalHead) {
  const auto stamp =
      std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count());
  const auto db_path =
      std::filesystem::temp_directory_path() / ("paste_wal_recovery_" + stamp + ".db");
  const auto meta_path =
      std::filesystem::temp_directory_path() / ("paste_wal_recovery_" + stamp + ".json");
  const auto journal_path =
      std::filesystem::temp_directory_path() / ("paste_wal_recovery_" + stamp + ".wal");
  std::error_code ec;
  std::filesystem::remove(db_path, ec);
  std::filesystem::remove(meta_path, ec);
  std::filesystem::remove(journal_path, ec);

  constexpr sl_element_id_t element_id = 822;
  alcedo::version_ref_id_t pasted_version{};
  alcedo::commit_hash_t pasted_head{};
  alcedo::transaction_chain_hash_t pasted_chain{};

  {
    alcedo::ProjectService project(db_path, meta_path, alcedo::ProjectOpenMode::kCreateNew);
    auto pipeline_service =
        std::make_shared<alcedo::PipelineMgmtService>(project.GetStorage());
    pipeline_service->InitializeImageRoot(element_id, alcedo::CreateDefaultPipelineDocument(),
                                          nullptr);
    auto pipeline = std::make_shared<EditorSessionPipelinePort>();
    pipeline->SetServices(
        EditorSessionPipelineMappers{[pipeline_service]() { return pipeline_service; }, {}});

    EditorSessionHistoryPort history;
    history.SetServices(EditorSessionHistoryPort::Services{
        [journal_path](sl_element_id_t) { return journal_path; }});
    history.SetPipelinePort(pipeline);

    std::string error;
    const auto handle = history.Acquire(element_id, &error);
    ASSERT_TRUE(handle.valid) << error;

    alcedo::AdjustmentPasteResult paste_result;
    ASSERT_TRUE(history.PasteLiveRootRelativeVersion(
        handle, MakeExposureTransferPackage(1.15), "Pasted WAL", &paste_result, &error))
        << error;
    ASSERT_TRUE(paste_result.pasted);
    pasted_version = paste_result.new_version_id;
    pasted_head = paste_result.new_head;
    pasted_chain   = EditorWorkingChain(history, element_id);
    // Crash after WAL append + empty Version persist, before the save materializes the
    // journal (which would otherwise advance the materialized head while the WAL still
    // describes the paste edit prefix).
    history.Release(handle);
    project.SaveProject(meta_path);
  }

  {
    alcedo::ProjectService project(db_path, meta_path, alcedo::ProjectOpenMode::kLoadExisting);
    auto pipeline_service = std::make_shared<alcedo::PipelineMgmtService>(project.GetStorage());
    auto pipeline = std::make_shared<EditorSessionPipelinePort>();
    pipeline->SetServices(
        EditorSessionPipelineMappers{[pipeline_service]() { return pipeline_service; }, {}});

    EditorSessionHistoryPort history;
    history.SetServices(EditorSessionHistoryPort::Services{
        [journal_path](sl_element_id_t) { return journal_path; }});
    history.SetPipelinePort(pipeline);

    std::string error;
    const auto handle = history.Acquire(element_id, &error);
    ASSERT_TRUE(handle.valid) << error;

    const auto recovered_graph = EditorHistoryGraph(history, element_id);
    ASSERT_NE(recovered_graph, nullptr);
    EXPECT_EQ(recovered_graph->GetActiveVersionId(), pasted_version);
    EXPECT_EQ(EditorWorkingHead(history, element_id), pasted_head);
    EXPECT_EQ(EditorWorkingChain(history, element_id), pasted_chain);

    const auto recovered_exposure =
        DocumentExposureEv(EditorWorkingPreview(*pipeline, element_id)->Document());
    ASSERT_TRUE(recovered_exposure.has_value());
    EXPECT_NEAR(*recovered_exposure, 1.15, 1e-5);

    history.Release(handle);
  }

  std::filesystem::remove(db_path, ec);
  std::filesystem::remove(meta_path, ec);
  std::filesystem::remove(journal_path, ec);
}

TEST(EditorSessionHistoryPortProjectTest,
     LoadAttachesCompatibleWalThenComparesCheckpoint) {
  const auto stamp =
      std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count());
  const auto db_path =
      std::filesystem::temp_directory_path() / ("wal_checkpoint_compare_" + stamp + ".db");
  const auto meta_path =
      std::filesystem::temp_directory_path() / ("wal_checkpoint_compare_" + stamp + ".json");
  const auto journal_path =
      std::filesystem::temp_directory_path() / ("wal_checkpoint_compare_" + stamp + ".wal");
  std::error_code ec;
  std::filesystem::remove(db_path, ec);
  std::filesystem::remove(meta_path, ec);
  std::filesystem::remove(journal_path, ec);

  constexpr sl_element_id_t element_id = 823;

  {
    alcedo::ProjectService project(db_path, meta_path, alcedo::ProjectOpenMode::kCreateNew);
    auto pipeline_service =
        std::make_shared<alcedo::PipelineMgmtService>(project.GetStorage());
    pipeline_service->InitializeImageRoot(element_id, alcedo::CreateDefaultPipelineDocument(),
                                          nullptr);
    auto pipeline = std::make_shared<EditorSessionPipelinePort>();
    pipeline->SetServices(
        EditorSessionPipelineMappers{[pipeline_service]() { return pipeline_service; }, {}});

    EditorSessionHistoryPort history;
    history.SetServices(EditorSessionHistoryPort::Services{
        [journal_path](sl_element_id_t) { return journal_path; }});
    history.SetPipelinePort(pipeline);

    std::string error;
    const auto handle = history.Acquire(element_id, &error);
    ASSERT_TRUE(handle.valid) << error;

    alcedo::AdjustmentPasteResult paste_result;
    ASSERT_TRUE(history.PasteLiveRootRelativeVersion(
        handle, MakeExposureTransferPackage(1.45), "WAL Checkpoint Compare", &paste_result, &error))
        << error;
    ASSERT_TRUE(paste_result.pasted);
    // Crash with dirty WAL: checkpoint still describes the pre-paste head.
    history.Release(handle);
    project.SaveProject(meta_path);
  }

  {
    alcedo::ProjectService project(db_path, meta_path, alcedo::ProjectOpenMode::kLoadExisting);
    auto pipeline_service = std::make_shared<alcedo::PipelineMgmtService>(project.GetStorage());
    auto pipeline = std::make_shared<EditorSessionPipelinePort>();
    pipeline->SetServices(
        EditorSessionPipelineMappers{[pipeline_service]() { return pipeline_service; }, {}});

    EditorSessionHistoryPort history;
    history.SetServices(EditorSessionHistoryPort::Services{
        [journal_path](sl_element_id_t) { return journal_path; }});
    history.SetPipelinePort(pipeline);

    std::string error;
    const auto handle = history.Acquire(element_id, &error);
    ASSERT_TRUE(handle.valid) << error;

    // EnsureWorkingState attaches the WAL then rebuilds the live document when the
    // checkpoint identity no longer matches the logical head.
    const auto recovered_exposure =
        DocumentExposureEv(EditorWorkingPreview(*pipeline, element_id)->Document());
    ASSERT_TRUE(recovered_exposure.has_value());
    EXPECT_NEAR(*recovered_exposure, 1.45, 1e-5);

    history.Release(handle);
  }

  std::filesystem::remove(db_path, ec);
  std::filesystem::remove(meta_path, ec);
  std::filesystem::remove(journal_path, ec);
}

/// Incompatible WAL must fail closed: EnsureWorkingState / Acquire reject load
/// rather than silently discarding records or applying a broken prefix.
TEST(EditorSessionHistoryPortProjectTest, LoadRejectsOrQuarantinesIncompatibleWal) {
  const auto stamp =
      std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count());
  const auto db_path =
      std::filesystem::temp_directory_path() / ("wal_incompatible_" + stamp + ".db");
  const auto meta_path =
      std::filesystem::temp_directory_path() / ("wal_incompatible_" + stamp + ".json");
  const auto journal_path =
      std::filesystem::temp_directory_path() / ("wal_incompatible_" + stamp + ".wal");
  std::error_code ec;
  std::filesystem::remove(db_path, ec);
  std::filesystem::remove(meta_path, ec);
  std::filesystem::remove(journal_path, ec);

  constexpr sl_element_id_t element_id = 824;

  {
    alcedo::ProjectService project(db_path, meta_path, alcedo::ProjectOpenMode::kCreateNew);
    auto pipeline_service =
        std::make_shared<alcedo::PipelineMgmtService>(project.GetStorage());
    pipeline_service->InitializeImageRoot(element_id, alcedo::CreateDefaultPipelineDocument(),
                                          nullptr);
    project.SaveProject(meta_path);
  }

  // Inject a journal edit whose parent is unknown — cannot extend logical head.
  {
    alcedo::MiniGitJournal journal(journal_path);
    alcedo::PipelineEditBatch batch;
    alcedo::SetParameterChange change;
    change.target.owner_kind             = alcedo::PipelineParameterOwnerKind::ColorGrade;
    change.target.node_id                = alcedo::NodeId{"grade.primary"};
    change.target.adjustment_instance_id = alcedo::AdjustmentInstanceId{"grade.primary.exposure"};
    change.target.field_key              = "exposure";
    change.before_value                  = nlohmann::json{{"exposure_ev", 0.0}};
    change.after_value                   = nlohmann::json{{"exposure_ev", 9.9}};
    change.before_enabled                = false;
    change.after_enabled                 = true;
    batch.operation_kind                 = alcedo::PipelineEditOperationKind::SetParameter;
    batch.presentation_key               = "history.operation.set_parameter";
    batch.changes.push_back(std::move(change));
    const auto orphan_parent =
        alcedo::commit_hash_t{0xDEADBEEFDEADBEEFULL, 0xCAFEBABECAFEBABEULL};
    auto edit = alcedo::EditCommit::MakePipelineEdit(alcedo::root_id_t{}, orphan_parent, std::move(batch));
    alcedo::MiniGitJournalRecord record;
    record.kind                   = alcedo::MiniGitJournalRecordKind::kEditCommit;
    record.expected_source_head   = orphan_parent;
    record.edit_commit            = std::move(edit);
    record.target_head            = record.edit_commit->GetCommitHash();
    std::string journal_error;
    ASSERT_TRUE(journal.Append(record, &journal_error)) << journal_error;
  }

  {
    alcedo::ProjectService project(db_path, meta_path, alcedo::ProjectOpenMode::kLoadExisting);
    auto pipeline_service = std::make_shared<alcedo::PipelineMgmtService>(project.GetStorage());
    auto pipeline = std::make_shared<EditorSessionPipelinePort>();
    pipeline->SetServices(
        EditorSessionPipelineMappers{[pipeline_service]() { return pipeline_service; }, {}});

    EditorSessionHistoryPort history;
    history.SetServices(EditorSessionHistoryPort::Services{
        [journal_path](sl_element_id_t) { return journal_path; }});
    history.SetPipelinePort(pipeline);

    std::string error;
    const auto handle = history.Acquire(element_id, &error);
    EXPECT_FALSE(handle.valid)
        << "incompatible WAL must fail closed; Acquire should not succeed silently";
    EXPECT_FALSE(error.empty()) << "failure must surface an explicit recovery error";
    EXPECT_EQ(pipeline->CurrentPreview(element_id), nullptr);
    EXPECT_NO_THROW((void)pipeline_service->LoadHistorySnapshot(element_id))
        << "a failed open must return the editor lease";
  }

  std::filesystem::remove(db_path, ec);
  std::filesystem::remove(meta_path, ec);
  std::filesystem::remove(journal_path, ec);
}

TEST(EditorSessionHistoryPortPersistTest,
     LibraryPasteOfLutRestoresLutFieldInLiveDocumentOnEditorReopen) {
  alcedo::TimeProvider::Refresh();

  const auto stamp =
      std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count());
  const auto db_path =
      std::filesystem::temp_directory_path() / ("library_paste_lut_snapshot_" + stamp + ".db");
  const auto meta_path =
      std::filesystem::temp_directory_path() / ("library_paste_lut_snapshot_" + stamp + ".json");
  const auto journal_path =
      std::filesystem::temp_directory_path() / ("library_paste_lut_snapshot_" + stamp + ".wal");
  std::error_code ec;
  std::filesystem::remove(db_path, ec);
  std::filesystem::remove(meta_path, ec);
  std::filesystem::remove(journal_path, ec);

  constexpr sl_element_id_t element_id = 831;
  const std::string         lut_path   = "D:/luts/teal_orange.cube";

  alcedo::ProjectService project(db_path, meta_path, alcedo::ProjectOpenMode::kCreateNew);
  {
    alcedo::PipelineMgmtService pipeline_service(project.GetStorage());
    pipeline_service.InitializeImageRoot(element_id, alcedo::CreateDefaultPipelineDocument(),
                                         nullptr);
    std::string error;
    ASSERT_TRUE(
        LibraryPaste(pipeline_service, element_id, MakeLutTransferPackage(lut_path), &error))
        << error;
  }

  {
    // New service instance forces the editor lease to read persisted state
    // instead of the first service's cache.
    auto pipeline_service = std::make_shared<alcedo::PipelineMgmtService>(project.GetStorage());
    auto pipeline         = std::make_shared<EditorSessionPipelinePort>();
    pipeline->SetServices(
        EditorSessionPipelineMappers{[pipeline_service]() { return pipeline_service; }, {}});

    EditorSessionHistoryPort history;
    history.SetServices(EditorSessionHistoryPort::Services{
        [journal_path](sl_element_id_t) { return journal_path; }});
    history.SetPipelinePort(pipeline);

    std::string error;
    const auto  handle = history.Acquire(element_id, &error);
    ASSERT_TRUE(handle.valid) << error;

    EXPECT_EQ(pipeline_service->EditorPipelineHistoryRebuildCount(), 0u)
        << "the library Paste stored the checkpoint of the pasted head";
    EXPECT_EQ(DocumentLutPath(EditorWorkingPreview(*pipeline, element_id)->Document()), lut_path)
        << "editor reopen after library Paste must keep the pasted LUT path in the live "
           "document so LUTPanel can highlight the catalog row instead of None";

    history.Release(handle);
  }

  std::filesystem::remove(db_path, ec);
  std::filesystem::remove(meta_path, ec);
  std::filesystem::remove(journal_path, ec);
}

TEST(EditorSessionHistoryPortPersistTest,
     LibraryPasteWithoutStoredCheckpointStillRestoresLutFieldInLiveDocument) {
  alcedo::TimeProvider::Refresh();

  const auto stamp =
      std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count());
  const auto db_path =
      std::filesystem::temp_directory_path() / ("library_paste_lut_live_" + stamp + ".db");
  const auto meta_path =
      std::filesystem::temp_directory_path() / ("library_paste_lut_live_" + stamp + ".json");
  const auto journal_path =
      std::filesystem::temp_directory_path() / ("library_paste_lut_live_" + stamp + ".wal");
  std::error_code ec;
  std::filesystem::remove(db_path, ec);
  std::filesystem::remove(meta_path, ec);
  std::filesystem::remove(journal_path, ec);

  constexpr sl_element_id_t element_id = 832;
  const std::string         lut_path   = "D:/luts/film_print.cube";

  alcedo::ProjectService project(db_path, meta_path, alcedo::ProjectOpenMode::kCreateNew);
  {
    alcedo::PipelineMgmtService pipeline_service(project.GetStorage());
    pipeline_service.InitializeImageRoot(element_id, alcedo::CreateDefaultPipelineDocument(),
                                         nullptr);
    std::string error;
    ASSERT_TRUE(
        LibraryPaste(pipeline_service, element_id, MakeLutTransferPackage(lut_path), &error))
        << error;
  }
  // A history stored without a checkpoint (as older versions of the application wrote it); the
  // next open must replay the history.
  ClearStoredCheckpoint(project, element_id);

  {
    auto pipeline_service = std::make_shared<alcedo::PipelineMgmtService>(project.GetStorage());
    auto pipeline         = std::make_shared<EditorSessionPipelinePort>();
    pipeline->SetServices(
        EditorSessionPipelineMappers{[pipeline_service]() { return pipeline_service; }, {}});

    EditorSessionHistoryPort history;
    history.SetServices(EditorSessionHistoryPort::Services{
        [journal_path](sl_element_id_t) { return journal_path; }});
    history.SetPipelinePort(pipeline);

    std::string error;
    const auto  handle = history.Acquire(element_id, &error);
    ASSERT_TRUE(handle.valid) << error;

    EXPECT_EQ(pipeline_service->EditorPipelineHistoryRebuildCount(), 1u)
        << "a missing checkpoint must rebuild the document from the history";
    EXPECT_EQ(DocumentLutPath(EditorWorkingPreview(*pipeline, element_id)->Document()), lut_path)
        << "when the serialized checkpoint is missing, the rebuilt live document must "
           "still hold the LUT path so LUTPanel does not highlight None";

    history.Release(handle);
  }

  std::filesystem::remove(db_path, ec);
  std::filesystem::remove(meta_path, ec);
  std::filesystem::remove(journal_path, ec);
}

}  // namespace
}  // namespace alcedo::ui
