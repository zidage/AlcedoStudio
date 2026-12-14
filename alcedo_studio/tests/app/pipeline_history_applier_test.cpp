//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/pipeline_history_applier.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "app/editor_pipeline_command_service.hpp"
#include "app/pipeline_document_history.hpp"
#include "edit/geometry/types.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/film_format.hpp"
#include "edit/graph/film_print_model.hpp"
#include "edit/graph/graph_ids.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/history/commit_graph.hpp"
#include "edit/history/edit_commit.hpp"
#include "edit/history/mini_git_working_history.hpp"
#include "edit/history/pipeline_document_checkpoint.hpp"
#include "edit/history/pipeline_edit_batch.hpp"
#include "edit/mask/mask_model.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/curve_model.hpp"
#include "edit/operators/models/lmt_model.hpp"
#include "grade_owned_mask_support.hpp"
#include "json.hpp"
#include "support/editor_parameter_target_test.hpp"

namespace alcedo {
namespace {

void RoundTripOwner(PipelineDocument* document, const EditorParameterTarget& target,
                    const nlohmann::json& patch) {
  nlohmann::json before;
  std::string    error;
  ASSERT_TRUE(ReadEditorParameterJson(*document, target, &before, &error)) << error;
  ASSERT_TRUE(ApplyEditorParameterPatch(*document, target, patch, &error)) << error;
  nlohmann::json after;
  ASSERT_TRUE(ReadEditorParameterJson(*document, target, &after, &error)) << error;
  ASSERT_TRUE(ApplyEditorParameterPatch(*document, target, before, &error)) << error;
  const auto start = CanonicalPipelineDocumentJson(*document);
  const auto batch =
      MakeSetParameterBatch(target, before, after, true, true, std::string{target.node_id.Value()});
  ASSERT_TRUE(ApplyPipelineEditBatch(*document, batch, PipelineEditApplyDirection::Forward, &error))
      << error;
  ASSERT_TRUE(ApplyPipelineEditBatch(*document, batch, PipelineEditApplyDirection::Inverse, &error))
      << error;
  EXPECT_EQ(CanonicalPipelineDocumentJson(*document), start);
  ASSERT_TRUE(ApplyPipelineEditBatch(*document, batch, PipelineEditApplyDirection::Forward, &error))
      << error;
  ASSERT_TRUE(ApplyPipelineEditBatch(*document, batch, PipelineEditApplyDirection::Inverse, &error))
      << error;
  EXPECT_EQ(CanonicalPipelineDocumentJson(*document), start);
}

auto TwoFieldPaste(const PipelineDocument& document) -> PipelineEditBatch {
  const auto exposure = test::ColorGradeFieldTarget("exposure");
  const auto contrast = test::ColorGradeFieldTarget("contrast");
  nlohmann::json exposure_json;
  nlohmann::json contrast_json;
  std::string    error;
  EXPECT_TRUE(ReadEditorParameterJson(document, exposure, &exposure_json, &error)) << error;
  EXPECT_TRUE(ReadEditorParameterJson(document, contrast, &contrast_json, &error)) << error;
  SetParameterChange first;
  first.target         = ToPipelineParameterTarget(exposure);
  first.before_value   = exposure_json;
  first.after_value    = exposure_json;
  first.after_value["exposure_ev"] = 3.0;
  first.before_enabled = true;
  first.after_enabled  = true;
  SetParameterChange second;
  second.target         = ToPipelineParameterTarget(contrast);
  second.before_value   = contrast_json;
  second.after_value    = contrast_json;
  if (second.after_value.contains("contrast") && second.after_value.at("contrast").is_number()) {
    second.after_value["contrast"] = second.after_value.at("contrast").get<double>() + 0.25;
  } else {
    second.after_value["contrast"] = 0.25;
  }
  second.before_enabled = true;
  second.after_enabled  = true;
  return PipelineEditBatch::Make(PipelineEditOperationKind::Paste, {first, second},
                                 PresentationKeyForOperation(PipelineEditOperationKind::Paste));
}

auto BatchFromCommit(const EditCommit& commit) -> PipelineEditBatch {
  return PipelineEditBatch::FromJSON(commit.GetPayloadJSON());
}

}  // namespace

TEST(PipelineHistoryApplierTest, FirstChangeMismatchLeavesDocumentUnchanged) {
  auto        document = CreateDefaultPipelineDocument();
  const auto  start    = CanonicalPipelineDocumentJson(document);
  const auto  target   = test::ColorGradeFieldTarget("exposure");
  const auto  batch =
      MakeSetParameterBatch(target, nlohmann::json{{"exposure_ev", 99.0}},
                            nlohmann::json{{"exposure_ev", 2.0}}, true, true, "Grade");
  std::string error;
  EXPECT_FALSE(ApplyPipelineEditBatch(document, batch, PipelineEditApplyDirection::Forward, &error));
  EXPECT_NE(error.find("expected current side"), std::string::npos);
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), start);
}

TEST(PipelineHistoryApplierTest, GraphFinalValidationRestoresExactNodesAndEdges) {
  auto        document = CreateDefaultPipelineDocument();
  const auto  start    = CanonicalPipelineDocumentJson(document);
  auto        change =
      CaptureAddColorGradeChange(document, NodeId{"drt"}, NodeId{"grade.look"});
  auto        batch = MakeAddColorGradeBatch(std::move(change));
  std::string error;
  PipelineHistoryApplyContext context;
  context.after_successful_change = [&](std::size_t) {
    document.Graph().Connect(NodeId{"develop"}, PortId{"image"}, NodeId{"drt"}, PortId{"image"});
  };
  EXPECT_FALSE(ApplyPipelineEditBatch(document, batch, PipelineEditApplyDirection::Forward, &error,
                                      context));
  EXPECT_FALSE(error.empty());
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), start);
  EXPECT_EQ(document.Graph().FindNode(NodeId{"grade.look"}), nullptr);
}

TEST(PipelineHistoryApplierTest, ParameterForwardInverseRestoresDocumentHash) {
  auto        document = CreateDefaultPipelineDocument();
  std::string error;
  auto        crop = CompleteCurrentPanelParameterTarget(document, "crop_rotate", &error);
  ASSERT_TRUE(crop.has_value()) << error;
  RoundTripOwner(&document, *crop, {{"rotation_degrees", 12.0}});

  auto develop = CompleteCurrentPanelParameterTarget(document, "color_temp", &error);
  ASSERT_TRUE(develop.has_value()) << error;
  nlohmann::json develop_json;
  ASSERT_TRUE(ReadEditorParameterJson(document, *develop, &develop_json, &error)) << error;
  ASSERT_TRUE(develop_json.contains("custom_cct")) << develop_json.dump();
  RoundTripOwner(&document, *develop, {{"custom_cct", 7200.0}, {"wb_mode", "custom"}});

  RoundTripOwner(&document, test::ColorGradeFieldTarget("exposure"), {{"exposure_ev", 2.25}});
  RoundTripOwner(&document, test::DrtPostFieldTarget("clarity"), {{"clarity", 18.0}});
}

TEST(PipelineHistoryApplierTest, DiffusionStrengthRoundTripsWithoutEnteringOdtHistoryJson) {
  auto        document = CreateDefaultPipelineDocument();
  std::string error;
  auto        diffusion = CompleteCurrentPanelParameterTarget(document, "diffusion", &error);
  ASSERT_TRUE(diffusion.has_value()) << error;
  EXPECT_EQ(diffusion->owner_kind, EditorParameterOwnerKind::DrtPost);
  EXPECT_EQ(diffusion->node_id, document.Drt()->Id());
  RoundTripOwner(&document, *diffusion, {{"strength", 0.4}});

  ASSERT_TRUE(ApplyEditorParameterPatch(document, *diffusion, {{"strength", 0.4}}, &error))
      << error;
  nlohmann::json diffusion_json;
  ASSERT_TRUE(ReadEditorParameterJson(document, *diffusion, &diffusion_json, &error)) << error;
  EXPECT_EQ(diffusion_json, (nlohmann::json{{"strength", 0.4f}}));

  // The output transform field owns only its own keys, so ODT undo never resets the filter.
  auto odt = CompleteCurrentPanelParameterTarget(document, "odt", &error);
  ASSERT_TRUE(odt.has_value()) << error;
  nlohmann::json odt_json;
  ASSERT_TRUE(ReadEditorParameterJson(document, *odt, &odt_json, &error)) << error;
  EXPECT_FALSE(odt_json.contains("diffusion")) << odt_json.dump();
  RoundTripOwner(&document, *odt, {{"peak_luminance", 400.0}});
  EXPECT_EQ(document.Drt()->Params().DiffusionStrength(), 0.4f);
}

TEST(PipelineHistoryApplierTest, FilmFormatRoundTripsWithoutEnteringOdtHistoryJson) {
  auto        document = CreateDefaultPipelineDocument();
  std::string error;
  auto        format = CompleteCurrentPanelParameterTarget(document, "film_format", &error);
  ASSERT_TRUE(format.has_value()) << error;
  EXPECT_EQ(format->owner_kind, EditorParameterOwnerKind::DrtPost);
  EXPECT_EQ(format->node_id, document.Drt()->Id());
  RoundTripOwner(&document, *format, {{"film_format", "16mm"}});
  RoundTripOwner(&document, *format, {{"film_format", "70mm"}});

  ASSERT_TRUE(ApplyEditorParameterPatch(document, *format, {{"film_format", "16mm"}}, &error))
      << error;
  nlohmann::json format_json;
  ASSERT_TRUE(ReadEditorParameterJson(document, *format, &format_json, &error)) << error;
  EXPECT_EQ(format_json, (nlohmann::json{{"film_format", "16mm"}}));

  // The output transform field owns only its own keys, so ODT undo never resets the format.
  auto odt = CompleteCurrentPanelParameterTarget(document, "odt", &error);
  ASSERT_TRUE(odt.has_value()) << error;
  nlohmann::json odt_json;
  ASSERT_TRUE(ReadEditorParameterJson(document, *odt, &odt_json, &error)) << error;
  EXPECT_FALSE(odt_json.contains("film_format")) << odt_json.dump();
  RoundTripOwner(&document, *odt, {{"method", "film_print"}});
  EXPECT_EQ(document.Drt()->Params().FilmFormat(), FilmFormat::Film16mm);
}

TEST(PipelineHistoryApplierTest, RolloffEditOfARootWithoutAldrtKeysReplaysFromTheStoredDefault) {
  // A root stored with each ALDRT value at its default of then has no `aldrt` object, and the
  // first roll-off edit of its history starts at 1.90. The roll-off of a new DRT (1.28) does not
  // change that start.
  auto root_json = CreateDefaultPipelineDocument().ToJson();
  for (auto& node : root_json.at("nodes")) {
    if (node.at("id") == "drt") {
      node.at("params").erase("aldrt");
    }
  }
  auto        document = PipelineDocument::FromJson(root_json);
  std::string error;
  auto        target = CompleteCurrentPanelParameterTarget(document, "aldrt_rolloff", &error);
  ASSERT_TRUE(target.has_value()) << error;
  nlohmann::json current;
  ASSERT_TRUE(ReadEditorParameterJson(document, *target, &current, &error)) << error;
  EXPECT_EQ(current, (nlohmann::json{{"rolloff", 1.9f}}));

  const auto start = CanonicalPipelineDocumentJson(document);
  const auto batch = MakeSetParameterBatch(*target, nlohmann::json{{"rolloff", 1.9f}},
                                           nlohmann::json{{"rolloff", 1.28f}}, true, true, "DRT");
  ASSERT_TRUE(ApplyPipelineEditBatch(document, batch, PipelineEditApplyDirection::Forward, &error))
      << error;
  EXPECT_EQ(document.Drt()->Params().Aldrt().rolloff, 1.28f);
  ASSERT_TRUE(ApplyPipelineEditBatch(document, batch, PipelineEditApplyDirection::Inverse, &error))
      << error;
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), start);
  EXPECT_EQ(document.ToJson().dump(), root_json.dump());
}

TEST(PipelineHistoryApplierTest, UndoOfABlueCurveEditRestoresTheEarlierBlueCurveAndKeepsTheRgbCurve) {
  // The Model JSON omits an identity channel curve, so the stored value of the first blue edit
  // has no "blue" key. Undo must still set the blue curve back to the identity.
  auto        document = CreateDefaultPipelineDocument();
  std::string error;
  auto        target = CompleteCurrentPanelParameterTarget(document, "curve", &error);
  ASSERT_TRUE(target.has_value()) << error;
  auto* curve =
      dynamic_cast<CurveModel*>(document.PrimaryGrade()->FindAdjustmentByType(type_ids::Curve()));
  ASSERT_NE(curve, nullptr);
  ASSERT_TRUE(ApplyEditorParameterPatch(
      document, *target,
      {{"curve", {{"points", {{{"x", 0.0}, {"y", 0.0}}, {{"x", 0.5}, {"y", 0.6}}, {{"x", 1.0}, {"y", 1.0}}}}}}},
      &error))
      << error;
  const auto rgb = curve->Points();

  std::vector<std::string>       states{CanonicalPipelineDocumentJson(document)};
  std::vector<PipelineEditBatch> batches;
  const auto edit_blue = [&](const nlohmann::json& blue) {
    nlohmann::json before;
    ASSERT_TRUE(ReadEditorParameterJson(document, *target, &before, &error)) << error;
    ASSERT_TRUE(ApplyEditorParameterPatch(document, *target, {{"curve", {{"blue", blue}}}}, &error))
        << error;
    nlohmann::json after;
    ASSERT_TRUE(ReadEditorParameterJson(document, *target, &after, &error)) << error;
    batches.push_back(MakeSetParameterBatch(*target, before, after, true, true, "Tone Curve"));
    states.push_back(CanonicalPipelineDocumentJson(document));
  };
  const nlohmann::json first_blue  = {{{"x", 0.0}, {"y", 0.1}}, {{"x", 1.0}, {"y", 0.9}}};
  const nlohmann::json second_blue = {
      {{"x", 0.0}, {"y", 0.0}}, {{"x", 0.4}, {"y", 0.3}}, {{"x", 1.0}, {"y", 1.0}}};
  edit_blue(first_blue);
  edit_blue(second_blue);
  ASSERT_EQ(batches.size(), 2U);
  EXPECT_EQ(curve->ChannelPoints(CurveChannel::Blue).size(), 3U);

  // Undo the second edit: the first blue curve comes back; the RGB curve does not change.
  ASSERT_TRUE(
      ApplyPipelineEditBatch(document, batches[1], PipelineEditApplyDirection::Inverse, &error))
      << error;
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), states[1]);
  EXPECT_EQ(curve->ChannelPoints(CurveChannel::Blue),
            (std::vector<CurvePoint>{{0.0f, 0.1f}, {1.0f, 0.9f}}));
  EXPECT_EQ(curve->Points(), rgb);

  // Undo the first edit: the stored value has no "blue" key, and the blue curve is the identity.
  ASSERT_TRUE(
      ApplyPipelineEditBatch(document, batches[0], PipelineEditApplyDirection::Inverse, &error))
      << error;
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), states[0]);
  EXPECT_EQ(curve->ChannelPoints(CurveChannel::Blue), IdentityCurvePoints());
  EXPECT_EQ(curve->Points(), rgb);

  // Redo both edits.
  for (std::size_t step = 0; step < batches.size(); ++step) {
    ASSERT_TRUE(ApplyPipelineEditBatch(document, batches[step], PipelineEditApplyDirection::Forward,
                                       &error))
        << error;
    EXPECT_EQ(CanonicalPipelineDocumentJson(document), states[step + 1]) << "redo " << step;
  }
  EXPECT_EQ(curve->Points(), rgb);
}

TEST(PipelineHistoryApplierTest, NegativeScanChangesUndoAndRedoToEachStoredValue) {
  // The Model omits a Negative Scan key at its default, so the stored value of an entry has no key
  // for a setting at its default. A head move must still set that setting (issue 661).
  auto        document = CreateDefaultPipelineDocument();
  std::string error;
  auto        odt = CompleteCurrentPanelParameterTarget(document, "odt", &error);
  ASSERT_TRUE(odt.has_value()) << error;
  ASSERT_TRUE(ApplyEditorParameterPatch(
      document, *odt,
      {{"method", "film_print"},
       {"film_print",
        {{"negative", "kodak_5207"},
         {"print_material", "kodak_2383"},
         {"scene_light", "reference"}}}},
      &error))
      << error;
  std::vector<std::string>       states{CanonicalPipelineDocumentJson(document)};
  std::vector<PipelineEditBatch> batches;
  const auto change = [&](const nlohmann::json& film_print) {
    nlohmann::json before;
    ASSERT_TRUE(ReadEditorParameterJson(document, *odt, &before, &error)) << error;
    ASSERT_TRUE(ApplyEditorParameterPatch(document, *odt, {{"film_print", film_print}}, &error))
        << error;
    nlohmann::json after;
    ASSERT_TRUE(ReadEditorParameterJson(document, *odt, &after, &error)) << error;
    batches.push_back(MakeSetParameterBatch(*odt, before, after, true, true, "Display Transform"));
    states.push_back(CanonicalPipelineDocumentJson(document));
  };
  // Negative Scan with As Shot in one entry, then two entries of scan settings.
  change({{"print_material", "negative_scan"}, {"scene_light", "as_shot"}});
  change({{"scan_contrast", 1.25}, {"scanner_width_nm", 60.0}});
  change({{"auto", "warm"}, {"black", 0.5}});
  ASSERT_EQ(batches.size(), 3U);
  EXPECT_EQ(document.Drt()->Params().FilmPrint().scan.contrast, 1.25f);
  EXPECT_EQ(document.Drt()->Params().FilmPrint().scan.auto_colour, "warm");

  // Undo three times, then redo three times: each head move gives the document of that entry.
  for (std::size_t step = batches.size(); step-- > 0;) {
    SCOPED_TRACE("undo " + std::to_string(step));
    ASSERT_TRUE(ApplyPipelineEditBatch(document, batches[step], PipelineEditApplyDirection::Inverse,
                                       &error))
        << error;
    EXPECT_EQ(CanonicalPipelineDocumentJson(document), states[step]);
  }
  EXPECT_EQ(document.Drt()->Params().FilmPrint().print_material, "kodak_2383");
  EXPECT_EQ(document.Drt()->Params().FilmPrint().scene_light, "reference");
  EXPECT_EQ(document.Drt()->Params().FilmPrint().scan, FilmNegativeScanParams{});
  for (std::size_t step = 0; step < batches.size(); ++step) {
    SCOPED_TRACE("redo " + std::to_string(step));
    ASSERT_TRUE(ApplyPipelineEditBatch(document, batches[step], PipelineEditApplyDirection::Forward,
                                       &error))
        << error;
    EXPECT_EQ(CanonicalPipelineDocumentJson(document), states[step + 1]);
  }
  EXPECT_EQ(document.Drt()->Params().FilmPrint().print_material, kFilmNegativeScanId);
  EXPECT_EQ(document.Drt()->Params().FilmPrint().scene_light, kFilmAsShotLightId);
  EXPECT_EQ(document.Drt()->Params().FilmPrint().scan.scanner_width_nm, 60.0f);
  EXPECT_EQ(document.Drt()->Params().FilmPrint().scan.black, 0.5f);

  // A method change drops the film print object from the stored value; its undo restores it.
  nlohmann::json before;
  ASSERT_TRUE(ReadEditorParameterJson(document, *odt, &before, &error)) << error;
  ASSERT_TRUE(ApplyEditorParameterPatch(document, *odt, {{"method", "aldrt"}}, &error)) << error;
  nlohmann::json after;
  ASSERT_TRUE(ReadEditorParameterJson(document, *odt, &after, &error)) << error;
  EXPECT_FALSE(after.contains("film_print"));
  const auto method = MakeSetParameterBatch(*odt, before, after, true, true, "Display Transform");
  ASSERT_TRUE(ApplyPipelineEditBatch(document, method, PipelineEditApplyDirection::Inverse, &error))
      << error;
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), states.back());
}

TEST(PipelineHistoryApplierTest, DehazeRejectsInvalidBatchWithoutChangingAnyField) {
  auto        document = CreateDefaultPipelineDocument();
  const auto  before   = CanonicalPipelineDocumentJson(document);
  auto&       params   = document.Drt()->Params();
  const auto  revision = params.Revision();
  std::string error;
  const auto  target = CompleteCurrentPanelParameterTarget(document, "dehaze", &error);
  ASSERT_TRUE(target.has_value()) << error;
  const nlohmann::json invalid[] = {
      {{"strength", -101.0}},
      {{"strength", 100.0000001}},
      {{"strength", std::numeric_limits<double>::quiet_NaN()}},
      {{"strength", "25"}},
      nlohmann::json::object(),
  };
  bool                        applied_any = false;
  PipelineHistoryApplyContext context;
  context.after_successful_change = [&](std::size_t) { applied_any = true; };
  auto               batch        = TwoFieldPaste(document);
  SetParameterChange dehaze;
  dehaze.target         = ToPipelineParameterTarget(*target);
  dehaze.before_value   = {{"strength", 0.0}};
  dehaze.before_enabled = dehaze.after_enabled = true;
  for (const auto& value : invalid) {
    SCOPED_TRACE(value.dump());
    EXPECT_FALSE(ApplyEditorParameterPatch(document, *target, value, &error));
    EXPECT_NE(error.find("dehaze"), std::string::npos) << error;
    auto stored              = params.ToJson();
    stored["peak_luminance"] = 250.0;
    stored["dehaze"]         = value;
    EXPECT_THROW(params.LoadJson(stored), std::runtime_error);
    dehaze.after_value = value;
    batch.changes.push_back(dehaze);
    EXPECT_FALSE(ApplyPipelineEditBatch(document, batch, PipelineEditApplyDirection::Forward,
                                        &error, context));
    EXPECT_NE(error.find("dehaze"), std::string::npos) << error;
    EXPECT_EQ(CanonicalPipelineDocumentJson(document), before);
    EXPECT_EQ(params.Revision(), revision);
    batch.changes.pop_back();
  }
  EXPECT_FALSE(applied_any);
}

TEST(PipelineHistoryApplierTest, LaterChangeFailureReversesEarlierBatchChanges) {
  auto        document = CreateDefaultPipelineDocument();
  const auto  start    = CanonicalPipelineDocumentJson(document);
  auto        batch    = TwoFieldPaste(document);
  std::string error;
  PipelineHistoryApplyContext context;
  context.after_successful_change = [](std::size_t applied) {
    if (applied == 1) {
      throw std::runtime_error("injected later-change failure");
    }
  };
  EXPECT_FALSE(ApplyPipelineEditBatch(document, batch, PipelineEditApplyDirection::Forward, &error,
                                      context));
  EXPECT_NE(error.find("injected later-change failure"), std::string::npos);
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), start);
}

TEST(PipelineHistoryApplierTest, ConcurrentRenderCannotObservePartialTypedBatch) {
  auto       document = CreateDefaultPipelineDocument();
  const auto start    = CanonicalPipelineDocumentJson(document);
  auto       batch    = TwoFieldPaste(document);
  std::timed_mutex render_lock;
  std::string mid_hash;
  std::promise<void> after_first;
  PipelineHistoryApplyContext context;
  context.after_successful_change = [&](std::size_t applied) {
    if (applied != 1) {
      return;
    }
    mid_hash = CanonicalPipelineDocumentJson(document);
    after_first.set_value();
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
  };
  auto worker = std::async(std::launch::async, [&] {
    std::lock_guard lock(render_lock);
    std::string     error;
    return ApplyPipelineEditBatch(document, batch, PipelineEditApplyDirection::Forward, &error,
                                  context);
  });
  after_first.get_future().wait();
  std::unique_lock attempt(render_lock, std::defer_lock);
  EXPECT_FALSE(attempt.try_lock_for(std::chrono::milliseconds(40)));
  EXPECT_TRUE(worker.get());
  std::lock_guard done(render_lock);
  const auto      final_hash = CanonicalPipelineDocumentJson(document);
  EXPECT_NE(final_hash, start);
  EXPECT_NE(final_hash, mid_hash);
}

TEST(PipelineHistoryApplierTest, HeadPublishFailureRevokesOnlyNewJournalTail) {
  const auto dir =
      std::filesystem::path{"build"} / "tmp" / "node_history" / "head_publish_failure";
  std::filesystem::create_directories(dir);
  const auto journal_path = dir / "image.wal";
  std::error_code ec;
  std::filesystem::remove(journal_path, ec);

  auto journal = std::make_shared<MiniGitJournal>(journal_path);
  auto graph   = std::make_shared<CommitGraph>(CommitGraph::CreateEmpty(7));
  MiniGitWorkingHistory history(graph, journal);

  const auto target = test::ColorGradeFieldTarget("exposure");
  const auto first  = MakeSetParameterBatch(target, {{"exposure_ev", 1.5}}, {{"exposure_ev", 2.0}},
                                           true, true, "Grade");
  const auto first_append = history.AppendEdit(first);
  ASSERT_TRUE(first_append.committed) << first_append.error;
  ASSERT_EQ(journal->records().size(), 1u);
  const auto first_head = history.working_head();

  const auto second = MakeSetParameterBatch(target, {{"exposure_ev", 2.0}}, {{"exposure_ev", 2.5}},
                                            true, true, "Grade");
  const auto prepared = history.PrepareAppendEdit(second);
  ASSERT_TRUE(prepared.ready) << prepared.error;
  ASSERT_TRUE(graph->InsertCommit(prepared.commit));
  const auto published = history.PublishPreparedEdit(prepared);
  EXPECT_FALSE(published.committed);
  EXPECT_EQ(journal->records().size(), 1u);
  EXPECT_EQ(history.working_head(), first_head);
}

TEST(PipelineHistoryApplierTest, ReplayAppliesTypedBatchExposureOntoDefaultDocument) {
  auto root  = CreateDefaultPipelineDocument();
  auto graph = CommitGraph::CreateEmpty(21);

  const auto target = test::ColorGradeFieldTarget("exposure");
  nlohmann::json before_json;
  std::string error;
  ASSERT_TRUE(ReadEditorParameterJson(root, target, &before_json, &error)) << error;
  auto after_json = before_json;
  after_json["exposure_ev"] = 0.85;

  SetParameterChange change;
  change.target         = ToPipelineParameterTarget(target);
  change.before_value   = before_json;
  change.after_value    = after_json;
  change.before_enabled = true;
  change.after_enabled  = true;

  PipelineEditBatch batch;
  batch.operation_kind   = PipelineEditOperationKind::SetParameter;
  batch.presentation_key = "history.operation.set_parameter";
  batch.changes.push_back(std::move(change));
  const auto commit = EditCommit::MakePipelineEdit(graph.GetRootId(), std::nullopt, std::move(batch));
  const auto replayed = ReplayPipelineDocumentFromRoot(root, {commit}, &error);
  ASSERT_TRUE(replayed.has_value()) << error;
  nlohmann::json exposure;
  ASSERT_TRUE(ReadEditorParameterJson(*replayed, test::ColorGradeFieldTarget("exposure"), &exposure,
                                      &error))
      << error;
  ASSERT_TRUE(exposure.contains("exposure_ev"));
  EXPECT_NEAR(exposure.at("exposure_ev").get<double>(), 0.85, 1e-5);
}

TEST(PipelineHistoryApplierTest, LutReferenceAndStrengthRoundTripThroughHistory) {
  auto        root = CreateDefaultPipelineDocument();
  std::string error;
  const auto  target = CompleteCurrentPanelParameterTarget(root, "lut", &error);
  ASSERT_TRUE(target.has_value()) << error;
  const nlohmann::json official = {
      {"reference",
       {{"kind", "official"}, {"package_id", "spectral_film_lut"}, {"lut_id", "kodak-5207"}}},
      {"name", "Vision3 250D"},
      {"strength", 0.5}};

  // Undo and Redo: forward/inverse restore the exact document, including the default strength.
  auto document = CreateDefaultPipelineDocument();
  RoundTripOwner(&document, *target, official);
  ASSERT_TRUE(
      ApplyEditorParameterPatch(document, *target, {{"cube_path", "D:/luts/a.cube"}}, &error))
      << error;
  RoundTripOwner(&document, *target, {{"cube_path", "D:/luts/a.cube"}, {"strength", 0.25}});

  // Reopen from stored history: replaying the commit from the root restores intent.
  nlohmann::json before;
  ASSERT_TRUE(ReadEditorParameterJson(root, *target, &before, &error)) << error;
  SetParameterChange change;
  change.target         = ToPipelineParameterTarget(*target);
  change.before_value   = before;
  change.after_value    = official;
  change.before_enabled = true;
  change.after_enabled  = true;
  PipelineEditBatch batch;
  batch.operation_kind   = PipelineEditOperationKind::SetParameter;
  batch.presentation_key = "history.operation.set_parameter";
  batch.changes.push_back(std::move(change));
  auto       graph = CommitGraph::CreateEmpty(31);
  const auto commit =
      EditCommit::MakePipelineEdit(graph.GetRootId(), std::nullopt, std::move(batch));
  auto replayed = ReplayPipelineDocumentFromRoot(root, {commit}, &error);
  ASSERT_TRUE(replayed.has_value()) << error;
  const auto* lmt = dynamic_cast<const LmtModel*>(
      replayed->PrimaryGrade()->FindAdjustmentByType(type_ids::Lmt()));
  ASSERT_NE(lmt, nullptr);
  EXPECT_EQ(lmt->Reference(),
            (LutReference{OfficialLutReference{"spectral_film_lut", "kodak-5207"}}));
  EXPECT_EQ(lmt->DisplayName(), "Vision3 250D");
  EXPECT_FLOAT_EQ(lmt->Strength(), 0.5f);

  // Save and reopen: the serialized document reloads to the same state and root identity.
  const auto reopened = PipelineDocument::FromJson(replayed->ToJson());
  EXPECT_EQ(CanonicalPipelineDocumentJson(reopened), CanonicalPipelineDocumentJson(*replayed));
  EXPECT_EQ(ComputeRootId(7, reopened, std::nullopt), ComputeRootId(7, *replayed, std::nullopt));

  // Adjustment transfer loads the source Model JSON into the target Model (document_transfer).
  auto           target_document = CreateDefaultPipelineDocument();
  nlohmann::json transferred;
  ASSERT_TRUE(ReadEditorParameterJson(*replayed, *target, &transferred, &error)) << error;
  auto* transfer_lmt = dynamic_cast<LmtModel*>(
      target_document.PrimaryGrade()->FindAdjustmentByType(type_ids::Lmt()));
  ASSERT_NE(transfer_lmt, nullptr);
  transfer_lmt->LoadJson(transferred);
  EXPECT_EQ(transfer_lmt->ToJson().dump(), lmt->ToJson().dump());
}

TEST(PipelineHistoryApplierTest, InvalidLutStrengthPatchLeavesDocumentUnchanged) {
  auto        document = CreateDefaultPipelineDocument();
  std::string error;
  const auto  target = CompleteCurrentPanelParameterTarget(document, "lut", &error);
  ASSERT_TRUE(target.has_value()) << error;
  const auto before = CanonicalPipelineDocumentJson(document);
  EXPECT_FALSE(ApplyEditorParameterPatch(
      document, *target,
      {{"reference", {{"kind", "library"}, {"path", "user/a.cube"}}}, {"strength", 1.5}}, &error));
  EXPECT_FALSE(error.empty());
  EXPECT_FALSE(ApplyEditorParameterPatch(
      document, *target, {{"reference", {{"kind", "library"}, {"path", "../a.cube"}}}}, &error));
  EXPECT_EQ(CanonicalPipelineDocumentJson(document), before);
}

TEST(PipelineHistoryApplierTest, ReplayRejectsNonBatchPayload) {
  auto root  = CreateDefaultPipelineDocument();
  auto graph = CommitGraph::CreateEmpty(22);
  nlohmann::json non_batch_payload = {{"operator_type", 1}, {"exposure", 0.85}};
  nlohmann::json commit_json;
  commit_json["root_id"] = graph.GetRootId().ToString();
  commit_json["first_parent_hash"] = "";
  commit_json["second_parent_hash"] = "";
  commit_json["created_at_ns"] = 100;
  commit_json["kind"] = "edit";
  commit_json["edit_payload"] = non_batch_payload;
  EXPECT_THROW(EditCommit::FromJSON(commit_json), std::runtime_error);
}

TEST(PipelineHistoryApplierTest, MaskAddCreatesOneCommitAndUndoRedoRestoresIt) {
  const auto dir = std::filesystem::path{"build/tmp/mask_history"} / "add_mask";
  std::filesystem::create_directories(dir);
  const auto journal_path = dir / "image.wal";
  std::error_code ec;
  std::filesystem::remove(journal_path, ec);

  auto journal = std::make_shared<MiniGitJournal>(journal_path);
  auto graph   = std::make_shared<CommitGraph>(CommitGraph::CreateEmpty(31));
  MiniGitWorkingHistory history(graph, journal);

  auto document = CreateDefaultPipelineDocument();
  RadialMaskSource radial;
  radial.major_radius = 0.3f;
  radial.minor_radius = 0.2f;
  auto       mask = grade_mask_test::MakeRadialMask(MaskId{"mask.radial"}, radial);
  const auto add =
      MakeAddMaskBatch(document.PrimaryGrade()->Id(), mask.id, MaskModelToJson(mask), 0);
  std::string error;
  ASSERT_TRUE(ApplyPipelineEditBatch(document, add, PipelineEditApplyDirection::Forward, &error))
      << error;
  const auto append = history.AppendEdit(add);
  ASSERT_TRUE(append.committed) << append.error;
  EXPECT_EQ(graph->CommitCount(), 1u);
  EXPECT_EQ(journal->records().size(), 1u);
  ASSERT_EQ(document.PrimaryGrade()->MaskCount(), 1u);
  const auto* added = document.PrimaryGrade()->FindMask(MaskId{"mask.radial"});
  ASSERT_NE(added, nullptr);
  EXPECT_TRUE(std::holds_alternative<RadialMaskSource>(added->source));

  const auto undone = history.Undo();
  ASSERT_TRUE(undone.moved) << undone.error;
  ASSERT_TRUE(undone.selected_commit.has_value());
  ASSERT_TRUE(ApplyPipelineEditBatch(document, BatchFromCommit(*undone.selected_commit),
                                     PipelineEditApplyDirection::Inverse, &error))
      << error;
  EXPECT_EQ(document.PrimaryGrade()->FindMask(MaskId{"mask.radial"}), nullptr);
  EXPECT_EQ(journal->records().size(), 2u);

  const auto redone = history.Redo();
  ASSERT_TRUE(redone.moved) << redone.error;
  ASSERT_TRUE(redone.selected_commit.has_value());
  ASSERT_TRUE(ApplyPipelineEditBatch(document, BatchFromCommit(*redone.selected_commit),
                                     PipelineEditApplyDirection::Forward, &error))
      << error;
  const auto* restored = document.PrimaryGrade()->FindMask(MaskId{"mask.radial"});
  ASSERT_NE(restored, nullptr);
  const auto* restored_radial = std::get_if<RadialMaskSource>(&restored->source);
  ASSERT_NE(restored_radial, nullptr);
  EXPECT_FLOAT_EQ(restored_radial->major_radius, 0.3f);
}

}  // namespace alcedo
