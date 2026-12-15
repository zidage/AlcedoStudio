//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/editor_session_render_controller.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "app/editor_render_coordinator.hpp"
#include "app/editor_session_bootstrap.hpp"
#include "app/editor_session_lifecycle.hpp"

namespace alcedo {
namespace {

class EditorSessionRenderControllerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    history_     = std::make_shared<EditorSessionBootstrapHistoryPort>();
    scheduler_   = std::make_shared<EditorSessionBootstrapSchedulerPort>();
    coordinator_ = std::make_shared<EditorRenderCoordinator>(scheduler_);

    EditorSessionLifecycle::Dependencies life_deps;
    life_deps.history = history_;
    lifecycle_        = std::make_unique<EditorSessionLifecycle>(std::move(life_deps));

    EditorSessionRenderController::Dependencies render_deps{
        coordinator_,
        [this](const EditorRenderEvent& event) { events_.push_back(event); },
    };
    render_ = std::make_unique<EditorSessionRenderController>(std::move(render_deps));

    // Wire coordinator results into the render controller.
    EditorSessionRenderController* render_ptr = render_.get();
    coordinator_->SetResultObserver([render_ptr, this](const EditorRenderResult& result) {
      if (render_ptr) {
        render_ptr->NotifyRenderResult(result, lifecycle_->identity(),
                                       lifecycle_->active_image_load_request(), lifecycle_->state());
      }
    });

    render_->SetPresentationSinkId(1);
    render_->SetPresentationSize(640, 480);
  }

  auto MakeCommand(EditorRenderReason reason) const -> EditorRenderCommand {
    EditorRenderCommand command;
    command.reason = reason;
    return command;
  }

  void OpenImage() {
    // Use the semantic lifecycle API for image setup.
    ASSERT_TRUE(lifecycle_->BeginAcquire(1, 2, false, nullptr, nullptr));
    ASSERT_TRUE(lifecycle_->AcquireGuards(nullptr));
    lifecycle_->MarkImageReady();
    render_->MarkImageAcquired();

    EditorRenderCommand command;
    command.reason = EditorRenderReason::InitialFrame;
    render_->RouteInitialRender(command, lifecycle_->identity(),
                                lifecycle_->active_image_load_request());
  }

  void PresentFirstFrame() {
    auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
    ASSERT_NE(sched, nullptr);
    ASSERT_FALSE(sched->scheduled().empty());
    const auto request_id = sched->scheduled().front().request_id;
    coordinator_->NotifySchedulerCompleted(request_id, true);
    // The render controller auto-routes QualityBase after first frame.
    // Drive it to completion for subsequent tests.
    if (sched->scheduled().size() > 1u) {
      const auto quality_request_id = sched->scheduled().back().request_id;
      coordinator_->NotifySchedulerCompleted(quality_request_id, true);
    }
  }

  std::shared_ptr<EditorSessionBootstrapHistoryPort>   history_;
  std::shared_ptr<EditorSessionBootstrapSchedulerPort> scheduler_;
  std::shared_ptr<EditorRenderCoordinator>             coordinator_;
  std::unique_ptr<EditorSessionLifecycle>              lifecycle_;
  std::unique_ptr<EditorSessionRenderController>       render_;
  std::vector<EditorRenderEvent>                       events_;
};

TEST_F(EditorSessionRenderControllerTest, RouteInitialRenderSchedulesInteractivePrimary) {
  OpenImage();
  auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  ASSERT_EQ(sched->scheduled().size(), 1u);
  EXPECT_EQ(sched->scheduled().front().intent.reason, EditorRenderReason::InitialFrame);
  EXPECT_EQ(sched->scheduled().front().intent.frame_role, FrameRole::InteractivePrimary);
  EXPECT_NE(render_->first_frame_request_id(), 0u);
}

TEST_F(EditorSessionRenderControllerTest, RouteInitialRenderBindsSessionContextAtOpen) {
  OpenImage();
  auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  ASSERT_NE(sched, nullptr);
  ASSERT_EQ(sched->binds().size(), 1u);
  EXPECT_EQ(sched->binds().front().element_id, lifecycle_->identity().element_id);
  EXPECT_EQ(sched->binds().front().image_id, lifecycle_->identity().image_id);
  EXPECT_EQ(sched->binds().front().epoch, lifecycle_->active_image_load_request().value);
  EXPECT_EQ(sched->binds().front().presentation_sink_id, 1u);
}

TEST_F(EditorSessionRenderControllerTest, ResetForNewImageClearsSessionRenderContext) {
  OpenImage();
  auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  ASSERT_NE(sched, nullptr);
  const int clears_after_open = sched->clear_count();

  render_->ResetForNewImage();
  EXPECT_EQ(sched->clear_count(), clears_after_open + 1);
}

TEST_F(EditorSessionRenderControllerTest, GeometryOverlayFlagIsStampedOnRenderIntent) {
  render_->SetGeometryOverlayActive(true);
  OpenImage();

  auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  ASSERT_FALSE(sched->scheduled().empty());
  EXPECT_TRUE(sched->scheduled().front().intent.geometry_overlay_only);
}

TEST_F(EditorSessionRenderControllerTest, FirstReadyFrameEntersInteractiveState) {
  OpenImage();
  EXPECT_LT(render_->first_frame_time_ms(), 0.0);
  PresentFirstFrame();
  EXPECT_GE(render_->first_frame_time_ms(), 0.0);
  bool saw_first_frame = false;
  for (const auto& event : events_) {
    if (event.kind == EditorRenderEventKind::FirstFrameReady) {
      saw_first_frame = true;
      EXPECT_EQ(event.state, EditorSessionState::Interactive);
    }
  }
  EXPECT_TRUE(saw_first_frame);
}

// #1299: each failed frame gives the error record of its message, and a ready frame clears it.
TEST_F(EditorSessionRenderControllerTest, FailedFrameSetsRenderErrorRecordAndReadyFrameClearsIt) {
  OpenImage();
  PresentFirstFrame();
  lifecycle_->MarkFirstFrameReady();
  const auto count_changes = [this] {
    return std::count_if(events_.begin(), events_.end(), [](const EditorRenderEvent& event) {
      return event.kind == EditorRenderEventKind::RenderErrorChanged;
    });
  };
  const auto render_settled_edit = [this](bool success, const std::string& message) {
    const auto request_id = render_->RouteInitialRender(
        MakeCommand(EditorRenderReason::SettledAdjustment), lifecycle_->identity(),
        lifecycle_->active_image_load_request());
    ASSERT_NE(request_id, 0u);
    coordinator_->NotifySchedulerCompleted(request_id, success, message);
  };
  EXPECT_FALSE(render_->render_error().has_value());

  render_settled_edit(false, "vkQueueSubmit failed: VK_ERROR_DEVICE_LOST (-4)");
  ASSERT_TRUE(render_->render_error().has_value());
  EXPECT_EQ(render_->render_error()->category, ErrorCategory::DeviceLost);
  EXPECT_EQ(render_->render_error()->scope, ErrorScope::Backend);
  EXPECT_EQ(count_changes(), 1);

  // A later frame that fails with a text that no conversion knows (here an admission
  // rejection) keeps the frame on screen and the record.
  render_settled_edit(false, "Scheduler rejected the request");
  ASSERT_TRUE(render_->render_error().has_value());
  EXPECT_EQ(render_->render_error()->category, ErrorCategory::DeviceLost);
  EXPECT_EQ(count_changes(), 1);

  // A known error of the photo replaces it.
  render_settled_edit(false,
                      "ExecuteVulkanCameraColor: Develop color transform failed "
                      "(singular_camera_matrix): singular camera matrix");
  ASSERT_TRUE(render_->render_error().has_value());
  EXPECT_EQ(render_->render_error()->category, ErrorCategory::ColorTransformFailed);
  EXPECT_EQ(render_->render_error()->scope, ErrorScope::Photo);
  EXPECT_EQ(count_changes(), 2);

  render_settled_edit(true, {});
  EXPECT_FALSE(render_->render_error().has_value());
  EXPECT_EQ(count_changes(), 3);
}

// #1299: a first frame that fails with an unknown text stops the photo: the record has the
// photo scope, so the viewport alert shows it.
TEST_F(EditorSessionRenderControllerTest, FailedFirstFrameWithUnknownTextGivesPhotoRecord) {
  OpenImage();
  auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  ASSERT_NE(sched, nullptr);
  ASSERT_FALSE(sched->scheduled().empty());
  coordinator_->NotifySchedulerCompleted(sched->scheduled().front().request_id, false,
                                         "LibRaw: data corrupted");
  ASSERT_TRUE(render_->render_error().has_value());
  EXPECT_EQ(render_->render_error()->category, ErrorCategory::Unclassified);
  EXPECT_EQ(render_->render_error()->scope, ErrorScope::Photo);
  EXPECT_TRUE(std::any_of(events_.begin(), events_.end(), [](const EditorRenderEvent& event) {
    return event.kind == EditorRenderEventKind::RenderFailed;
  }));
}

TEST_F(EditorSessionRenderControllerTest, QualityBaseFollowsInteractivePrimaryFirstFrame) {
  OpenImage();
  PresentFirstFrame();
  auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  ASSERT_GE(sched->scheduled().size(), 2u);
  EXPECT_EQ(sched->scheduled().back().intent.frame_role, FrameRole::QualityBase);
  EXPECT_EQ(sched->scheduled().back().intent.quality, EditorRenderQuality::Quality);
}

TEST_F(EditorSessionRenderControllerTest, ViewChangeZoomPanIsReusedInInteractive) {
  OpenImage();
  PresentFirstFrame();
  lifecycle_->MarkFirstFrameReady();
  auto*               sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  const auto          scheduled_before = sched->scheduled().size();

  EditorRenderCommand command;
  command.reason = EditorRenderReason::ZoomPan;
  const auto event =
      render_->RouteViewChange(command, lifecycle_->identity(),
                               lifecycle_->active_image_load_request(),
                               EditorSessionState::Interactive);
  EXPECT_EQ(event.kind, EditorRenderEventKind::RenderReused);
  EXPECT_EQ(sched->scheduled().size(), scheduled_before);
}

TEST_F(EditorSessionRenderControllerTest, ViewChangeDetailRefreshSchedulesDetailPatch) {
  OpenImage();
  PresentFirstFrame();
  lifecycle_->MarkFirstFrameReady();
  auto*               sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());

  EditorRenderCommand command;
  command.reason = EditorRenderReason::DetailRefresh;
  ViewportRenderRegion region{};
  region.x_                = 7;
  region.y_                = 0;
  region.scale_x_          = 2.0f;
  region.scale_y_          = 2.0f;
  region.reference_width_  = 640;
  region.reference_height_ = 480;
  region.target_width_     = 320;
  region.target_height_    = 240;
  command.view_region      = region;

  const auto event =
      render_->RouteViewChange(command, lifecycle_->identity(),
                               lifecycle_->active_image_load_request(),
                               EditorSessionState::Interactive);
  EXPECT_EQ(event.kind, EditorRenderEventKind::RenderRouted);
  ASSERT_FALSE(sched->scheduled().empty());
  const auto& scheduled = sched->scheduled().back().intent;
  EXPECT_EQ(scheduled.frame_role, FrameRole::DetailPatch);
  EXPECT_EQ(scheduled.reason, EditorRenderReason::DetailRefresh);
  ASSERT_TRUE(scheduled.view_region.has_value());
  EXPECT_EQ(scheduled.view_region->x_, 7);
}

TEST_F(EditorSessionRenderControllerTest, DetailRefreshWaitsForQualityBaseAndKeepsNewestRegion) {
  OpenImage();
  auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  ASSERT_NE(sched, nullptr);
  ASSERT_EQ(sched->scheduled().size(), 1u);

  const auto first_request_id = sched->scheduled().front().request_id;
  coordinator_->NotifySchedulerCompleted(first_request_id, true);
  lifecycle_->MarkFirstFrameReady();
  ASSERT_EQ(sched->scheduled().size(), 2u);
  ASSERT_EQ(sched->scheduled().back().intent.frame_role, FrameRole::QualityBase);
  const auto quality_request_id = sched->scheduled().back().request_id;

  EditorRenderCommand first_detail;
  first_detail.reason = EditorRenderReason::DetailRefresh;
  ViewportRenderRegion first_region{};
  first_region.x_          = 10;
  first_detail.view_region = first_region;
  const auto first_event =
      render_->RouteViewChange(first_detail, lifecycle_->identity(),
                               lifecycle_->active_image_load_request(),
                               EditorSessionState::Interactive);
  EXPECT_EQ(first_event.kind, EditorRenderEventKind::RenderReused);
  EXPECT_EQ(sched->scheduled().size(), 2u);

  EditorRenderCommand final_detail;
  final_detail.reason = EditorRenderReason::DetailRefresh;
  ViewportRenderRegion final_region{};
  final_region.x_          = 20;
  final_detail.view_region = final_region;
  const auto final_event =
      render_->RouteViewChange(final_detail, lifecycle_->identity(),
                               lifecycle_->active_image_load_request(),
                               EditorSessionState::Interactive);
  EXPECT_EQ(final_event.kind, EditorRenderEventKind::RenderReused);
  EXPECT_EQ(sched->scheduled().size(), 2u);

  coordinator_->NotifySchedulerCompleted(quality_request_id, true);
  ASSERT_EQ(sched->scheduled().size(), 3u);
  const auto& detail_intent = sched->scheduled().back().intent;
  EXPECT_EQ(detail_intent.frame_role, FrameRole::DetailPatch);
  ASSERT_TRUE(detail_intent.view_region.has_value());
  EXPECT_EQ(detail_intent.view_region->x_, 20);
}

TEST_F(EditorSessionRenderControllerTest, ViewChangeRejectedWhenNotInteractive) {
  EditorRenderCommand command;
  command.reason = EditorRenderReason::ZoomPan;
  const auto event =
      render_->RouteViewChange(command, lifecycle_->identity(),
                               lifecycle_->active_image_load_request(),
                               EditorSessionState::NoImage);
  EXPECT_EQ(event.kind, EditorRenderEventKind::RenderRejected);
}

TEST_F(EditorSessionRenderControllerTest, RenderBusyTransitionsAroundViewChange) {
  OpenImage();
  PresentFirstFrame();
  lifecycle_->MarkFirstFrameReady();
  EXPECT_FALSE(render_->render_busy());

  EditorRenderCommand command;
  command.reason = EditorRenderReason::DetailRefresh;
  ViewportRenderRegion region{};
  region.x_           = 3;
  command.view_region = region;
  const auto event =
      render_->RouteViewChange(command, lifecycle_->identity(),
                               lifecycle_->active_image_load_request(),
                               EditorSessionState::Interactive);
  ASSERT_EQ(event.kind, EditorRenderEventKind::RenderRouted);
  EXPECT_TRUE(render_->render_busy());

  coordinator_->NotifySchedulerCompleted(event.request_id, true);
  EXPECT_FALSE(render_->render_busy());
}

// ── Deferred initial render and stale results ───────────────────────────────

// The render intent carries no parameter values. The render port binds the element's live
// document, so a deferred first frame renders whatever that document holds when it runs.
TEST_F(EditorSessionRenderControllerTest, DeferredInitialRenderPresentsBoundDocument) {
  render_->SetPresentationSinkId(0);
  ASSERT_TRUE(lifecycle_->BeginAcquire(1, 2, false, nullptr, nullptr));
  ASSERT_TRUE(lifecycle_->AcquireGuards(nullptr));
  lifecycle_->MarkImageReady();
  render_->MarkImageAcquired();

  EditorRenderCommand command;
  command.reason       = EditorRenderReason::InitialFrame;
  command.operation_id = 9;
  EXPECT_EQ(render_->RouteInitialRender(command, lifecycle_->identity(),
                                        lifecycle_->active_image_load_request()),
            0u);
  auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  ASSERT_NE(sched, nullptr);
  EXPECT_TRUE(sched->scheduled().empty());

  // Clearing the sink also cleared the size, so the deferred render waits for both.
  render_->SetPresentationSinkId(1);
  EXPECT_TRUE(sched->scheduled().empty());
  render_->SetPresentationSize(640, 480);
  ASSERT_EQ(sched->scheduled().size(), 1u);
  const auto& intent = sched->scheduled().front().intent;
  EXPECT_EQ(intent.reason, EditorRenderReason::InitialFrame);
  EXPECT_EQ(intent.operation_id, 9u);
  EXPECT_EQ(intent.element_id, lifecycle_->identity().element_id);
  EXPECT_EQ(intent.image_id, lifecycle_->identity().image_id);
  EXPECT_EQ(intent.image_load_request_id, lifecycle_->active_image_load_request());
  EXPECT_EQ(intent.presentation_sink_id, 1u);
}

TEST_F(EditorSessionRenderControllerTest, QualityBaseAfterFirstFrameTargetsSameImage) {
  ASSERT_TRUE(lifecycle_->BeginAcquire(1, 2, false, nullptr, nullptr));
  ASSERT_TRUE(lifecycle_->AcquireGuards(nullptr));
  lifecycle_->MarkImageReady();
  render_->MarkImageAcquired();

  EditorRenderCommand command;
  command.reason = EditorRenderReason::InitialFrame;
  render_->RouteInitialRender(command, lifecycle_->identity(),
                              lifecycle_->active_image_load_request());

  // Drive first-frame to completion then presentation.
  auto*      sched         = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  const auto ff_request_id = sched->scheduled().front().request_id;
  coordinator_->NotifySchedulerCompleted(ff_request_id, true);

  // The QualityBase follow-up renders the same image and load request.
  ASSERT_GE(sched->scheduled().size(), 2u);
  const auto& first_intent = sched->scheduled().front().intent;
  const auto& qb_intent    = sched->scheduled().back().intent;
  EXPECT_EQ(qb_intent.frame_role, FrameRole::QualityBase);
  EXPECT_EQ(qb_intent.element_id, first_intent.element_id);
  EXPECT_EQ(qb_intent.image_id, first_intent.image_id);
  EXPECT_EQ(qb_intent.image_load_request_id, first_intent.image_load_request_id);
}

TEST_F(EditorSessionRenderControllerTest, StaleSessionGenerationResultDoesNotAdvanceFirstFrame) {
  ASSERT_TRUE(lifecycle_->BeginAcquire(1, 2, false, nullptr, nullptr));
  ASSERT_TRUE(lifecycle_->AcquireGuards(nullptr));
  lifecycle_->MarkImageReady();
  render_->MarkImageAcquired();

  EditorRenderCommand command;
  command.reason           = EditorRenderReason::InitialFrame;
  const auto         ff_id = render_->RouteInitialRender(command, lifecycle_->identity(),
                                                         lifecycle_->active_image_load_request());

  // Construct a render result referencing the stale identity.
  EditorRenderResult stale_result;
  stale_result.request_id                = ff_id;
  stale_result.kind                      = EditorRenderResultKind::FrameReady;
  stale_result.intent.image_load_request_id = ImageLoadRequestId{99};
  stale_result.intent.image_id           = lifecycle_->identity().image_id;
  stale_result.intent.element_id         = lifecycle_->identity().element_id;

  const auto accepted_before             = coordinator_->diagnostics().accepted_count;
  render_->NotifyRenderResult(stale_result, lifecycle_->identity(),
                              lifecycle_->active_image_load_request(),
                              EditorSessionState::Loading);
  EXPECT_TRUE(std::none_of(events_.begin(), events_.end(), [](const EditorRenderEvent& event) {
    return event.kind == EditorRenderEventKind::FirstFrameReady;
  }));
  EXPECT_EQ(coordinator_->diagnostics().accepted_count, accepted_before);
}

TEST_F(EditorSessionRenderControllerTest, SecondRouteInitialRenderReturnsRequestId) {
  ASSERT_TRUE(lifecycle_->BeginAcquire(1, 2, false, nullptr, nullptr));
  ASSERT_TRUE(lifecycle_->AcquireGuards(nullptr));
  lifecycle_->MarkImageReady();
  render_->MarkImageAcquired();

  // Route a first frame.
  EditorRenderCommand cmd1;
  cmd1.reason                 = EditorRenderReason::InitialFrame;
  const auto id1              = render_->RouteInitialRender(cmd1, lifecycle_->identity(),
                                                            lifecycle_->active_image_load_request());
  EXPECT_NE(id1, 0u);

  // Route a second render (e.g. undo/redo).
  EditorRenderCommand cmd2;
  cmd2.reason                 = EditorRenderReason::UndoRedo;
  const auto id2              = render_->RouteInitialRender(cmd2, lifecycle_->identity(),
                                                            lifecycle_->active_image_load_request());
  // Undo/redo should still submit a render, just not as a first-frame.
  EXPECT_NE(id2, 0u);
}

// The window is minimized while frames are rendering: the viewport sink refuses
// each frame with the presentation-suspended message. Restoring the window must
// render the current state again instead of leaving the refusals as failures.
auto SuspendedSinkMessage() -> std::string {
  return std::string(kPresentationSuspendedMessage) + "test viewport is minimized";
}

TEST_F(EditorSessionRenderControllerTest, FirstFrameRefusedWhileMinimizedRendersAgainOnRestore) {
  OpenImage();
  auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  ASSERT_NE(sched, nullptr);
  ASSERT_EQ(sched->scheduled().size(), 1u);

  render_->SetPresentationSuspended(true, lifecycle_->identity(),
                                    lifecycle_->active_image_load_request(), lifecycle_->state());
  coordinator_->NotifySchedulerCompleted(sched->scheduled().front().request_id, false,
                                         SuspendedSinkMessage());

  // A refusal is neither a render failure nor a reason to render while minimized.
  EXPECT_FALSE(std::any_of(events_.begin(), events_.end(), [](const EditorRenderEvent& event) {
    return event.kind == EditorRenderEventKind::RenderFailed;
  }));
  EXPECT_EQ(coordinator_->diagnostics().failed_count, 0u);
  EXPECT_TRUE(coordinator_->diagnostics().last_error.empty());
  EXPECT_EQ(sched->scheduled().size(), 1u);
  EXPECT_EQ(lifecycle_->state(), EditorSessionState::Loading);

  render_->SetPresentationSuspended(false, lifecycle_->identity(),
                                    lifecycle_->active_image_load_request(), lifecycle_->state());
  ASSERT_EQ(sched->scheduled().size(), 2u);
  const auto& retry = sched->scheduled().back();
  EXPECT_EQ(retry.intent.reason, EditorRenderReason::Retry);
  EXPECT_EQ(retry.intent.frame_role, FrameRole::InteractivePrimary);
  EXPECT_EQ(render_->first_frame_request_id(), retry.request_id);

  coordinator_->NotifySchedulerCompleted(retry.request_id, true);
  EXPECT_TRUE(std::any_of(events_.begin(), events_.end(), [](const EditorRenderEvent& event) {
    return event.kind == EditorRenderEventKind::FirstFrameReady;
  }));
  // The first frame then routes the QualityBase as on a normal open.
  ASSERT_EQ(sched->scheduled().size(), 3u);
  EXPECT_EQ(sched->scheduled().back().intent.frame_role, FrameRole::QualityBase);
}

TEST_F(EditorSessionRenderControllerTest,
       QualityBaseRefusedWhileMinimizedRendersAgainAndReleasesDeferredDetail) {
  OpenImage();
  auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  ASSERT_NE(sched, nullptr);
  coordinator_->NotifySchedulerCompleted(sched->scheduled().front().request_id, true);
  lifecycle_->MarkFirstFrameReady();
  ASSERT_EQ(sched->scheduled().size(), 2u);
  const auto quality_request_id = sched->scheduled().back().request_id;

  render_->SetPresentationSuspended(true, lifecycle_->identity(),
                                    lifecycle_->active_image_load_request(), lifecycle_->state());
  coordinator_->NotifySchedulerCompleted(quality_request_id, false, SuspendedSinkMessage());

  // A zoom while minimized waits for the QualityBase that was refused.
  EditorRenderCommand detail;
  detail.reason = EditorRenderReason::DetailRefresh;
  ViewportRenderRegion region{};
  region.x_          = 20;
  detail.view_region = region;
  EXPECT_EQ(render_
                ->RouteViewChange(detail, lifecycle_->identity(),
                                  lifecycle_->active_image_load_request(),
                                  EditorSessionState::Interactive)
                .kind,
            EditorRenderEventKind::RenderReused);
  EXPECT_EQ(sched->scheduled().size(), 2u);

  render_->SetPresentationSuspended(false, lifecycle_->identity(),
                                    lifecycle_->active_image_load_request(), lifecycle_->state());
  ASSERT_EQ(sched->scheduled().size(), 3u);
  const auto& refresh = sched->scheduled().back();
  EXPECT_EQ(refresh.intent.frame_role, FrameRole::QualityBase);
  EXPECT_EQ(refresh.intent.operation_id, 0u);

  // The new QualityBase unblocks the zoomed detail patch.
  coordinator_->NotifySchedulerCompleted(refresh.request_id, true);
  ASSERT_EQ(sched->scheduled().size(), 4u);
  const auto& detail_intent = sched->scheduled().back().intent;
  EXPECT_EQ(detail_intent.frame_role, FrameRole::DetailPatch);
  ASSERT_TRUE(detail_intent.view_region.has_value());
  EXPECT_EQ(detail_intent.view_region->x_, 20);
}

TEST_F(EditorSessionRenderControllerTest, DetailRefusedWhileMinimizedRoutesOnlyTheDetailOnRestore) {
  OpenImage();
  PresentFirstFrame();
  lifecycle_->MarkFirstFrameReady();
  auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  ASSERT_NE(sched, nullptr);

  EditorRenderCommand detail;
  detail.reason = EditorRenderReason::DetailRefresh;
  ViewportRenderRegion region{};
  region.x_          = 33;
  detail.view_region = region;
  ASSERT_EQ(render_
                ->RouteViewChange(detail, lifecycle_->identity(),
                                  lifecycle_->active_image_load_request(),
                                  EditorSessionState::Interactive)
                .kind,
            EditorRenderEventKind::RenderRouted);
  const auto detail_request_id = sched->scheduled().back().request_id;

  render_->SetPresentationSuspended(true, lifecycle_->identity(),
                                    lifecycle_->active_image_load_request(), lifecycle_->state());
  coordinator_->NotifySchedulerCompleted(detail_request_id, false, SuspendedSinkMessage());
  const auto scheduled_before_restore = sched->scheduled().size();

  render_->SetPresentationSuspended(false, lifecycle_->identity(),
                                    lifecycle_->active_image_load_request(), lifecycle_->state());
  ASSERT_EQ(sched->scheduled().size(), scheduled_before_restore + 1u);
  const auto& routed = sched->scheduled().back().intent;
  EXPECT_EQ(routed.frame_role, FrameRole::DetailPatch);
  ASSERT_TRUE(routed.view_region.has_value());
  EXPECT_EQ(routed.view_region->x_, 33);
}

TEST_F(EditorSessionRenderControllerTest, RefusalThatArrivesAfterRestoreRoutesOneRefresh) {
  OpenImage();
  PresentFirstFrame();
  lifecycle_->MarkFirstFrameReady();
  auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  ASSERT_NE(sched, nullptr);

  // The window is restored before the refusal of a frame reaches the owner.
  render_->SetPresentationSuspended(true, lifecycle_->identity(),
                                    lifecycle_->active_image_load_request(), lifecycle_->state());
  render_->SetPresentationSuspended(false, lifecycle_->identity(),
                                    lifecycle_->active_image_load_request(), lifecycle_->state());
  EditorRenderCommand settled;
  settled.reason = EditorRenderReason::SettledAdjustment;
  const auto edit_request_id =
      render_->RouteInitialRender(settled, lifecycle_->identity(),
                                  lifecycle_->active_image_load_request());
  ASSERT_NE(edit_request_id, 0u);
  const auto scheduled_before = sched->scheduled().size();

  coordinator_->NotifySchedulerCompleted(edit_request_id, false, SuspendedSinkMessage());
  ASSERT_EQ(sched->scheduled().size(), scheduled_before + 1u);
  const auto refresh_request_id = sched->scheduled().back().request_id;

  // A viewport that keeps refusing without a new resume must not loop.
  coordinator_->NotifySchedulerCompleted(refresh_request_id, false, SuspendedSinkMessage());
  EXPECT_EQ(sched->scheduled().size(), scheduled_before + 1u);
}

auto ExportRefusalMessage() -> std::string {
  return std::string(kPresentationSuspendedMessage) + "an export is running";
}

TEST_F(EditorSessionRenderControllerTest, GeometryEditRefusedDuringExportResumesInTheEditingView) {
  OpenImage();
  PresentFirstFrame();
  lifecycle_->MarkFirstFrameReady();
  auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  ASSERT_NE(sched, nullptr);

  render_->SetGeometryOverlayActive(true);
  render_->SetSuspendedForGpuRelease(true, lifecycle_->identity(),
                                     lifecycle_->active_image_load_request(), lifecycle_->state());
  EXPECT_TRUE(render_->suspended_for_gpu_release());
  EditorRenderCommand settled;
  settled.reason = EditorRenderReason::SettledAdjustment;
  const auto edit_request_id =
      render_->RouteInitialRender(settled, lifecycle_->identity(),
                                  lifecycle_->active_image_load_request());
  ASSERT_NE(edit_request_id, 0u);
  const auto scheduled_before = sched->scheduled().size();

  // The port refused the frame because the export holds the GPU: no failure, no render until
  // the export ends.
  coordinator_->NotifySchedulerCompleted(edit_request_id, false, ExportRefusalMessage());
  EXPECT_EQ(sched->scheduled().size(), scheduled_before);
  EXPECT_EQ(coordinator_->diagnostics().failed_count, 0u);
  EXPECT_FALSE(std::any_of(events_.begin(), events_.end(), [](const EditorRenderEvent& event) {
    return event.kind == EditorRenderEventKind::RenderFailed;
  }));

  render_->SetSuspendedForGpuRelease(false, lifecycle_->identity(),
                                     lifecycle_->active_image_load_request(), lifecycle_->state());
  EXPECT_FALSE(render_->suspended_for_gpu_release());
  ASSERT_EQ(sched->scheduled().size(), scheduled_before + 1u);
  EXPECT_EQ(sched->scheduled().back().intent.frame_role, FrameRole::QualityBase);
  EXPECT_TRUE(sched->scheduled().back().intent.geometry_overlay_only);
}

TEST_F(EditorSessionRenderControllerTest, ExportEndWhileMinimizedWaitsForTheRestoreToRender) {
  OpenImage();
  PresentFirstFrame();
  lifecycle_->MarkFirstFrameReady();
  auto* sched = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
  ASSERT_NE(sched, nullptr);

  render_->SetPresentationSuspended(true, lifecycle_->identity(),
                                    lifecycle_->active_image_load_request(), lifecycle_->state());
  render_->SetSuspendedForGpuRelease(true, lifecycle_->identity(),
                                     lifecycle_->active_image_load_request(), lifecycle_->state());
  EditorRenderCommand settled;
  settled.reason = EditorRenderReason::SettledAdjustment;
  const auto edit_request_id =
      render_->RouteInitialRender(settled, lifecycle_->identity(),
                                  lifecycle_->active_image_load_request());
  ASSERT_NE(edit_request_id, 0u);
  coordinator_->NotifySchedulerCompleted(edit_request_id, false, ExportRefusalMessage());
  const auto scheduled_before = sched->scheduled().size();

  // The export ended, but the window is still minimized: the viewport would refuse the frame.
  render_->SetSuspendedForGpuRelease(false, lifecycle_->identity(),
                                     lifecycle_->active_image_load_request(), lifecycle_->state());
  EXPECT_EQ(sched->scheduled().size(), scheduled_before);

  render_->SetPresentationSuspended(false, lifecycle_->identity(),
                                    lifecycle_->active_image_load_request(), lifecycle_->state());
  ASSERT_EQ(sched->scheduled().size(), scheduled_before + 1u);
  EXPECT_EQ(sched->scheduled().back().intent.frame_role, FrameRole::QualityBase);
}

// #1489: a region of the working document in a presentation target other than the editor target.
class EditorSessionDetailRegionTest : public EditorSessionRenderControllerTest {
 protected:
  static constexpr PresentationSinkId kRegionTarget = 9;

  void SetUp() override {
    EditorSessionRenderControllerTest::SetUp();
    OpenImage();
    PresentFirstFrame();
    lifecycle_->MarkFirstFrameReady();
    sched_ = dynamic_cast<EditorSessionBootstrapSchedulerPort*>(scheduler_.get());
    ASSERT_NE(sched_, nullptr);
  }

  static auto Region(int x) -> ViewportRenderRegion {
    ViewportRenderRegion region{};
    region.x_                = x;
    region.y_                = 0;
    region.scale_x_          = 0.25f;
    region.scale_y_          = 0.25f;
    region.reference_width_  = 6000;
    region.reference_height_ = 4000;
    region.target_width_     = 320;
    region.target_height_    = 240;
    return region;
  }

  auto Show(PresentationSinkId target, int x) -> EditorRenderEvent {
    return render_->ShowDetailRegion(target, Region(x), lifecycle_->identity(),
                                     lifecycle_->active_image_load_request(),
                                     EditorSessionState::Interactive);
  }

  auto RouteEdit(EditorRenderReason reason) -> std::uint64_t {
    return render_->RouteInitialRender(MakeCommand(reason), lifecycle_->identity(),
                                       lifecycle_->active_image_load_request());
  }

  /// The requests that the scheduler got for @p target, oldest first.
  auto ScheduledFor(PresentationSinkId target) const -> std::vector<EditorRenderRequest> {
    std::vector<EditorRenderRequest> requests;
    for (const auto& request : sched_->scheduled()) {
      if (request.intent.region_target == target) {
        requests.push_back(request);
      }
    }
    return requests;
  }

  /// Complete the render in flight until none is left. No edit waits, as the session reports
  /// after a frame when its input queue is empty.
  void CompleteAll() {
    while (coordinator_->has_inflight()) {
      coordinator_->NotifySchedulerCompleted(coordinator_->last_scheduled_request_id(), true);
      render_->ReleaseRegionHold();
    }
  }

  EditorSessionBootstrapSchedulerPort* sched_ = nullptr;
};

TEST_F(EditorSessionDetailRegionTest, RegionRendersWhileTheQualityBaseOfTheEditorTargetWaits) {
  // The settled edit is in flight: a Detail patch of the editor target would wait for it.
  const auto edit_request = RouteEdit(EditorRenderReason::SettledAdjustment);
  ASSERT_NE(edit_request, 0u);

  const auto event = Show(kRegionTarget, 100);
  ASSERT_EQ(event.kind, EditorRenderEventKind::RenderRouted);
  EXPECT_NE(event.request_id, 0u);

  coordinator_->NotifySchedulerCompleted(edit_request, true);
  const auto regions = ScheduledFor(kRegionTarget);
  ASSERT_EQ(regions.size(), 1u);
  const auto& intent = regions.front().intent;
  EXPECT_EQ(regions.front().request_id, event.request_id);
  EXPECT_EQ(intent.presentation_sink_id, 1u);
  EXPECT_EQ(intent.frame_role, FrameRole::DetailPatch);
  EXPECT_EQ(intent.quality, EditorRenderQuality::Detail);
  EXPECT_EQ(intent.operation_id, 0u);
  ASSERT_TRUE(intent.view_region.has_value());
  EXPECT_EQ(intent.view_region->x_, 100);
  EXPECT_EQ(intent.requested_width, 320);
  EXPECT_EQ(intent.requested_height, 240);
}

TEST_F(EditorSessionDetailRegionTest, EachDocumentRenderRendersTheRegionAgainAndTheLastOneToo) {
  ASSERT_EQ(Show(kRegionTarget, 100).kind, EditorRenderEventKind::RenderRouted);
  CompleteAll();
  ASSERT_EQ(ScheduledFor(kRegionTarget).size(), 1u);

  ASSERT_NE(RouteEdit(EditorRenderReason::InteractiveAdjustment), 0u);
  CompleteAll();
  EXPECT_EQ(ScheduledFor(kRegionTarget).size(), 2u);

  // The release of the slider: the region of the settled document is the last request.
  ASSERT_NE(RouteEdit(EditorRenderReason::SettledAdjustment), 0u);
  CompleteAll();
  EXPECT_EQ(ScheduledFor(kRegionTarget).size(), 3u);
  EXPECT_EQ(sched_->scheduled().back().intent.region_target, kRegionTarget);
}

TEST_F(EditorSessionDetailRegionTest, DocumentRenderNamesTheRegionRequestsThatShowItsEdit) {
  ASSERT_EQ(Show(kRegionTarget, 100).kind, EditorRenderEventKind::RenderRouted);
  ASSERT_EQ(Show(kRegionTarget + 1, 300).kind, EditorRenderEventKind::RenderRouted);
  CompleteAll();
  // A shown region is no edit.
  EXPECT_TRUE(render_->TakeRoutedRegionRequests().empty());

  const auto edit_request = RouteEdit(EditorRenderReason::InteractiveAdjustment);
  ASSERT_NE(edit_request, 0u);
  const auto routed = render_->TakeRoutedRegionRequests();
  ASSERT_EQ(routed.size(), 2u);
  EXPECT_GT(routed[0], edit_request);
  EXPECT_GT(routed[1], routed[0]);
  EXPECT_TRUE(render_->TakeRoutedRegionRequests().empty());

  CompleteAll();
  const auto first  = ScheduledFor(kRegionTarget);
  const auto second = ScheduledFor(kRegionTarget + 1);
  EXPECT_EQ(first.back().request_id, routed[0]);
  EXPECT_EQ(second.back().request_id, routed[1]);
}

TEST_F(EditorSessionDetailRegionTest, ViewChangeOfTheEditorTargetRendersNoRegion) {
  ASSERT_EQ(Show(kRegionTarget, 100).kind, EditorRenderEventKind::RenderRouted);
  CompleteAll();

  EditorRenderCommand command;
  command.reason      = EditorRenderReason::DetailRefresh;
  command.view_region = Region(5);
  (void)render_->RouteViewChange(command, lifecycle_->identity(),
                                 lifecycle_->active_image_load_request(),
                                 EditorSessionState::Interactive);
  CompleteAll();
  EXPECT_EQ(ScheduledFor(kRegionTarget).size(), 1u);
}

TEST_F(EditorSessionDetailRegionTest, MovedRegionReplacesTheRegionOfItsTargetOnly) {
  const auto running = RouteEdit(EditorRenderReason::SettledAdjustment);
  ASSERT_NE(running, 0u);
  ASSERT_EQ(Show(kRegionTarget, 100).kind, EditorRenderEventKind::RenderRouted);
  ASSERT_EQ(Show(kRegionTarget + 1, 300).kind, EditorRenderEventKind::RenderRouted);
  ASSERT_EQ(Show(kRegionTarget, 200).kind, EditorRenderEventKind::RenderRouted);
  EXPECT_EQ(render_->detail_region_count(), 2u);

  CompleteAll();
  const auto moved = ScheduledFor(kRegionTarget);
  ASSERT_EQ(moved.size(), 1u);
  EXPECT_EQ(moved.front().intent.view_region->x_, 200);
  const auto other = ScheduledFor(kRegionTarget + 1);
  ASSERT_EQ(other.size(), 1u);
  EXPECT_EQ(other.front().intent.view_region->x_, 300);
}

TEST_F(EditorSessionDetailRegionTest, FailedRegionFrameKeepsItsErrorAwayFromTheEditorTarget) {
  const auto event = Show(kRegionTarget, 100);
  ASSERT_EQ(event.kind, EditorRenderEventKind::RenderRouted);
  coordinator_->NotifySchedulerCompleted(event.request_id, false,
                                         "vkQueueSubmit failed: VK_ERROR_DEVICE_LOST (-4)");
  EXPECT_EQ(render_->detail_region_error(kRegionTarget),
            "vkQueueSubmit failed: VK_ERROR_DEVICE_LOST (-4)");
  EXPECT_FALSE(render_->render_error().has_value());

  // An error of the editor target stays when a frame of the region is ready.
  const auto edit_request = RouteEdit(EditorRenderReason::SettledAdjustment);
  coordinator_->NotifySchedulerCompleted(edit_request, false,
                                         "vkQueueSubmit failed: VK_ERROR_DEVICE_LOST (-4)");
  ASSERT_TRUE(render_->render_error().has_value());
  ASSERT_TRUE(coordinator_->has_inflight());
  ASSERT_EQ(sched_->scheduled().back().intent.region_target, kRegionTarget);
  coordinator_->NotifySchedulerCompleted(coordinator_->last_scheduled_request_id(), true);
  EXPECT_TRUE(render_->detail_region_error(kRegionTarget).empty());
  EXPECT_TRUE(render_->render_error().has_value());
}

TEST_F(EditorSessionDetailRegionTest, ClosedRegionCancelsItsRenderAndGetsNoneAfterTheNextEdit) {
  const auto event = Show(kRegionTarget, 100);
  ASSERT_EQ(event.kind, EditorRenderEventKind::RenderRouted);
  ASSERT_TRUE(coordinator_->has_inflight());

  render_->CloseDetailRegion(kRegionTarget);
  EXPECT_EQ(render_->detail_region_count(), 0u);
  EXPECT_EQ(sched_->cancelled().size(), 1u);
  coordinator_->NotifySchedulerCompleted(event.request_id, false, "cancelled");

  ASSERT_NE(RouteEdit(EditorRenderReason::SettledAdjustment), 0u);
  CompleteAll();
  EXPECT_EQ(ScheduledFor(kRegionTarget).size(), 1u);
}

TEST_F(EditorSessionDetailRegionTest, LoadOfAnotherImageForgetsTheRegionTargets) {
  ASSERT_EQ(Show(kRegionTarget, 100).kind, EditorRenderEventKind::RenderRouted);
  CompleteAll();

  render_->ResetForNewImage();
  EXPECT_EQ(render_->detail_region_count(), 0u);
}

TEST_F(EditorSessionDetailRegionTest, EditorTargetIsRefusedAsARegionTarget) {
  const auto event = Show(1, 100);
  EXPECT_EQ(event.kind, EditorRenderEventKind::RenderRejected);
  EXPECT_EQ(render_->detail_region_count(), 0u);
}

TEST_F(EditorSessionDetailRegionTest, RegionRefusedDuringAGpuReleaseRendersWhenTheReleaseEnds) {
  render_->SetSuspendedForGpuRelease(true, lifecycle_->identity(),
                                     lifecycle_->active_image_load_request(), lifecycle_->state());
  const auto event = Show(kRegionTarget, 100);
  ASSERT_EQ(event.kind, EditorRenderEventKind::RenderRouted);
  coordinator_->NotifySchedulerCompleted(event.request_id, false, ExportRefusalMessage());
  EXPECT_TRUE(render_->detail_region_error(kRegionTarget).empty());
  ASSERT_EQ(ScheduledFor(kRegionTarget).size(), 1u);

  render_->SetSuspendedForGpuRelease(false, lifecycle_->identity(),
                                     lifecycle_->active_image_load_request(),
                                     EditorSessionState::Interactive);
  CompleteAll();
  EXPECT_EQ(ScheduledFor(kRegionTarget).size(), 2u);
}

}  // namespace
}  // namespace alcedo
