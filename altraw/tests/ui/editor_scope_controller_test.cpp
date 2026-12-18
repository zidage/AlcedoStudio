//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/editor_scope_controller.hpp"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QEventLoop>
#include <QThread>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "edit/scope/final_display_frame_tap.hpp"

namespace altraw::ui::test {
namespace {

class RecordingScopeAnalyzer final : public IScopeAnalyzer {
 public:
  void SubmitFrame(const FinalDisplayFrameView& frame, const ScopeRequest& request) override {
    submitted_frames.push_back(frame);
    if (on_submit) {
      on_submit(frame, request);
    }
  }

  auto GetLatestOutput() -> ScopeOutputSet override { return latest_output; }

  void ResizeResources(const ScopeRequest&) override { ++resize_count; }

  void ReleaseResources() override { ++release_count; }

  std::vector<FinalDisplayFrameView>                                     submitted_frames;
  ScopeOutputSet                                                         latest_output{};
  std::function<void(const FinalDisplayFrameView&, const ScopeRequest&)> on_submit;
  int                                                                    resize_count  = 0;
  int                                                                    release_count = 0;
};

class RecordingSink final : public IFrameSink {
 public:
  void EnsureSize(int width, int height) override {
    width_  = width;
    height_ = height;
  }

  auto MapResourceForWrite(FrameMemoryDomain) -> FrameWriteMapping override { return {}; }
  void UnmapResource() override {}
  void NotifyFrameReady(const FrameCompletionSubmission&) override {}
  void BindFrameSubmission(const FrameCompletionSubmission& submission) override {
    last_metadata = submission.metadata;
    ++metadata_count;
  }

  int GetWidth() const override { return width_; }
  int GetHeight() const override { return height_; }

  FramePreviewMetadata last_metadata{};
  int                  metadata_count = 0;

 private:
  int width_  = 0;
  int height_ = 0;
};

class DeferredRecordingScopeAnalyzer final : public IScopeAnalyzer {
 public:
  void SubmitFrame(const FinalDisplayFrameView&, const ScopeRequest&) override {
    submitted_count.fetch_add(1, std::memory_order_relaxed);
  }

  auto            GetLatestOutput() -> ScopeOutputSet override { return {}; }

  void            ResizeResources(const ScopeRequest&) override {}
  void            ReleaseResources() override {}

  std::atomic_int submitted_count = 0;
};

auto MakeFrame() -> FinalDisplayFrameView {
  FinalDisplayFrameView frame;
  frame.image.backend   = GpuBackend::Vulkan;
  frame.image.resource  = std::make_shared<int>(1);
  frame.image.width     = 4;
  frame.image.height    = 4;
  frame.image.row_bytes = 4U * sizeof(float) * 4U;
  frame.width           = 4;
  frame.height          = 4;
  return frame;
}

// Stages a distinct analyzer-owned frame so tests can prove the deferred
// SubmitFrame analyzes the staged frame, not the pipeline's reused source.
class StagingRecordingAnalyzer final : public IScopeAnalyzer {
 public:
  auto StageFrame(const FinalDisplayFrameView& frame, const ScopeRequest&)
      -> FinalDisplayFrameView override {
    std::lock_guard<std::mutex> lock(mutex_);
    staged_inputs_.push_back(frame);
    FinalDisplayFrameView staged = frame;
    staged.image.resource        = std::make_shared<int>(2);  // owned marker
    staged.ready_signal.resource = std::make_shared<int>(2);
    return staged;
  }

  void SubmitFrame(const FinalDisplayFrameView& frame, const ScopeRequest&) override {
    std::lock_guard<std::mutex> lock(mutex_);
    submitted_frames_.push_back(frame);
  }

  auto               GetLatestOutput() -> ScopeOutputSet override { return {}; }
  void               ResizeResources(const ScopeRequest&) override {}
  void               ReleaseResources() override { ++release_count_; }

  [[nodiscard]] auto release_count() const -> int { return release_count_.load(); }
  [[nodiscard]] auto staged_inputs() const -> std::vector<FinalDisplayFrameView> {
    std::lock_guard<std::mutex> lock(mutex_);
    return staged_inputs_;
  }
  [[nodiscard]] auto submitted_frames() const -> std::vector<FinalDisplayFrameView> {
    std::lock_guard<std::mutex> lock(mutex_);
    return submitted_frames_;
  }

 private:
  mutable std::mutex                 mutex_;
  std::vector<FinalDisplayFrameView> staged_inputs_;
  std::vector<FinalDisplayFrameView> submitted_frames_;
  std::atomic<int>                   release_count_{0};
};

// SubmitFrame blocks until Release() so a session-exit drain test can prove
// Shutdown waits for the in-flight scope worker before the pipeline releases.
class BlockingSubmitAnalyzer final : public IScopeAnalyzer {
 public:
  void SubmitFrame(const FinalDisplayFrameView&, const ScopeRequest&) override {
    submit_started_.store(true, std::memory_order_release);
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [&] { return release_.load(std::memory_order_acquire); });
    submitted_done_.store(true, std::memory_order_release);
  }
  auto GetLatestOutput() -> ScopeOutputSet override { return {}; }
  void ResizeResources(const ScopeRequest&) override {}
  void ReleaseResources() override {}

  void Release() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      release_.store(true, std::memory_order_release);
    }
    cv_.notify_all();
  }
  [[nodiscard]] auto submit_started() const -> bool {
    return submit_started_.load(std::memory_order_acquire);
  }
  [[nodiscard]] auto submitted_done() const -> bool {
    return submitted_done_.load(std::memory_order_acquire);
  }

 private:
  std::mutex              mutex_;
  std::condition_variable cv_;
  std::atomic_bool        release_{false};
  std::atomic_bool        submit_started_{false};
  std::atomic_bool        submitted_done_{false};
};

// Records the collect/submit call order and the generation each call produced
// or consumed, so a test can prove the controller collects a completed result
// before submitting the next frame (1-tick pipeline, no dropped results).
class SequencedAnalyzer final : public IScopeAnalyzer {
 public:
  void SubmitFrame(const FinalDisplayFrameView& frame, const ScopeRequest&) override {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_output_.generation         = ++next_gen_;
    pending_output_.image_identity     = frame.image_identity;
    pending_output_.session_epoch   = frame.session_epoch;
    pending_output_.display_generation = frame.display_generation;
    call_log_.push_back("submit");
    submitted_gens_.push_back(pending_output_.generation);
  }

  auto GetLatestOutput() -> ScopeOutputSet override {
    std::lock_guard<std::mutex> lock(mutex_);
    call_log_.push_back("collect");
    collected_gens_.push_back(pending_output_.generation);
    return pending_output_;
  }

  void               ResizeResources(const ScopeRequest&) override {}
  void               ReleaseResources() override {}

  [[nodiscard]] auto call_log() const -> std::vector<std::string> {
    std::lock_guard<std::mutex> lock(mutex_);
    return call_log_;
  }
  [[nodiscard]] auto collected_gens() const -> std::vector<std::uint64_t> {
    std::lock_guard<std::mutex> lock(mutex_);
    return collected_gens_;
  }
  [[nodiscard]] auto submitted_gens() const -> std::vector<std::uint64_t> {
    std::lock_guard<std::mutex> lock(mutex_);
    return submitted_gens_;
  }

 private:
  mutable std::mutex         mutex_;
  ScopeOutputSet             pending_output_{};
  std::uint64_t              next_gen_ = 0;
  std::vector<std::string>   call_log_;
  std::vector<std::uint64_t> collected_gens_;
  std::vector<std::uint64_t> submitted_gens_;
};

auto MarkerValue(const std::shared_ptr<void>& resource) -> int {
  return *std::static_pointer_cast<int>(resource);
}

auto MakeValidSnapshot(std::uint64_t generation, std::uint64_t image_identity,
                       std::uint64_t session_epoch, std::uint64_t display_generation)
    -> altraw::ScopeRenderSnapshot {
  altraw::ScopeRenderSnapshot snapshot;
  snapshot.generation         = generation;
  snapshot.image_identity     = image_identity;
  snapshot.session_epoch   = session_epoch;
  snapshot.display_generation = display_generation;
  snapshot.histogram.bins     = 4;
  snapshot.histogram.rgb      = {0.10f, 0.25f, 0.50f, 0.75f};
  snapshot.histogram.valid    = true;
  return snapshot;
}

}  // namespace

TEST(EditorScopeControllerTest,
     FinalDisplayFrameTapStampsImageAndDisplayGenerationsBeforeAnalyzerSubmission) {
  auto                     analyzer = std::make_shared<RecordingScopeAnalyzer>();
  RecordingSink            downstream;
  FinalDisplayFrameTapSink tap(&downstream, analyzer);

  tap.SetFrameIdentity(91, 7);
  tap.SetScopeActive(true);
  FramePreviewMetadata metadata;
  metadata.preview_generation = 23;
  metadata.presentation_request_id = 249;
  metadata.frame_role              = FrameRole::DetailPatch;
  metadata.image_identity     = 91;
  metadata.session_epoch   = 7;
  tap.BindFrameSubmission({metadata, FramePresentationMode::ViewportTransformed});
  tap.SubmitFinalDisplayFrame(MakeFrame());

  ASSERT_EQ(analyzer->submitted_frames.size(), 1U);
  const auto& submitted = analyzer->submitted_frames.front();
  EXPECT_EQ(submitted.image_identity, 91U);
  EXPECT_EQ(submitted.session_epoch, 7U);
  EXPECT_EQ(submitted.display_generation, 249U);
  EXPECT_EQ(submitted.frame_id, 249U);
  EXPECT_EQ(downstream.metadata_count, 1);
  EXPECT_EQ(downstream.last_metadata.image_identity, 91U);
  EXPECT_EQ(downstream.last_metadata.session_epoch, 7U);
  EXPECT_EQ(downstream.last_metadata.presentation_request_id, 249U);
  EXPECT_EQ(downstream.last_metadata.frame_role, FrameRole::DetailPatch);
  EXPECT_TRUE(downstream.last_metadata.scope_update_allowed);
}

TEST(EditorScopeControllerTest, ViewOnlyFrameKeepsTheLastContentFrameForScope) {
  auto                     analyzer = std::make_shared<RecordingScopeAnalyzer>();
  FinalDisplayFrameTapSink tap(nullptr, analyzer);
  tap.SetFrameIdentity(18, 4);
  tap.SetScopeActive(true);

  FramePreviewMetadata content_metadata;
  content_metadata.preview_generation = 10;
  content_metadata.image_identity     = 18;
  content_metadata.session_epoch   = 4;
  tap.BindFrameSubmission({content_metadata, FramePresentationMode::FullFrame});
  tap.SubmitFinalDisplayFrame(MakeFrame());
  ASSERT_EQ(analyzer->submitted_frames.size(), 1U);

  FramePreviewMetadata view_metadata = content_metadata;
  view_metadata.preview_generation   = 11;
  view_metadata.scope_update_allowed = false;
  tap.BindFrameSubmission({view_metadata, FramePresentationMode::FullFrame});
  tap.SubmitFinalDisplayFrame(MakeFrame());

  EXPECT_EQ(tap.GetCurrentDisplayFrameView().display_generation, 11U);
  EXPECT_EQ(tap.GetCurrentScopeFrameView().display_generation, 10U);
  EXPECT_EQ(analyzer->submitted_frames.size(), 1U);

  ASSERT_TRUE(tap.SubmitCurrentDisplayFrameToScope());
  ASSERT_EQ(analyzer->submitted_frames.size(), 2U);
  EXPECT_EQ(analyzer->submitted_frames.back().display_generation, 10U);
}

TEST(EditorScopeControllerTest, SwitchingPlotRetainsAndResubmitsTheStagedFullFrame) {
  auto                     analyzer = std::make_shared<RecordingScopeAnalyzer>();
  FinalDisplayFrameTapSink tap(nullptr, analyzer);
  tap.SetFrameIdentity(18, 4);
  tap.SetScopeAnalysisDeferred(true);
  tap.SetScopeActive(true);

  ScopeRequest histogram_request;
  histogram_request.enabled_mask    = static_cast<uint32_t>(ScopeType::Histogram);
  histogram_request.waveform_width  = 320;
  histogram_request.waveform_height = 160;
  tap.SetScopeRequest(histogram_request);
  EXPECT_EQ(analyzer->resize_count, 1);

  FramePreviewMetadata metadata;
  metadata.preview_generation = 10;
  metadata.image_identity     = 18;
  metadata.session_epoch   = 4;
  tap.BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
  tap.SubmitFinalDisplayFrame(MakeFrame());
  ASSERT_TRUE(tap.GetCurrentScopeFrameView());

  ScopeRequest waveform_request = histogram_request;
  waveform_request.enabled_mask = static_cast<uint32_t>(ScopeType::Waveform);
  tap.SetScopeRequest(waveform_request);

  // enabled_mask changes dispatch only; destroying backend slots here would
  // invalidate the cached staged frame and leave the newly selected plot blank.
  EXPECT_EQ(analyzer->resize_count, 1);
  ASSERT_TRUE(tap.SubmitCurrentDisplayFrameToScope());
  ASSERT_EQ(analyzer->submitted_frames.size(), 1U);
  EXPECT_EQ(analyzer->submitted_frames.back().display_generation, 10U);
}

TEST(EditorScopeControllerTest, HiddenScopeStopsAnalysisAndResumesWithTheMostRecentDisplayFrame) {
  auto                     analyzer = std::make_shared<RecordingScopeAnalyzer>();
  FinalDisplayFrameTapSink tap(nullptr, analyzer);
  tap.SetFrameIdentity(18, 4);
  tap.SetScopeActive(true);

  FramePreviewMetadata first_metadata;
  first_metadata.preview_generation = 10;
  first_metadata.image_identity     = 18;
  first_metadata.session_epoch   = 4;
  tap.BindFrameSubmission({first_metadata, FramePresentationMode::FullFrame});
  tap.SubmitFinalDisplayFrame(MakeFrame());
  ASSERT_EQ(analyzer->submitted_frames.size(), 1U);

  tap.SetScopeActive(false);
  FramePreviewMetadata hidden_metadata = first_metadata;
  hidden_metadata.preview_generation   = 11;
  tap.BindFrameSubmission({hidden_metadata, FramePresentationMode::FullFrame});
  tap.SubmitFinalDisplayFrame(MakeFrame());
  EXPECT_EQ(analyzer->submitted_frames.size(), 1U);
  EXPECT_EQ(analyzer->release_count, 0);

  tap.SetScopeActive(true);
  ASSERT_EQ(analyzer->submitted_frames.size(), 2U);
  EXPECT_EQ(analyzer->submitted_frames.back().display_generation, 11U);
}

TEST(EditorScopeControllerTest, ImageIdentityChangeDropsPendingFrameMetadata) {
  auto                     analyzer = std::make_shared<RecordingScopeAnalyzer>();
  FinalDisplayFrameTapSink tap(nullptr, analyzer);
  tap.SetFrameIdentity(18, 4);
  tap.SetScopeActive(true);

  FramePreviewMetadata stale_metadata;
  stale_metadata.preview_generation = 10;
  stale_metadata.image_identity     = 18;
  stale_metadata.session_epoch   = 4;
  tap.BindFrameSubmission({stale_metadata, FramePresentationMode::FullFrame});

  tap.SetFrameIdentity(27, 5);
  tap.SubmitFinalDisplayFrame(MakeFrame());

  ASSERT_EQ(analyzer->submitted_frames.size(), 1U);
  const auto& submitted = analyzer->submitted_frames.front();
  EXPECT_EQ(submitted.image_identity, 27U);
  EXPECT_EQ(submitted.session_epoch, 5U);
  EXPECT_EQ(submitted.display_generation, 0U);
}

TEST(EditorScopeControllerTest, VisualInactivityStopsPollingWithoutReleasingAnalyzerResources) {
  auto                  analyzer = std::make_shared<RecordingScopeAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);

  auto* timer = controller.findChild<QTimer*>();
  ASSERT_NE(timer, nullptr);
  controller.set_visual_active(true);
  EXPECT_TRUE(timer->isActive());
  controller.set_visual_active(false);
  EXPECT_FALSE(timer->isActive());
  EXPECT_EQ(analyzer->release_count, 0);
}

// The session closes an image with SetImageIdentity(0, 0) and Shutdown(). The
// panel stays shown, so polling resumes at the next image without a new write
// of visualActive.
TEST(EditorScopeControllerTest, ClosedImageKeepsThePanelValueAndTheNextImageResumesPolling) {
  auto                  analyzer = std::make_shared<RecordingScopeAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);

  auto* timer = controller.findChild<QTimer*>();
  ASSERT_NE(timer, nullptr);
  ASSERT_TRUE(timer->isActive());

  controller.SetImageIdentity(0, 0);
  controller.Shutdown();
  EXPECT_TRUE(controller.visual_active());
  EXPECT_FALSE(timer->isActive());

  controller.SetImageIdentity(43, 4);
  EXPECT_TRUE(controller.visual_active());
  EXPECT_TRUE(timer->isActive());
}

TEST(EditorScopeControllerTest, UnifiedScopeSubmissionIsDeferredUntilPolling) {
  auto                  analyzer = std::make_shared<DeferredRecordingScopeAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);

  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  FramePreviewMetadata metadata;
  metadata.preview_generation = 30;
  metadata.image_identity     = 42;
  metadata.session_epoch   = 3;
  tap->BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
  tap->SubmitFinalDisplayFrame(MakeFrame());
  EXPECT_EQ(analyzer->submitted_count.load(std::memory_order_relaxed), 0);

  for (int attempt = 0;
       attempt < 40 && analyzer->submitted_count.load(std::memory_order_relaxed) == 0; ++attempt) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    QThread::msleep(5);
  }

  EXPECT_EQ(analyzer->submitted_count.load(std::memory_order_relaxed), 1);
  controller.set_visual_active(false);
}

TEST(EditorScopeControllerTest, PriorImageOutputIsRejectedAfterSessionIdentityChanges) {
  auto                  analyzer = std::make_shared<RecordingScopeAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);

  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  FramePreviewMetadata metadata;
  metadata.preview_generation = 30;
  metadata.image_identity     = 42;
  metadata.session_epoch   = 3;
  tap->BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
  tap->SubmitFinalDisplayFrame(MakeFrame());

  analyzer->latest_output.generation         = 9;
  analyzer->latest_output.image_identity     = 42;
  analyzer->latest_output.session_epoch   = 3;
  analyzer->latest_output.display_generation = 30;
  controller.SetImageIdentity(99, 4);
  EXPECT_FALSE(controller.refreshSnapshot());
  EXPECT_FALSE(controller.has_snapshot());
  EXPECT_EQ(controller.image_identity(), 99U);
  EXPECT_EQ(controller.session_epoch(), 4U);
}

TEST(EditorScopeControllerTest, EmptyScopeOutputIsRejectedWhileCurrentImageRemainsOpen) {
  auto                  analyzer = std::make_shared<RecordingScopeAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);

  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  FramePreviewMetadata metadata;
  metadata.preview_generation = 30;
  metadata.image_identity     = 42;
  metadata.session_epoch   = 3;
  tap->BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
  tap->SubmitFinalDisplayFrame(MakeFrame());

  analyzer->latest_output.generation         = 9;
  analyzer->latest_output.image_identity     = 42;
  analyzer->latest_output.session_epoch   = 3;
  analyzer->latest_output.display_generation = 29;
  EXPECT_FALSE(controller.refreshSnapshot());
  EXPECT_FALSE(controller.has_snapshot());
  EXPECT_EQ(analyzer->release_count, 0);
}

/// Test seam granting the suite access to the private publishSnapshot filter,
/// the relaxed "latest completed for the current image" matching rule that
/// keeps the scope publishing during continuous dragging.
class EditorScopeControllerTestPeer {
 public:
  explicit EditorScopeControllerTestPeer(EditorScopeController& controller)
      : controller_(controller) {}

  auto PublishSnapshot(const altraw::ScopeRenderSnapshot& snapshot, std::uint64_t image_identity,
                       std::uint64_t session_epoch, std::uint64_t request_revision,
                       int slot = EditorScopeController::kPrimarySlot) -> bool {
    return controller_.publishSnapshot(slot, snapshot, image_identity, session_epoch,
                                       request_revision);
  }

  void Poll() { controller_.pollSnapshot(); }

  auto ScopePool() -> QThreadPool& { return controller_.scope_pool_; }
  auto ProbePool() -> QThreadPool& { return controller_.probe_pool_; }

 private:
  EditorScopeController& controller_;
};

TEST(EditorScopeControllerTest, SwitchingToUncomputedWaveformPublishesWaveformContent) {
  auto                  analyzer = std::make_shared<RecordingScopeAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);
  EditorScopeControllerTestPeer peer(controller);

  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  FramePreviewMetadata metadata;
  metadata.preview_generation = 30;
  metadata.image_identity     = 42;
  metadata.session_epoch   = 3;
  tap->BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
  tap->SubmitFinalDisplayFrame(MakeFrame());

  QObject::connect(&controller, &EditorScopeController::FrameRequested, &controller, [&]() {
    FramePreviewMetadata refreshed_metadata = metadata;
    refreshed_metadata.preview_generation   = 31;
    tap->BindFrameSubmission({refreshed_metadata, FramePresentationMode::FullFrame});
    tap->SubmitFinalDisplayFrame(MakeFrame());
  });
  analyzer->on_submit = [&peer](const FinalDisplayFrameView& frame, const ScopeRequest& request) {
    if ((request.enabled_mask & static_cast<uint32_t>(ScopeType::Waveform)) == 0U) {
      return;
    }
    auto waveform =
        MakeValidSnapshot(10, frame.image_identity, frame.session_epoch, frame.display_generation);
    waveform.histogram       = {};
    waveform.waveform.width  = 2;
    waveform.waveform.height = 2;
    waveform.waveform.rgba   = {0.1f, 0.2f, 0.3f, 0.4f};
    waveform.waveform.valid  = true;
    (void)peer.PublishSnapshot(waveform, frame.image_identity, frame.session_epoch, 1);
  };

  controller.SetScopeMask(static_cast<uint>(ScopeType::Waveform));
  (void)controller.refreshSnapshot();

  ASSERT_TRUE(controller.has_snapshot());
  const auto snapshot = controller.snapshot();
  EXPECT_TRUE(snapshot.waveform.valid);
  EXPECT_EQ(snapshot.waveform.width, 2);
  EXPECT_EQ(snapshot.waveform.height, 2);
  EXPECT_FALSE(snapshot.waveform.rgba.empty());
  controller.set_visual_active(false);
}

TEST(EditorScopeControllerTest, InactivePlotOutputDoesNotMarkSelectedPlotReady) {
  auto                  analyzer = std::make_shared<RecordingScopeAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);
  EditorScopeControllerTestPeer peer(controller);

  controller.SetScopeMask(static_cast<uint>(ScopeType::Waveform));
  const auto histogram_only = MakeValidSnapshot(9, 42, 3, 30);
  EXPECT_TRUE(peer.PublishSnapshot(histogram_only, 42, 3, 1));
  EXPECT_FALSE(controller.has_snapshot());

  auto waveform            = histogram_only;
  waveform.generation      = 10;
  waveform.waveform.width  = 2;
  waveform.waveform.height = 2;
  waveform.waveform.rgba   = {0.1f, 0.2f, 0.3f, 0.4f};
  waveform.waveform.valid  = true;
  EXPECT_TRUE(peer.PublishSnapshot(waveform, 42, 3, 1));
  EXPECT_TRUE(controller.has_snapshot());
  controller.set_visual_active(false);
}

TEST(EditorScopeControllerTest, DeferredScopeAnalyzesStagedFrameNotPipelineSource) {
  auto                     analyzer = std::make_shared<StagingRecordingAnalyzer>();
  FinalDisplayFrameTapSink tap(nullptr, analyzer);
  tap.SetFrameIdentity(18, 4);
  tap.SetScopeActive(true);
  tap.SetScopeAnalysisDeferred(true);

  FramePreviewMetadata metadata;
  metadata.preview_generation = 10;
  metadata.image_identity     = 18;
  metadata.session_epoch   = 4;
  tap.BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
  tap.SubmitFinalDisplayFrame(MakeFrame());  // MakeFrame() carries marker int(1)

  // StageFrame ran synchronously on the render thread with the pipeline source.
  ASSERT_EQ(analyzer->staged_inputs().size(), 1U);
  EXPECT_EQ(MarkerValue(analyzer->staged_inputs().front().image.resource), 1);
  // The tap retains the staged, analyzer-owned frame (marker 2), never the
  // pipeline's reused source buffer (marker 1).
  const auto scope_frame = tap.GetCurrentScopeFrameView();
  ASSERT_TRUE(scope_frame);
  EXPECT_EQ(MarkerValue(scope_frame.image.resource), 2);
  // The deferred submit analyzes the staged frame, not the pipeline source, so
  // a later pipeline buffer reuse can never reach the scope analyzer.
  EXPECT_TRUE(tap.SubmitCurrentDisplayFrameToScope());
  ASSERT_EQ(analyzer->submitted_frames().size(), 1U);
  EXPECT_EQ(MarkerValue(analyzer->submitted_frames().front().image.resource), 2);
}

TEST(EditorScopeControllerTest, LatestCompletedOutputIsPublishedWhenRenderGenerationAdvanced) {
  auto                  analyzer = std::make_shared<RecordingScopeAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);
  EditorScopeControllerTestPeer peer(controller);

  // A completed output whose display_generation (29) lags the newest render
  // (30) is published for the current image instead of being dropped, so the
  // scope keeps updating during continuous dragging.
  EXPECT_TRUE(peer.PublishSnapshot(MakeValidSnapshot(9, 42, 3, 29), 42, 3, 0));
  EXPECT_TRUE(controller.has_snapshot());
  EXPECT_EQ(controller.scope_generation(), 9U);

  // A newer completed output replaces the published snapshot.
  EXPECT_TRUE(peer.PublishSnapshot(MakeValidSnapshot(10, 42, 3, 30), 42, 3, 0));
  EXPECT_EQ(controller.scope_generation(), 10U);

  // The same generation/content is not re-published.
  EXPECT_FALSE(peer.PublishSnapshot(MakeValidSnapshot(10, 42, 3, 30), 42, 3, 0));
  EXPECT_EQ(controller.scope_generation(), 10U);

  // An output from a different image is rejected.
  EXPECT_FALSE(peer.PublishSnapshot(MakeValidSnapshot(11, 99, 4, 31), 42, 3, 0));
  EXPECT_EQ(controller.scope_generation(), 10U);
}

TEST(EditorScopeControllerTest, RefreshCollectsLatestCompletedBeforeSubmittingNext) {
  auto                  analyzer = std::make_shared<SequencedAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(18, 4);
  controller.set_visual_active(true);

  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  auto submit_frame = [&](std::uint64_t display_gen) {
    FramePreviewMetadata metadata;
    metadata.preview_generation = display_gen;
    metadata.image_identity     = 18;
    metadata.session_epoch   = 4;
    tap->BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
    tap->SubmitFinalDisplayFrame(MakeFrame());
  };

  auto wait_for = [&](auto predicate) {
    for (int i = 0; i < 100 && !predicate(); ++i) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
      QThread::msleep(5);
    }
  };

  submit_frame(10);
  wait_for([&] { return analyzer->call_log().size() >= 2U; });
  // The controller collects a completed result before submitting the next
  // frame, so the first analyzer call is "collect" (not "submit").
  ASSERT_GE(analyzer->call_log().size(), 2U);
  EXPECT_EQ(analyzer->call_log().front(), "collect");

  // A second frame and poll: the result submitted on the first tick is
  // collected on the second tick (1-tick pipeline, no dropped result).
  submit_frame(11);
  wait_for([&] { return analyzer->call_log().size() >= 4U; });
  ASSERT_GE(analyzer->submitted_gens().size(), 1U);
  ASSERT_GE(analyzer->collected_gens().size(), 2U);
  EXPECT_EQ(analyzer->collected_gens().at(1), analyzer->submitted_gens().front());
  controller.set_visual_active(false);
}

TEST(EditorScopeControllerTest, ScopeWorkerDrainsBeforeSessionRelease) {
  auto                  analyzer = std::make_shared<BlockingSubmitAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);

  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  FramePreviewMetadata metadata;
  metadata.preview_generation = 30;
  metadata.image_identity     = 42;
  metadata.session_epoch   = 3;
  tap->BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
  tap->SubmitFinalDisplayFrame(MakeFrame());

  // Start the poll timer; the worker posts to the dedicated pool and blocks
  // inside SubmitFrame, simulating a scope task mid-analysis at session exit.
  for (int i = 0; i < 100 && !analyzer->submit_started(); ++i) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    QThread::msleep(5);
  }
  ASSERT_TRUE(analyzer->submit_started());

  // Release the worker shortly; Shutdown must block until it finishes rather
  // than leaving it running against a pipeline being torn down.
  std::thread releaser([&] {
    QThread::msleep(40);
    analyzer->Release();
  });
  const auto  t0 = std::chrono::steady_clock::now();
  controller.Shutdown();
  const auto t1 = std::chrono::steady_clock::now();
  releaser.join();
  QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  EXPECT_TRUE(analyzer->submitted_done());
  EXPECT_GE(std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count(), 35);
}

// A refresh task can wait in the queue of the scope pool while the previous
// task still finishes. Shutdown drops that queued task before it resets the
// in-flight flag; the refreshes of the next image must still run.
TEST(EditorScopeControllerTest, RefreshDroppedByShutdownDoesNotBlockTheNextImage) {
  auto                          analyzer = std::make_shared<DeferredRecordingScopeAnalyzer>();
  EditorScopeController         controller(analyzer);
  EditorScopeControllerTestPeer peer(controller);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);

  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  const auto submit_frame = [tap](std::uint64_t image_identity, std::uint64_t session_epoch) {
    FramePreviewMetadata metadata;
    metadata.preview_generation = 30;
    metadata.image_identity     = image_identity;
    metadata.session_epoch      = session_epoch;
    tap->BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
    tap->SubmitFinalDisplayFrame(MakeFrame());
  };
  submit_frame(42, 3);

  // Occupy the single pool thread so the refresh task waits in the queue.
  std::atomic_bool release{false};
  peer.ScopePool().start([&release] {
    while (!release.load()) {
      QThread::msleep(1);
    }
  });
  peer.Poll();
  std::thread releaser([&release] {
    QThread::msleep(40);
    release.store(true);
  });
  controller.SetImageIdentity(0, 0);
  controller.Shutdown();
  releaser.join();
  QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  ASSERT_EQ(analyzer->submitted_count.load(), 0);

  controller.SetImageIdentity(43, 4);
  submit_frame(43, 4);
  peer.Poll();
  peer.ScopePool().waitForDone();
  EXPECT_EQ(analyzer->submitted_count.load(), 1);
}

namespace {

constexpr auto kHistogramBit = static_cast<uint>(ScopeType::Histogram);
constexpr auto kWaveformBit  = static_cast<uint>(ScopeType::Waveform);
constexpr auto kOverviewBit  = static_cast<uint>(ScopeType::Overview);
constexpr auto kParadeBit    = static_cast<uint>(ScopeType::RgbParade);
constexpr auto kVectorscopeBit = static_cast<uint>(ScopeType::Vectorscope);

auto MakeHistogramAndWaveformSnapshot(std::uint64_t generation) -> altraw::ScopeRenderSnapshot {
  auto snapshot            = MakeValidSnapshot(generation, 42, 3, 30);
  snapshot.waveform.width  = 2;
  snapshot.waveform.height = 2;
  snapshot.waveform.rgba   = std::vector<float>(16, 0.5f);
  snapshot.waveform.valid  = true;
  return snapshot;
}

}  // namespace

// A histogram card and a waveform card (#1379): the analyzer computes both plots from one
// submission of the staged frame, and the snapshot keeps both.
TEST(EditorScopeControllerTest, HistogramAndWaveformCardsShareOneAnalysisPass) {
  auto                  analyzer = std::make_shared<RecordingScopeAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);
  EditorScopeControllerTestPeer peer(controller);
  controller.SetScopeMask(kHistogramBit | kWaveformBit);
  EXPECT_EQ(controller.scope_mask(), kHistogramBit | kWaveformBit);

  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  FramePreviewMetadata metadata;
  metadata.preview_generation = 30;
  metadata.image_identity     = 42;
  metadata.session_epoch      = 3;
  tap->BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
  tap->SubmitFinalDisplayFrame(MakeFrame());

  std::vector<uint32_t> submitted_masks;
  analyzer->on_submit = [&submitted_masks](const FinalDisplayFrameView&,
                                           const ScopeRequest& request) {
    submitted_masks.push_back(request.enabled_mask);
  };
  (void)controller.refreshSnapshot();
  ASSERT_EQ(submitted_masks.size(), 1U);
  EXPECT_EQ(submitted_masks.front(), kHistogramBit | kWaveformBit);

  EXPECT_TRUE(peer.PublishSnapshot(MakeHistogramAndWaveformSnapshot(9), 42, 3, 1));
  EXPECT_TRUE(controller.has_plot(ScopeType::Histogram));
  EXPECT_TRUE(controller.has_plot(ScopeType::Waveform));
  controller.set_visual_active(false);
}

// Closing or collapsing the waveform card takes the waveform out of the mask and the snapshot;
// the histogram card keeps its data.
TEST(EditorScopeControllerTest, PlotLeavingTheMaskLeavesTheSnapshotWhileTheOtherPlotStays) {
  auto                  analyzer = std::make_shared<RecordingScopeAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);
  EditorScopeControllerTestPeer peer(controller);
  controller.SetScopeMask(kHistogramBit | kWaveformBit);
  ASSERT_TRUE(peer.PublishSnapshot(MakeHistogramAndWaveformSnapshot(9), 42, 3, 1));

  controller.SetScopeMask(kHistogramBit);

  EXPECT_TRUE(controller.has_plot(ScopeType::Histogram));
  EXPECT_FALSE(controller.has_plot(ScopeType::Waveform));
  EXPECT_FALSE(controller.snapshot().waveform.valid);
  EXPECT_TRUE(controller.has_snapshot());
  // An analysis of the previous mask that completes now is not published.
  EXPECT_FALSE(peer.PublishSnapshot(MakeHistogramAndWaveformSnapshot(10), 42, 3, 1));

  controller.SetScopeMask(kHistogramBit | kWaveformBit);
  EXPECT_FALSE(controller.has_plot(ScopeType::Waveform));
  controller.set_visual_active(false);
}

// With every scope card collapsed or closed, the scope neither polls nor stages frames.
TEST(EditorScopeControllerTest, EmptyScopeMaskStopsPollingAndStagesNoFrame) {
  auto                  analyzer = std::make_shared<StagingRecordingAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);
  auto* timer = controller.findChild<QTimer*>();
  ASSERT_NE(timer, nullptr);
  ASSERT_TRUE(timer->isActive());

  controller.SetScopeMask(0U);
  EXPECT_FALSE(timer->isActive());
  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  FramePreviewMetadata metadata;
  metadata.preview_generation = 30;
  metadata.image_identity     = 42;
  metadata.session_epoch      = 3;
  tap->BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
  tap->SubmitFinalDisplayFrame(MakeFrame());
  EXPECT_TRUE(analyzer->staged_inputs().empty());
  EXPECT_FALSE(tap->GetCurrentScopeFrameView());

  int frame_requests = 0;
  QObject::connect(&controller, &EditorScopeController::FrameRequested, &controller,
                   [&frame_requests]() { ++frame_requests; });
  controller.SetScopeMask(kWaveformBit);
  EXPECT_TRUE(timer->isActive());
  EXPECT_EQ(frame_requests, 1);
  controller.set_visual_active(false);
}

// A plot that joins the mask while the tap holds a staged frame of the photograph analyzes that
// frame: it asks for no render, which would replace the frame of a zoomed view (#1596).
TEST(EditorScopeControllerTest, PlotJoiningTheMaskReusesTheStagedFrame) {
  auto                  analyzer = std::make_shared<StagingRecordingAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);
  controller.SetScopeMask(kHistogramBit);
  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  FramePreviewMetadata metadata;
  metadata.preview_generation = 30;
  metadata.image_identity     = 42;
  metadata.session_epoch      = 3;
  tap->BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
  tap->SubmitFinalDisplayFrame(MakeFrame());
  ASSERT_TRUE(tap->GetCurrentScopeFrameView());
  ASSERT_FALSE(tap->HasUnstagedScopeFrame());

  int frame_requests = 0;
  QObject::connect(&controller, &EditorScopeController::FrameRequested, &controller,
                   [&frame_requests]() { ++frame_requests; });
  controller.SetScopeMask(kWaveformBit);
  controller.SetScopeMask(kWaveformBit | static_cast<uint>(ScopeType::Overview));
  EXPECT_EQ(frame_requests, 0);
  EXPECT_TRUE(tap->GetCurrentScopeFrameView());
  controller.set_visual_active(false);
}

// The Navigator's Overview (#1379) is a plot of the mask: alone it keeps the scope polling, it
// is published, and it leaves the snapshot when its card collapses.
TEST(EditorScopeControllerTest, OverviewAloneIsAPlotOfTheMask) {
  auto                  analyzer = std::make_shared<RecordingScopeAnalyzer>();
  EditorScopeController controller(analyzer);
  EXPECT_EQ(controller.supported_scope_mask(), kBaseScopeMask);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);
  EditorScopeControllerTestPeer peer(controller);
  controller.SetScopeMask(kOverviewBit);
  auto* timer = controller.findChild<QTimer*>();
  ASSERT_NE(timer, nullptr);
  EXPECT_TRUE(timer->isActive());

  altraw::ScopeRenderSnapshot overview;
  overview.generation      = 9;
  overview.image_identity  = 42;
  overview.session_epoch   = 3;
  overview.overview.width  = 2;
  overview.overview.height = 1;
  overview.overview.rgba   = {255, 0, 0, 255, 0, 0, 255, 255};
  overview.overview.valid  = true;
  ASSERT_TRUE(peer.PublishSnapshot(overview, 42, 3, 1));
  EXPECT_TRUE(controller.has_plot(ScopeType::Overview));
  EXPECT_FALSE(controller.has_plot(ScopeType::Histogram));
  EXPECT_TRUE(controller.has_snapshot());

  controller.SetScopeMask(kHistogramBit);
  EXPECT_FALSE(controller.has_plot(ScopeType::Overview));
  EXPECT_FALSE(controller.snapshot().overview.valid);
  EXPECT_FALSE(controller.has_snapshot());
  controller.set_visual_active(false);
}

// The RGB Parade card (#1379) asks for its own plot at the parade size of the editor; the parade
// is published apart from the waveform and leaves the snapshot when its card closes.
TEST(EditorScopeControllerTest, RgbParadeIsAPlotApartFromTheWaveform) {
  auto                  analyzer = std::make_shared<RecordingScopeAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);
  EditorScopeControllerTestPeer peer(controller);
  controller.SetScopeMask(kWaveformBit | kParadeBit);

  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  FramePreviewMetadata metadata;
  metadata.preview_generation = 30;
  metadata.image_identity     = 42;
  metadata.session_epoch      = 3;
  tap->BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
  tap->SubmitFinalDisplayFrame(MakeFrame());
  std::vector<ScopeRequest> requests;
  analyzer->on_submit = [&requests](const FinalDisplayFrameView&, const ScopeRequest& request) {
    requests.push_back(request);
  };
  (void)controller.refreshSnapshot();
  ASSERT_EQ(requests.size(), 1U);
  EXPECT_EQ(requests.front().enabled_mask, kWaveformBit | kParadeBit);
  EXPECT_EQ(ScopeParadeChannelColumns(requests.front().parade_width), 120);
  EXPECT_EQ(requests.front().parade_height, 160);

  auto snapshot         = MakeHistogramAndWaveformSnapshot(9);
  snapshot.histogram    = {};
  snapshot.parade       = snapshot.waveform;
  snapshot.parade.width = 3;
  snapshot.parade.rgba  = std::vector<float>(24, 0.25f);
  ASSERT_TRUE(peer.PublishSnapshot(snapshot, 42, 3, 1));
  EXPECT_TRUE(controller.has_plot(ScopeType::Waveform));
  EXPECT_TRUE(controller.has_plot(ScopeType::RgbParade));

  controller.SetScopeMask(kWaveformBit);
  EXPECT_FALSE(controller.has_plot(ScopeType::RgbParade));
  EXPECT_FALSE(controller.snapshot().parade.valid);
  EXPECT_TRUE(controller.has_plot(ScopeType::Waveform));
  controller.set_visual_active(false);
}

// The Vectorscope card (#1379) asks for its plot at the editor's size; the Vectorscope is
// published with the other plots and leaves the snapshot when its card closes.
TEST(EditorScopeControllerTest, VectorscopeIsAPlotOfTheMask) {
  auto                  analyzer = std::make_shared<RecordingScopeAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);
  EditorScopeControllerTestPeer peer(controller);
  controller.SetScopeMask(kHistogramBit | kVectorscopeBit);

  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  FramePreviewMetadata metadata;
  metadata.preview_generation = 30;
  metadata.image_identity     = 42;
  metadata.session_epoch      = 3;
  tap->BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
  tap->SubmitFinalDisplayFrame(MakeFrame());
  std::vector<ScopeRequest> requests;
  analyzer->on_submit = [&requests](const FinalDisplayFrameView&, const ScopeRequest& request) {
    requests.push_back(request);
  };
  (void)controller.refreshSnapshot();
  ASSERT_EQ(requests.size(), 1U);
  EXPECT_EQ(requests.front().enabled_mask, kHistogramBit | kVectorscopeBit);
  EXPECT_EQ(requests.front().vectorscope_size, 256);

  auto snapshot = MakeValidSnapshot(9, 42, 3, 30);
  snapshot.vectorscope =
      BuildScopeVectorscopeRenderData(std::vector<uint32_t>{0U, 4U, 0U, 1U}, 2, {});
  ASSERT_TRUE(peer.PublishSnapshot(snapshot, 42, 3, 1));
  EXPECT_TRUE(controller.has_plot(ScopeType::Histogram));
  EXPECT_TRUE(controller.has_plot(ScopeType::Vectorscope));

  controller.SetScopeMask(kHistogramBit);
  EXPECT_FALSE(controller.has_plot(ScopeType::Vectorscope));
  EXPECT_FALSE(controller.snapshot().vectorscope.valid);
  EXPECT_TRUE(controller.has_plot(ScopeType::Histogram));
  controller.set_visual_active(false);
}

TEST(ScopeParadeChannelColumnsTest, EachChannelGetsAThirdOfTheWidth) {
  EXPECT_EQ(ScopeParadeChannelColumns(384), 128);
  EXPECT_EQ(ScopeParadeChannelColumns(100), 33);
  EXPECT_EQ(ScopeParadeChannelColumns(2), 1);
  EXPECT_EQ(ScopeParadeChannelColumns(0), 128);
}

// #1379 step 5: each photo slot has its own tap, analyzer, mask, and snapshot. A frame of side B
// reaches only the analyzer of slot 1, with the mask of slot 1.
TEST(EditorScopeControllerTest, EachPhotoSlotHasItsOwnTapMaskAndSnapshot) {
  auto                  primary    = std::make_shared<RecordingScopeAnalyzer>();
  auto                  comparison = std::make_shared<RecordingScopeAnalyzer>();
  EditorScopeController controller(primary, comparison);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);
  EditorScopeControllerTestPeer peer(controller);
  controller.SetScopeMask(kOverviewBit, EditorScopeController::kPrimarySlot);
  controller.SetScopeMask(kHistogramBit, EditorScopeController::kComparisonSlot);
  EXPECT_EQ(controller.scope_mask(EditorScopeController::kPrimarySlot), kOverviewBit);
  EXPECT_EQ(controller.scope_mask(EditorScopeController::kComparisonSlot), kHistogramBit);
  ASSERT_NE(controller.frame_tap(EditorScopeController::kPrimarySlot),
            controller.frame_tap(EditorScopeController::kComparisonSlot));
  EXPECT_EQ(controller.frame_tap(EditorScopeController::kSlotCount), nullptr);

  auto* side_b = dynamic_cast<FinalDisplayFrameTapSink*>(
      controller.frame_tap(EditorScopeController::kComparisonSlot));
  ASSERT_NE(side_b, nullptr);
  FramePreviewMetadata metadata;
  metadata.preview_generation = 30;
  metadata.image_identity     = 42;
  metadata.session_epoch      = 3;
  side_b->ObserveFrameSubmission({metadata, FramePresentationMode::FullFrame});
  side_b->ObserveFinalDisplayFrame(MakeFrame());

  std::vector<uint32_t> comparison_masks;
  comparison->on_submit = [&comparison_masks](const FinalDisplayFrameView&,
                                              const ScopeRequest& request) {
    comparison_masks.push_back(request.enabled_mask);
  };
  (void)controller.refreshSnapshot();
  EXPECT_TRUE(primary->submitted_frames.empty());
  ASSERT_EQ(comparison_masks.size(), 1U);
  EXPECT_EQ(comparison_masks.front(), kHistogramBit);

  std::vector<int> changed_slots;
  QObject::connect(&controller, &EditorScopeController::SlotSnapshotChanged,
                   [&changed_slots](int slot) { changed_slots.push_back(slot); });
  EXPECT_TRUE(peer.PublishSnapshot(MakeValidSnapshot(9, 42, 3, 30), 42, 3, 1,
                                   EditorScopeController::kComparisonSlot));
  EXPECT_EQ(changed_slots, std::vector<int>{EditorScopeController::kComparisonSlot});
  EXPECT_TRUE(controller.has_plot(ScopeType::Histogram, EditorScopeController::kComparisonSlot));
  EXPECT_FALSE(controller.has_plot(ScopeType::Histogram, EditorScopeController::kPrimarySlot));
  EXPECT_FALSE(controller.has_plot(ScopeType::Overview, EditorScopeController::kPrimarySlot));
  EXPECT_TRUE(controller.has_snapshot());
  EXPECT_EQ(controller.scope_generation(EditorScopeController::kComparisonSlot), 9U);
  EXPECT_EQ(controller.scope_generation(EditorScopeController::kPrimarySlot), 0U);
  controller.set_visual_active(false);
}

// Side B stages nothing while no card follows it, and when its mask empties its analyzer frees its
// device resources; the analyzer of slot 0 keeps them.
TEST(EditorScopeControllerTest, ComparisonSlotStagesNothingAndReleasesWhenNoCardFollowsIt) {
  auto                  primary    = std::make_shared<RecordingScopeAnalyzer>();
  auto                  comparison = std::make_shared<StagingRecordingAnalyzer>();
  EditorScopeController controller(primary, comparison);
  controller.SetImageIdentity(42, 3);
  controller.set_visual_active(true);
  EditorScopeControllerTestPeer peer(controller);
  ASSERT_EQ(controller.scope_mask(EditorScopeController::kComparisonSlot), 0U);

  auto* side_b = dynamic_cast<FinalDisplayFrameTapSink*>(
      controller.frame_tap(EditorScopeController::kComparisonSlot));
  ASSERT_NE(side_b, nullptr);
  side_b->ObserveFinalDisplayFrame(MakeFrame());
  EXPECT_TRUE(comparison->staged_inputs().empty());
  EXPECT_FALSE(side_b->GetCurrentScopeFrameView());

  controller.SetScopeMask(kWaveformBit, EditorScopeController::kComparisonSlot);
  side_b->ObserveFinalDisplayFrame(MakeFrame());
  EXPECT_EQ(comparison->staged_inputs().size(), 1U);
  EXPECT_EQ(comparison->release_count(), 0);

  controller.SetScopeMask(0U, EditorScopeController::kComparisonSlot);
  peer.ScopePool().waitForDone();
  EXPECT_EQ(comparison->release_count(), 1);
  EXPECT_EQ(primary->release_count, 0);

  // #1599: the released analyzer cannot analyze the staged frame again, so a card that follows
  // side B again asks for a frame.
  EXPECT_FALSE(side_b->GetCurrentScopeFrameView());
  int frame_requests = 0;
  QObject::connect(&controller, &EditorScopeController::FrameRequested, &controller,
                   [&frame_requests]() { ++frame_requests; });
  controller.SetScopeMask(kHistogramBit, EditorScopeController::kComparisonSlot);
  EXPECT_EQ(frame_requests, 1);
  controller.set_visual_active(false);
}

namespace {

// Stages a copy like the Vulkan analyzer and reads probe values: the value of pixel (x, y) is
// R = x / 1000, G = y / 1000, B = 0.5.
class ProbingAnalyzer final : public IScopeAnalyzer {
 public:
  auto StageFrame(const FinalDisplayFrameView& frame, const ScopeRequest&)
      -> FinalDisplayFrameView override {
    std::lock_guard<std::mutex> lock(mutex_);
    ++staged_count_;
    FinalDisplayFrameView staged = frame;
    staged.image.resource        = std::make_shared<int>(2);
    staged.ready_signal.resource = std::make_shared<int>(2);
    return staged;
  }

  void               SubmitFrame(const FinalDisplayFrameView&, const ScopeRequest&) override {}
  auto               GetLatestOutput() -> ScopeOutputSet override { return {}; }
  void               ResizeResources(const ScopeRequest&) override {}
  void               ReleaseResources() override {}

  [[nodiscard]] auto SupportsProbeSampling() const -> bool override { return true; }

  auto SampleProbes(const FinalDisplayFrameView&, const std::vector<ScopeProbePixel>& pixels)
      -> std::vector<ScopeProbeValue> override {
    std::lock_guard<std::mutex> lock(mutex_);
    read_pixels_.push_back(pixels);
    std::vector<ScopeProbeValue> values;
    for (const auto& pixel : pixels) {
      values.push_back(
          {static_cast<float>(pixel.x) / 1000.0f, static_cast<float>(pixel.y) / 1000.0f, 0.5f});
    }
    return values;
  }

  [[nodiscard]] auto staged_count() const -> int {
    std::lock_guard<std::mutex> lock(mutex_);
    return staged_count_;
  }
  [[nodiscard]] auto read_pixels() const -> std::vector<std::vector<ScopeProbePixel>> {
    std::lock_guard<std::mutex> lock(mutex_);
    return read_pixels_;
  }

 private:
  mutable std::mutex                        mutex_;
  int                                       staged_count_ = 0;
  std::vector<std::vector<ScopeProbePixel>> read_pixels_;
};

/// A @p width x @p height frame (100 x 80 by default) of image 42, session 3, covering @p roi of
/// the image.
void SubmitProbeFrame(FinalDisplayFrameTapSink& tap, std::uint64_t generation,
                      FrameRoiRect roi = {}, int width = 100, int height = 80) {
  FramePreviewMetadata metadata;
  metadata.preview_generation = generation;
  metadata.image_identity     = 42;
  metadata.session_epoch      = 3;
  metadata.source_roi_norm    = roi;
  tap.BindFrameSubmission({metadata, FramePresentationMode::FullFrame});
  auto frame   = MakeFrame();
  frame.width  = width;
  frame.height = height;
  tap.SubmitFinalDisplayFrame(frame);
}

/// Runs the probe reads in flight and delivers their readings.
auto FinishProbeReads(EditorScopeController& controller) -> std::vector<ColorProbeReading> {
  std::vector<ColorProbeReading> last;
  const auto                     connection = QObject::connect(
      &controller, &EditorScopeController::ProbeReadingsReady, &controller,
      [&last](int, const std::vector<ColorProbeReading>& readings) { last = readings; });
  EditorScopeControllerTestPeer peer(controller);
  for (int round = 0; round < 4; ++round) {
    peer.ScopePool().waitForDone();
    peer.ProbePool().waitForDone();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  }
  QObject::disconnect(connection);
  return last;
}

/// Runs the probe reads in flight and delivers the last readings of each photo slot.
auto FinishProbeReadsBySlot(EditorScopeController& controller)
    -> std::array<std::vector<ColorProbeReading>, EditorScopeController::kSlotCount> {
  std::array<std::vector<ColorProbeReading>, EditorScopeController::kSlotCount> last;
  const auto                                                                    connection =
      QObject::connect(&controller, &EditorScopeController::ProbeReadingsReady, &controller,
                       [&last](int slot, const std::vector<ColorProbeReading>& readings) {
                         last[static_cast<std::size_t>(slot)] = readings;
                       });
  EditorScopeControllerTestPeer peer(controller);
  for (int round = 0; round < 4; ++round) {
    peer.ScopePool().waitForDone();
    peer.ProbePool().waitForDone();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  }
  QObject::disconnect(connection);
  return last;
}

}  // namespace

// The color probe (#1388): with points and no scope card, the tap stages the content frames, and
// each point reads the pixel of its image UV in the staged frame.
TEST(EditorScopeControllerTest, ProbePointsStageFramesWithAnEmptyMaskAndReadTheirPixels) {
  auto                  analyzer = std::make_shared<ProbingAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.SetScopeMask(0U);
  ASSERT_TRUE(controller.probe_supported());
  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  SubmitProbeFrame(*tap, 30);
  EXPECT_EQ(analyzer->staged_count(), 0);

  int frame_requests = 0;
  QObject::connect(&controller, &EditorScopeController::FrameRequested, &controller,
                   [&frame_requests]() { ++frame_requests; });
  controller.SetProbePoints({{0, 0.5f, 0.25f}, {1, 0.999f, 1.0f}});
  // No staged frame shows the photograph: the probe asks for one.
  EXPECT_EQ(frame_requests, 1);
  auto* timer = controller.findChild<QTimer*>();
  ASSERT_NE(timer, nullptr);
  EXPECT_TRUE(timer->isActive());

  SubmitProbeFrame(*tap, 31);
  EXPECT_EQ(analyzer->staged_count(), 1);
  EditorScopeControllerTestPeer peer(controller);
  peer.Poll();
  const auto readings = FinishProbeReads(controller);
  ASSERT_EQ(readings.size(), 2U);
  EXPECT_EQ(readings[0].point, (ColorProbePoint{0, 0.5f, 0.25f}));
  EXPECT_TRUE(readings[0].inside);
  EXPECT_FLOAT_EQ(readings[0].value.red, 0.050f);
  EXPECT_FLOAT_EQ(readings[0].value.green, 0.020f);
  // The column across the frame, as the waveform kernels place pixel x: x / (width - 1).
  EXPECT_FLOAT_EQ(readings[0].column, 50.0f / 99.0f);
  EXPECT_TRUE(readings[1].inside);
  EXPECT_FLOAT_EQ(readings[1].value.red, 0.099f);
  EXPECT_FLOAT_EQ(readings[1].value.green, 0.079f);
  EXPECT_FLOAT_EQ(readings[1].column, 1.0f);

  // A frame that is already read is not read again; a new one is.
  const auto reads = analyzer->read_pixels().size();
  peer.Poll();
  (void)FinishProbeReads(controller);
  EXPECT_EQ(analyzer->read_pixels().size(), reads);
  SubmitProbeFrame(*tap, 32);
  peer.Poll();
  (void)FinishProbeReads(controller);
  EXPECT_EQ(analyzer->read_pixels().size(), reads + 1);

  // Without points the tap stages nothing again.
  controller.SetProbePoints({});
  EXPECT_FALSE(timer->isActive());
  SubmitProbeFrame(*tap, 33);
  EXPECT_EQ(analyzer->staged_count(), 2);
}

// A region frame (zoomed in) covers part of the image: a point maps through the region, and a
// point outside it reads nothing.
TEST(EditorScopeControllerTest, ProbePointOutsideTheRegionOfTheFrameReadsNothing) {
  auto                  analyzer = std::make_shared<ProbingAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.SetScopeMask(0U);
  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  controller.SetProbePoints({{0, 0.75f, 0.75f}, {2, 0.25f, 0.25f}});
  SubmitProbeFrame(*tap, 30, FrameRoiRect{0.5f, 0.5f, 0.5f, 0.5f});
  EditorScopeControllerTestPeer peer(controller);
  peer.Poll();
  const auto readings = FinishProbeReads(controller);
  ASSERT_EQ(readings.size(), 2U);
  EXPECT_TRUE(readings[0].inside);
  EXPECT_FLOAT_EQ(readings[0].value.red, 0.050f);
  EXPECT_FLOAT_EQ(readings[0].value.green, 0.040f);
  // The column is that of the region frame, whose columns the waveform shows.
  EXPECT_FLOAT_EQ(readings[0].column, 50.0f / 99.0f);
  EXPECT_FALSE(readings[1].inside);
  ASSERT_FALSE(analyzer->read_pixels().empty());
  EXPECT_EQ(analyzer->read_pixels().back(), (std::vector<ScopeProbePixel>{{50, 40}}));
}

// A content frame that went by while nothing staged it: turning the probe on asks for a frame.
// A staged frame of the photograph on screen needs none.
TEST(EditorScopeControllerTest, ProbeAsksForAFrameOnlyWhenTheStagedFrameIsOld) {
  auto                  analyzer = std::make_shared<ProbingAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.SetScopeMask(kHistogramBit);
  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  SubmitProbeFrame(*tap, 30);
  ASSERT_TRUE(tap->GetCurrentScopeFrameView());
  int frame_requests = 0;
  QObject::connect(&controller, &EditorScopeController::FrameRequested, &controller,
                   [&frame_requests]() { ++frame_requests; });

  controller.SetProbePoints({{0, 0.5f, 0.5f}});
  EXPECT_EQ(frame_requests, 0);
  controller.SetProbePoints({});

  controller.SetScopeMask(0U);
  frame_requests = 0;
  SubmitProbeFrame(*tap, 31);
  EXPECT_TRUE(tap->HasUnstagedScopeFrame());
  controller.SetProbePoints({{0, 0.5f, 0.5f}});
  EXPECT_EQ(frame_requests, 1);
  SubmitProbeFrame(*tap, 32);
  EXPECT_FALSE(tap->HasUnstagedScopeFrame());
  controller.SetProbePoints({});
  (void)FinishProbeReads(controller);
}

// A comparison (#1388 step 4): one image UV reads each photo slot from the staged frame of its
// own tap. Side B reads only while the comparison is shown.
TEST(EditorScopeControllerTest, ComparisonProbeReadsEachSlotFromItsOwnFrame) {
  auto                  primary    = std::make_shared<ProbingAnalyzer>();
  auto                  comparison = std::make_shared<ProbingAnalyzer>();
  EditorScopeController controller(primary, comparison);
  controller.SetImageIdentity(42, 3);
  controller.SetScopeMask(0U);
  auto* side_a = dynamic_cast<FinalDisplayFrameTapSink*>(
      controller.frame_tap(EditorScopeController::kPrimarySlot));
  auto* side_b = dynamic_cast<FinalDisplayFrameTapSink*>(
      controller.frame_tap(EditorScopeController::kComparisonSlot));
  ASSERT_NE(side_a, nullptr);
  ASSERT_NE(side_b, nullptr);
  int frame_requests = 0;
  QObject::connect(&controller, &EditorScopeController::FrameRequested, &controller,
                   [&frame_requests]() { ++frame_requests; });

  controller.SetProbePoints({{0, 0.5f, 0.25f}});
  SubmitProbeFrame(*side_a, 30);
  // No comparison: side B stages nothing for the probe.
  SubmitProbeFrame(*side_b, 30, {}, 200, 160);
  EXPECT_EQ(comparison->staged_count(), 0);
  EXPECT_FALSE(controller.probe_reads_slot(EditorScopeController::kComparisonSlot));
  frame_requests = 0;

  controller.SetComparisonActive(true);
  EXPECT_TRUE(controller.probe_reads_slot(EditorScopeController::kComparisonSlot));
  // Side B holds no staged frame of the photograph: the probe asks for one.
  EXPECT_EQ(frame_requests, 1);
  SubmitProbeFrame(*side_b, 31, {}, 200, 160);
  EXPECT_EQ(comparison->staged_count(), 1);
  EditorScopeControllerTestPeer peer(controller);
  peer.Poll();
  const auto readings = FinishProbeReadsBySlot(controller);
  ASSERT_EQ(readings[EditorScopeController::kPrimarySlot].size(), 1U);
  ASSERT_EQ(readings[EditorScopeController::kComparisonSlot].size(), 1U);
  // Side A: pixel (50, 20) of its 100 x 80 frame; side B: pixel (100, 40) of its 200 x 160 frame.
  const auto& a = readings[EditorScopeController::kPrimarySlot].front();
  const auto& b = readings[EditorScopeController::kComparisonSlot].front();
  EXPECT_TRUE(a.inside);
  EXPECT_FLOAT_EQ(a.value.red, 0.050f);
  EXPECT_FLOAT_EQ(a.value.green, 0.020f);
  EXPECT_TRUE(b.inside);
  EXPECT_FLOAT_EQ(b.value.red, 0.100f);
  EXPECT_FLOAT_EQ(b.value.green, 0.040f);
  EXPECT_FLOAT_EQ(b.column, 100.0f / 199.0f);

  // A new frame of side B is read; side A's frame is not read again.
  const auto reads_a = primary->read_pixels().size();
  const auto reads_b = comparison->read_pixels().size();
  SubmitProbeFrame(*side_b, 32, {}, 200, 160);
  peer.Poll();
  (void)FinishProbeReadsBySlot(controller);
  EXPECT_EQ(primary->read_pixels().size(), reads_a);
  EXPECT_EQ(comparison->read_pixels().size(), reads_b + 1);

  // The comparison ends: side B stages and reads nothing; side A keeps reading.
  controller.SetComparisonActive(false);
  EXPECT_FALSE(controller.probe_reads_slot(EditorScopeController::kComparisonSlot));
  SubmitProbeFrame(*side_b, 33, {}, 200, 160);
  EXPECT_EQ(comparison->staged_count(), 2);
  SubmitProbeFrame(*side_a, 33);
  peer.Poll();
  const auto after = FinishProbeReadsBySlot(controller);
  EXPECT_EQ(after[EditorScopeController::kPrimarySlot].size(), 1U);
  EXPECT_TRUE(after[EditorScopeController::kComparisonSlot].empty());
  EXPECT_EQ(comparison->read_pixels().size(), reads_b + 1);
}

namespace {

// Stages like ProbingAnalyzer and gives host copies (ReadProbeImage): the codes of pixel (x, y)
// are R = 16 x, G = 16 y, B = 32768. It counts the copies and the kernel reads.
class CopyingAnalyzer final : public IScopeAnalyzer {
 public:
  auto StageFrame(const FinalDisplayFrameView& frame, const ScopeRequest&)
      -> FinalDisplayFrameView override {
    FinalDisplayFrameView staged = frame;
    staged.image.resource        = std::make_shared<int>(2);
    staged.ready_signal.resource = std::make_shared<int>(2);
    return staged;
  }

  void               SubmitFrame(const FinalDisplayFrameView&, const ScopeRequest&) override {}
  auto               GetLatestOutput() -> ScopeOutputSet override { return {}; }
  void               ResizeResources(const ScopeRequest&) override {}
  void               ReleaseResources() override {}

  [[nodiscard]] auto SupportsProbeSampling() const -> bool override { return true; }

  auto               SampleProbes(const FinalDisplayFrameView&, const std::vector<ScopeProbePixel>&)
      -> std::vector<ScopeProbeValue> override {
    ++kernel_reads;
    return {};
  }

  auto ReadProbeImage(const FinalDisplayFrameView& frame)
      -> std::shared_ptr<const ScopeProbeImage> override {
    ++copies;
    auto codes = std::make_shared<std::vector<std::uint16_t>>(
        static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height) * 4U);
    for (int y = 0; y < frame.height; ++y) {
      for (int x = 0; x < frame.width; ++x) {
        auto* texel = codes->data() + (static_cast<std::size_t>(y) * frame.width + x) * 4U;
        texel[0]    = static_cast<std::uint16_t>(16 * x);
        texel[1]    = static_cast<std::uint16_t>(16 * y);
        texel[2]    = 32768;
      }
    }
    auto image    = std::make_shared<ScopeProbeImage>();
    image->width  = frame.width;
    image->height = frame.height;
    image->codes  = codes->data();
    image->owner  = codes;
    return image;
  }

  void            ReleaseProbeImages() override { ++copy_releases; }

  std::atomic_int copies{0};
  std::atomic_int kernel_reads{0};
  std::atomic_int copy_releases{0};
};

/// The red of pixel column @p x in a copy of CopyingAnalyzer (inside the frame).
auto CopyRed(int x) -> float { return static_cast<float>(16 * x) / 65535.0f; }

}  // namespace

// Host copies (#1388): with a copy of the staged frame, a move of the points reads at once, in
// SetProbePoints, without the probe worker; a new staged frame gets a new copy.
TEST(EditorScopeControllerTest, HostCopyReadsThePointsBeforeSetProbePointsReturns) {
  auto                  analyzer = std::make_shared<CopyingAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.SetScopeMask(0U);
  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  controller.SetProbePoints({{0, 0.5f, 0.25f}});
  SubmitProbeFrame(*tap, 30);
  EditorScopeControllerTestPeer peer(controller);
  peer.Poll();
  auto readings = FinishProbeReads(controller);
  ASSERT_EQ(readings.size(), 1U);
  EXPECT_TRUE(readings[0].inside);
  EXPECT_NEAR(readings[0].value.red, CopyRed(50), 1e-6);
  EXPECT_FLOAT_EQ(readings[0].column, 50.0f / 99.0f);
  EXPECT_EQ(analyzer->copies.load(), 1);
  EXPECT_EQ(analyzer->kernel_reads.load(), 0);

  std::vector<ColorProbeReading> at_once;
  QObject::connect(&controller, &EditorScopeController::ProbeReadingsReady, &controller,
                   [&at_once](int, const std::vector<ColorProbeReading>& next) { at_once = next; });
  controller.SetProbePoints({{0, 0.25f, 0.5f}});
  // No event ran: the reading came from the copy, in the call.
  ASSERT_EQ(at_once.size(), 1U);
  EXPECT_EQ(at_once[0].point, (ColorProbePoint{0, 0.25f, 0.5f}));
  EXPECT_NEAR(at_once[0].value.red, CopyRed(25), 1e-6);
  (void)FinishProbeReads(controller);
  EXPECT_EQ(analyzer->copies.load(), 1);

  // A new frame: the copy of the previous frame reads at once, and the new frame is copied.
  SubmitProbeFrame(*tap, 31);
  peer.Poll();
  (void)FinishProbeReads(controller);
  EXPECT_EQ(analyzer->copies.load(), 2);
  EXPECT_EQ(analyzer->kernel_reads.load(), 0);

  // Without points the analyzer frees the memory of its copies.
  EXPECT_EQ(analyzer->copy_releases.load(), 0);
  controller.SetProbePoints({});
  peer.ProbePool().waitForDone();
  EXPECT_EQ(analyzer->copy_releases.load(), 1);
}

// Until the copy of a new frame is there, the copy of the previous frame (a zoomed region) reads
// only the points in its region; the new copy then reads them all.
TEST(EditorScopeControllerTest, CopyOfAnOlderFrameReadsOnlyThePointsInItsRegion) {
  auto                  analyzer = std::make_shared<CopyingAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.SetScopeMask(0U);
  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  controller.SetProbePoints({{0, 0.75f, 0.75f}});
  SubmitProbeFrame(*tap, 30, FrameRoiRect{0.5f, 0.5f, 0.5f, 0.5f});
  EditorScopeControllerTestPeer peer(controller);
  peer.Poll();
  (void)FinishProbeReads(controller);
  ASSERT_EQ(analyzer->copies.load(), 1);

  // The whole image is staged; its copy is not there yet.
  SubmitProbeFrame(*tap, 31);
  std::vector<ColorProbeReading> at_once;
  const auto                     connection = QObject::connect(
      &controller, &EditorScopeController::ProbeReadingsReady, &controller,
      [&at_once](int, const std::vector<ColorProbeReading>& next) { at_once = next; });
  controller.SetProbePoints({{0, 0.75f, 0.75f}, {1, 0.25f, 0.25f}});
  QObject::disconnect(connection);
  // Pin 1 lies outside the region of the older copy: it waits for the new copy.
  ASSERT_EQ(at_once.size(), 1U);
  EXPECT_EQ(at_once[0].point.number, 0);
  EXPECT_NEAR(at_once[0].value.red, CopyRed(50), 1e-6);

  const auto readings = FinishProbeReads(controller);
  EXPECT_EQ(analyzer->copies.load(), 2);
  ASSERT_EQ(readings.size(), 2U);
  EXPECT_TRUE(readings[0].inside);
  EXPECT_NEAR(readings[0].value.red, CopyRed(75), 1e-6);
  EXPECT_TRUE(readings[1].inside);
  EXPECT_NEAR(readings[1].value.red, CopyRed(25), 1e-6);
}

// The copy reads the clamped 3 x 3 mean around a pixel, at an edge only the pixels inside.
TEST(ScopeProbeImageTest, SampleIsTheMeanOfThePixelsAroundThePointInTheImage) {
  constexpr int              kWidth  = 3;
  constexpr int              kHeight = 2;
  std::vector<std::uint16_t> codes(kWidth * kHeight * 4, 0);
  // Red codes 0, 1000, 2000 on the first row and 3000, 4000, 5000 on the second.
  for (int i = 0; i < kWidth * kHeight; ++i) {
    codes[static_cast<std::size_t>(i) * 4U] = static_cast<std::uint16_t>(1000 * i);
  }
  ScopeProbeImage image;
  image.width  = kWidth;
  image.height = kHeight;
  image.codes  = codes.data();
  EXPECT_NEAR(image.Sample({0, 0}).red, (0 + 1000 + 3000 + 4000) / 4.0 / 65535.0, 1e-7);
  EXPECT_NEAR(image.Sample({1, 1}).red, 15000.0 / 6.0 / 65535.0, 1e-7);
  EXPECT_FLOAT_EQ(ScopeProbeImage{}.Sample({0, 0}).red, 0.0f);
}

// An analyzer without a probe kernel keeps the probe off.
TEST(EditorScopeControllerTest, AnalyzerWithoutProbeSamplingKeepsTheProbeOff) {
  auto                  analyzer = std::make_shared<StagingRecordingAnalyzer>();
  EditorScopeController controller(analyzer);
  controller.SetImageIdentity(42, 3);
  controller.SetScopeMask(0U);
  EXPECT_FALSE(controller.probe_supported());
  controller.SetProbePoints({{0, 0.5f, 0.5f}});
  EXPECT_TRUE(controller.probe_points().empty());
  auto* tap = dynamic_cast<FinalDisplayFrameTapSink*>(controller.frame_sink());
  ASSERT_NE(tap, nullptr);
  SubmitProbeFrame(*tap, 30);
  EXPECT_TRUE(analyzer->staged_inputs().empty());
}

// The pixel of an image UV point (#1388): at fit the frame covers the whole image; zoomed in, a
// region frame covers part of it, and a point outside that part has no pixel.
TEST(ScopeProbePixelTest, FullFrameMapsTheWholeImage) {
  EXPECT_EQ(ScopeProbePixelOfImageUv(0.0f, 0.0f, 2560, 1707, {}), (ScopeProbePixel{0, 0}));
  EXPECT_EQ(ScopeProbePixelOfImageUv(0.5f, 0.5f, 2560, 1707, {}), (ScopeProbePixel{1280, 853}));
  // The right and bottom edges belong to the last pixel.
  EXPECT_EQ(ScopeProbePixelOfImageUv(1.0f, 1.0f, 2560, 1707, {}), (ScopeProbePixel{2559, 1706}));
  EXPECT_FALSE(ScopeProbePixelOfImageUv(-0.01f, 0.5f, 2560, 1707, {}).has_value());
  EXPECT_FALSE(ScopeProbePixelOfImageUv(0.5f, 1.01f, 2560, 1707, {}).has_value());
}

TEST(ScopeProbePixelTest, RegionFrameMapsThroughItsRegion) {
  const FrameRoiRect roi{0.25f, 0.5f, 0.5f, 0.25f};
  EXPECT_EQ(ScopeProbePixelOfImageUv(0.25f, 0.5f, 1600, 900, roi), (ScopeProbePixel{0, 0}));
  EXPECT_EQ(ScopeProbePixelOfImageUv(0.5f, 0.625f, 1600, 900, roi), (ScopeProbePixel{800, 450}));
  EXPECT_EQ(ScopeProbePixelOfImageUv(0.75f, 0.75f, 1600, 900, roi), (ScopeProbePixel{1599, 899}));
  EXPECT_FALSE(ScopeProbePixelOfImageUv(0.2f, 0.6f, 1600, 900, roi).has_value());
  EXPECT_FALSE(ScopeProbePixelOfImageUv(0.5f, 0.8f, 1600, 900, roi).has_value());
}

TEST(ScopeProbePixelTest, EmptyFrameOrRegionHasNoPixel) {
  EXPECT_FALSE(ScopeProbePixelOfImageUv(0.5f, 0.5f, 0, 100, {}).has_value());
  EXPECT_FALSE(
      ScopeProbePixelOfImageUv(0.5f, 0.5f, 100, 100, {0.0f, 0.0f, 0.0f, 1.0f}).has_value());
}

}  // namespace altraw::ui::test
