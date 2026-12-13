//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

/// @file editor_pipeline_point_sample_test.cpp
/// @brief Eyedropper plan EY1 (issue #1457): the pipeline point sample request through the
///        production session facade.
///
/// SamplePipelinePoint makes the request pending and routes one Quality render that carries it
/// (checked on the requests that the recording scheduler receives). Each later frame carries the
/// pending request until a render gives its delivery a result; the delivery forwards one result
/// to the receiver. A later request replaces the pending one, and an image switch drops it.

#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/editor_session_render_controller.hpp"
#include "editor_mask_coverage_preview_test_support.hpp"

namespace alcedo::ui {
namespace {

using namespace coverage_preview_test;

/// Receiver that keeps what it is given.
class RecordingSampleSink final : public IPipelinePointSampleSink {
 public:
  void PublishPipelinePointSample(PipelinePointSample sample) override {
    samples.push_back(std::move(sample));
  }
  void PublishPipelinePointSampleFailure(PipelinePointSampleFailure failure) override {
    failures.push_back(std::move(failure));
  }

  std::vector<PipelinePointSample>        samples;
  std::vector<PipelinePointSampleFailure> failures;
};

class EditorPipelinePointSampleTest : public EditorMaskCoveragePreviewTest {
 protected:
  auto Sample(PipelineSampleStage stage, const NodeId& grade_id, float u, float v,
              std::shared_ptr<IPipelinePointSampleSink> sink) -> EditorSessionResult {
    auto result = service_->SamplePipelinePoint(stage, grade_id, u, v, std::move(sink));
    Drain();
    return result;
  }
  /// Route one frame and return the point sample request of the newest scheduled request.
  auto RequestOfNextFrame() -> std::optional<PipelinePointSampleRequest> {
    const auto before = scheduler_->scheduled.size();
    (void)service_->RequestViewChange(EditorRenderReason::ScopeRefresh, std::nullopt);
    CompleteFrames();
    EXPECT_GT(scheduler_->scheduled.size(), before) << "no frame was routed";
    return scheduler_->scheduled.empty()
               ? std::nullopt
               : scheduler_->scheduled.back().intent.pipeline_point_sample;
  }

  std::shared_ptr<RecordingSampleSink> sink_ = std::make_shared<RecordingSampleSink>();
};

TEST_F(EditorPipelinePointSampleTest, SampleRoutesOneQualityRenderThatCarriesTheRequest) {
  OpenInteractive();
  for (const auto& request : scheduler_->scheduled) {
    EXPECT_FALSE(request.intent.pipeline_point_sample.has_value());
  }
  const auto frames = scheduler_->scheduled.size();

  const auto result = Sample(PipelineSampleStage::GradeHlsInput, GradeId(), 0.25F, 0.75F, sink_);
  EXPECT_EQ(result.kind, EditorSessionResultKind::Accepted);
  ASSERT_EQ(scheduler_->scheduled.size(), frames + 1);
  const auto& routed = scheduler_->scheduled.back().intent;
  EXPECT_EQ(routed.reason, EditorRenderReason::PipelinePointSampleRequested);
  EXPECT_EQ(routed.quality, EditorRenderQuality::Quality);
  EXPECT_FALSE(ScopeUpdateAllowedForReason(routed.reason));
  // Its full frame would hide the Detail patch of a zoomed view: it presents nothing.
  EXPECT_FALSE(routed.present_frame);
  ASSERT_TRUE(routed.pipeline_point_sample.has_value());
  EXPECT_EQ(routed.pipeline_point_sample->stage, PipelineSampleStage::GradeHlsInput);
  EXPECT_EQ(routed.pipeline_point_sample->grade_id, GradeId());
  EXPECT_EQ(routed.pipeline_point_sample->u, 0.25F);
  EXPECT_EQ(routed.pipeline_point_sample->v, 0.75F);
  ASSERT_NE(routed.pipeline_point_sample->sink, nullptr);
  // The renders call the delivery of the session, which forwards to the receiver.
  EXPECT_NE(routed.pipeline_point_sample->sink, sink_);
}

TEST_F(EditorPipelinePointSampleTest, PendingRequestRidesLaterFramesUntilARenderDeliversIt) {
  OpenInteractive();
  ASSERT_EQ(Sample(PipelineSampleStage::DevelopCameraRgb, NodeId{}, 0.5F, 0.5F, sink_).kind,
            EditorSessionResultKind::Accepted);
  // The routed render completed without a result for the request (its frame was replaced, or it
  // rendered a viewport region): the next frame samples the same request.
  const auto routed  = scheduler_->scheduled.back().intent.pipeline_point_sample;
  const auto carried = RequestOfNextFrame();
  ASSERT_TRUE(carried.has_value());
  EXPECT_EQ(carried, routed);
  EXPECT_TRUE(scheduler_->scheduled.back().intent.present_frame) << "a view frame that samples";

  PipelinePointSample sample;
  sample.stage       = PipelineSampleStage::DevelopCameraRgb;
  sample.u           = 0.5F;
  sample.v           = 0.5F;
  sample.rgb         = {0.2F, 0.3F, 0.4F};
  sample.pixel_count = kPipelinePointSampleSquareSize;
  carried->sink->PublishPipelinePointSample(sample);
  ASSERT_EQ(sink_->samples.size(), 1U);
  EXPECT_EQ(sink_->samples.front().rgb, sample.rgb);

  // A second render that carried the same request gives the receiver nothing more.
  carried->sink->PublishPipelinePointSample(sample);
  carried->sink->PublishPipelinePointSampleFailure(
      PipelinePointSampleFailure{sample.stage, NodeId{}, 0.5F, 0.5F, "late"});
  EXPECT_EQ(sink_->samples.size(), 1U);
  EXPECT_TRUE(sink_->failures.empty());
  // The delivered request is no longer pending.
  EXPECT_FALSE(RequestOfNextFrame().has_value());
}

TEST_F(EditorPipelinePointSampleTest, FailureIsDeliveredOnceAndEndsTheRequest) {
  OpenInteractive();
  (void)Sample(PipelineSampleStage::GradeInput, NodeId{"grade.missing"}, 0.1F, 0.2F, sink_);
  const auto carried = scheduler_->scheduled.back().intent.pipeline_point_sample;
  ASSERT_TRUE(carried.has_value());
  carried->sink->PublishPipelinePointSampleFailure(
      PipelinePointSampleFailure{PipelineSampleStage::GradeInput, NodeId{"grade.missing"}, 0.1F,
                                 0.2F, std::string(kPipelinePointSampleGradeNotInPlan)});
  ASSERT_EQ(sink_->failures.size(), 1U);
  EXPECT_EQ(sink_->failures.front().reason, kPipelinePointSampleGradeNotInPlan);
  EXPECT_EQ(sink_->failures.front().grade_id, NodeId{"grade.missing"});
  EXPECT_TRUE(sink_->samples.empty());
  EXPECT_FALSE(RequestOfNextFrame().has_value());
}

TEST_F(EditorPipelinePointSampleTest, LaterRequestReplacesThePendingOne) {
  OpenInteractive();
  (void)Sample(PipelineSampleStage::GradeInput, GradeId(), 0.1F, 0.1F, sink_);
  (void)Sample(PipelineSampleStage::GradeInput, GradeId(), 0.9F, 0.8F, sink_);
  const auto carried = RequestOfNextFrame();
  ASSERT_TRUE(carried.has_value());
  EXPECT_EQ(carried->u, 0.9F);
  EXPECT_EQ(carried->v, 0.8F);
}

TEST_F(EditorPipelinePointSampleTest, ImageSwitchDropsThePendingRequest) {
  OpenInteractive();
  (void)Sample(PipelineSampleStage::GradeInput, GradeId(), 0.4F, 0.4F, sink_);
  (void)service_->Switch(kOtherElementId, kOtherImageId);
  CompleteFrames();
  ASSERT_EQ(service_->identity().element_id, kOtherElementId);
  ASSERT_EQ(service_->state(), EditorSessionState::Interactive);
  EXPECT_FALSE(RequestOfNextFrame().has_value());
  EXPECT_TRUE(sink_->samples.empty());
  EXPECT_TRUE(sink_->failures.empty());
}

TEST_F(EditorPipelinePointSampleTest, InvalidRequestsAndRequestsWithoutAPhotoAreRefused) {
  // No photo is open: nothing to sample.
  EXPECT_EQ(
      Sample(PipelineSampleStage::GradeInput, NodeId{"grade.primary"}, 0.5F, 0.5F, sink_).kind,
      EditorSessionResultKind::Rejected);
  EXPECT_TRUE(scheduler_->scheduled.empty());

  OpenInteractive();
  const auto frames = scheduler_->scheduled.size();
  EXPECT_EQ(Sample(PipelineSampleStage::GradeInput, GradeId(), 0.5F, 0.5F, nullptr).kind,
            EditorSessionResultKind::Rejected);
  EXPECT_EQ(Sample(PipelineSampleStage::GradeInput, GradeId(), -0.01F, 0.5F, sink_).kind,
            EditorSessionResultKind::Rejected);
  EXPECT_EQ(Sample(PipelineSampleStage::GradeInput, GradeId(), 0.5F, 1.01F, sink_).kind,
            EditorSessionResultKind::Rejected);
  EXPECT_EQ(Sample(PipelineSampleStage::GradeInput, GradeId(), std::nanf(""), 0.5F, sink_).kind,
            EditorSessionResultKind::Rejected);
  EXPECT_EQ(Sample(PipelineSampleStage::GradeHlsInput, NodeId{}, 0.5F, 0.5F, sink_).kind,
            EditorSessionResultKind::Rejected);
  EXPECT_EQ(Sample(PipelineSampleStage::DevelopCameraRgb, GradeId(), 0.5F, 0.5F, sink_).kind,
            EditorSessionResultKind::Rejected);
  EXPECT_EQ(scheduler_->scheduled.size(), frames);
  EXPECT_FALSE(RequestOfNextFrame().has_value());
  // The edges of the photograph are inside it.
  EXPECT_EQ(Sample(PipelineSampleStage::GradeInput, GradeId(), 0.0F, 1.0F, sink_).kind,
            EditorSessionResultKind::Accepted);
}

}  // namespace
}  // namespace alcedo::ui
