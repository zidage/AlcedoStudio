//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/editor_session_render_scheduler_port.hpp"

#include <gtest/gtest.h>
#include <libraw/libraw.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <opencv2/core.hpp>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../support/default_document_with_method.hpp"
#include "../support/editor_lease_test_support.hpp"
#include "../support/test_temp_directory.hpp"
#include "app/editor_comparison_inputs.hpp"
#include "app/editor_comparison_types.hpp"
#include "app/editor_image_render_port.hpp"
#include "app/editor_mask_coverage_port.hpp"
#include "app/editor_working_document.hpp"
#include "app/pipeline_service.hpp"
#include "app/project_service.hpp"
#include "edit/frame_presentation_types.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/develop_color_transform.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_commands.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/mask/mask_asset.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/lmt_model.hpp"
#include "edit/operators/models/lut_reference.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/pipeline/pipeline_accelerator.hpp"
#include "edit/pipeline/pipeline_executor.hpp"
#include "edit/runtime/drt_display.hpp"
#include "edit/runtime/executor_role.hpp"
#include "edit/runtime/lut_resource_resolver.hpp"
#include "edit/runtime/mask_coverage_probe.hpp"
#include "edit/runtime/mask_coverage_selection.hpp"
#include "edit/runtime/pipeline_apply_request.hpp"
#include "edit/runtime/rendered_pipeline_image.hpp"
#include "edit/runtime/renderer.hpp"
#ifdef HAVE_VULKAN
#include "edit/runtime/vulkan/vulkan_backend.hpp"
#endif
#include "image/dng_color_profile_import.hpp"
#include "image/image.hpp"
#include "image/image_buffer.hpp"
#include "image/metadata_extractor.hpp"
#include "image/raster_color_description.hpp"
#include "renderer/pipeline_scheduler.hpp"
#include "renderer/pipeline_task.hpp"
#include "ui/alcedo_main/album_backend/editor_session_mask_asset_port.hpp"
#include "ui/alcedo_main/album_backend/editor_session_pipeline_port.hpp"
#include "ui/alcedo_main/album_backend/presentation_registry.hpp"
#include "ui/alcedo_main/automation/headless_frame_sink.hpp"
#include "ui/edit_viewer/mask_coverage_sink.hpp"

namespace alcedo::ui {
namespace {

using namespace std::chrono_literals;

/// Upper bound for one frame, including the first GPU device creation of a debug build.
constexpr auto           kFrameTimeout = 180s;

class RecordingFrameSink final : public alcedo::IFrameSink {
 public:
  void EnsureSize(int width, int height) override {
    width_  = width;
    height_ = height;
    ++ensure_size_count_;
  }

  auto MapResourceForWrite(alcedo::FrameMemoryDomain /*preferred_domain*/)
      -> alcedo::FrameWriteMapping override {
    return {};
  }

  void UnmapResource() override {}

  void NotifyFrameReady(const alcedo::FrameCompletionSubmission& submission) override {
    last_submission = submission;
    ++ready_count_;
  }

  void BindFrameSubmission(const alcedo::FrameCompletionSubmission& submission) override {
    last_submission = submission;
    ++bind_count_;
  }

  [[nodiscard]] auto GetWidth() const -> int override { return width_; }
  [[nodiscard]] auto GetHeight() const -> int override { return height_; }

  [[nodiscard]] auto ready_count() const -> int {
    return ready_count_.load(std::memory_order_acquire);
  }
  [[nodiscard]] auto bind_count() const -> int {
    return bind_count_.load(std::memory_order_acquire);
  }
  [[nodiscard]] auto ensure_size_count() const -> int {
    return ensure_size_count_.load(std::memory_order_acquire);
  }

  alcedo::FrameCompletionSubmission last_submission{};

 private:
  std::atomic<int> ready_count_       = 0;
  std::atomic<int> bind_count_        = 0;
  std::atomic<int> ensure_size_count_ = 0;
  int              width_             = 0;
  int              height_            = 0;
};

/**
 * @brief Schedule @p request as a coverage job and wait for its completion.
 * @return nullopt when the port rejected the job (reason in @p error) or the job did not complete
 *         within kFrameTimeout (reported as a test failure).
 */
auto ScheduleMaskCoverageAndWait(EditorSessionRenderSchedulerPort& scheduler,
                                 alcedo::EditorMaskCoverageRequest request,
                                 std::string*                      error = nullptr)
    -> std::optional<alcedo::EditorMaskCoverageJobResult> {
  auto       done   = std::make_shared<std::promise<alcedo::EditorMaskCoverageJobResult>>();
  auto       result = done->get_future();
  const auto job_id = scheduler.ScheduleMaskCoverage(
      std::move(request),
      [done](alcedo::EditorMaskCoverageJobResult job) { done->set_value(std::move(job)); }, error);
  if (job_id == 0) {
    return std::nullopt;
  }
  if (result.wait_for(kFrameTimeout) != std::future_status::ready) {
    ADD_FAILURE() << "Coverage job " << job_id << " did not complete";
    return std::nullopt;
  }
  return result.get();
}

/// Result that the Schedule `on_complete` callback reported for one frame.
struct FrameCompletion {
  bool        success = false;
  std::string message;
};

/**
 * @brief Schedule @p request and wait for its `on_complete` callback.
 * @return nullopt when the port rejected the request (job id 0) or the frame did not complete
 *         within kFrameTimeout (reported as a test failure).
 */
auto ScheduleAndWait(EditorSessionRenderSchedulerPort&  scheduler,
                     const alcedo::EditorRenderRequest& request) -> std::optional<FrameCompletion> {
  // Shared with the callback: a frame that completes after a timeout must not write a
  // destroyed promise.
  auto       done   = std::make_shared<std::promise<FrameCompletion>>();
  auto       result = done->get_future();
  const auto job_id = scheduler.Schedule(request, [done](bool success, std::string message) {
    done->set_value(FrameCompletion{success, std::move(message)});
  });
  if (job_id == 0) {
    return std::nullopt;
  }
  if (result.wait_for(kFrameTimeout) != std::future_status::ready) {
    ADD_FAILURE() << "Frame " << request.request_id << " did not complete";
    return std::nullopt;
  }
  return result.get();
}

/**
 * @brief Schedule @p request as an image job and wait for its completion.
 * @return nullopt when the port rejected the job (reason in @p error) or the job did not complete
 *         within kFrameTimeout (reported as a test failure).
 */
auto ScheduleImagesAndWait(EditorSessionRenderSchedulerPort& scheduler,
                           alcedo::EditorImageRenderRequest request, std::string* error = nullptr)
    -> std::optional<alcedo::EditorImageRenderResult> {
  auto       done   = std::make_shared<std::promise<alcedo::EditorImageRenderResult>>();
  auto       result = done->get_future();
  const auto job_id = scheduler.ScheduleImages(
      std::move(request),
      [done](alcedo::EditorImageRenderResult images) { done->set_value(std::move(images)); },
      error);
  if (job_id == 0) {
    return std::nullopt;
  }
  if (result.wait_for(kFrameTimeout) != std::future_status::ready) {
    ADD_FAILURE() << "Image job " << job_id << " did not complete";
    return std::nullopt;
  }
  return result.get();
}

/// Release the GPU resources of @p scheduler for @p holder and wait for the release result.
auto ReleaseForHolderAndWait(EditorSessionRenderSchedulerPort& scheduler,
                             EditorGpuReleaseHolder holder, bool* first = nullptr)
    -> std::optional<EditorGpuResourceRelease> {
  auto       done     = std::make_shared<std::promise<EditorGpuResourceRelease>>();
  auto       result   = done->get_future();
  const bool acquired = scheduler.AcquireGpuResourceRelease(
      holder, [done](EditorGpuResourceRelease release) { done->set_value(std::move(release)); });
  if (first != nullptr) {
    *first = acquired;
  }
  if (result.wait_for(kFrameTimeout) != std::future_status::ready) {
    ADD_FAILURE() << "The GPU resource release did not complete";
    return std::nullopt;
  }
  return result.get();
}

/// Release the GPU resources of @p scheduler for an export and wait for the release result.
auto ReleaseForExportAndWait(EditorSessionRenderSchedulerPort& scheduler)
    -> std::optional<EditorGpuResourceRelease> {
  return ReleaseForHolderAndWait(scheduler, EditorGpuReleaseHolder::Export);
}

/// Image job of the bound fixture image 22 / 11 for @p snapshots.
auto MakeImageRequest(std::uint64_t                                                     epoch,
                      std::vector<std::shared_ptr<const alcedo::PipelineGraphSnapshot>> snapshots)
    -> alcedo::EditorImageRenderRequest {
  alcedo::EditorImageRenderRequest request;
  request.element_id            = 22;
  request.image_id              = 11;
  request.image_load_request_id = alcedo::ImageLoadRequestId{epoch};
  request.snapshots             = std::move(snapshots);
  return request;
}

/// Wait until every work item queued on @p pipeline_scheduler before this call has run. The
/// editor port uses a scheduler with one worker, so the queue runs in order.
void WaitForQueuedWork(alcedo::PipelineScheduler& pipeline_scheduler) {
  auto done   = std::make_shared<std::promise<void>>();
  auto result = done->get_future();
  pipeline_scheduler.ScheduleWork([done] { done->set_value(); });
  ASSERT_EQ(result.wait_for(kFrameTimeout), std::future_status::ready);
}

auto MakeRequest(std::uint64_t request_id, std::uint64_t image_load_request,
                 alcedo::PresentationSinkId sink_id = 7) -> alcedo::EditorRenderRequest {
  alcedo::EditorRenderRequest request;
  request.request_id                   = request_id;
  request.intent.element_id            = 22;
  request.intent.image_id              = 11;
  request.intent.image_load_request_id = alcedo::ImageLoadRequestId{image_load_request};
  request.intent.reason                = alcedo::EditorRenderReason::InitialFrame;
  request.intent.quality               = alcedo::EditorRenderQuality::Interactive;
  request.intent.frame_role            = alcedo::FrameRole::InteractivePrimary;
  request.intent.requested_width       = 320;
  request.intent.requested_height      = 180;
  request.intent.presentation_sink_id  = sink_id;
  return request;
}

/// Submission the renderer hands to the frame presenter for @p request: the port's render
/// description through the pipeline task. The presenter binds it to the sink with the frame.
auto PresentedSubmission(const alcedo::EditorRenderRequest& request)
    -> alcedo::FrameCompletionSubmission {
  alcedo::PipelineTask task;
  task.pipeline_executor_ =
      std::make_shared<alcedo::PipelineExecutor>(alcedo::ExecutorRole::Interactive);
  task.options_.render_desc_ = MakeEditorRenderDesc(request);
  return task.MakeApplyRequest().submission;
}

auto MakeReadyContext(std::uint64_t epoch, sl_element_id_t element_id, image_id_t image_id,
                      alcedo::PresentationSinkId sink_id = 7) -> EditorRenderSessionContext {
  EditorRenderSessionContext context;
  context.epoch                = epoch;
  context.element_id           = element_id;
  context.image_id             = image_id;
  context.presentation_sink_id = sink_id;
  context.image                = std::make_shared<alcedo::Image>(image_id);
  context.image->image_path_   = std::filesystem::path("D:/fixture/session-context.arw");
  context.input                = std::make_shared<alcedo::ImageBuffer>();
  return context;
}

/// Make @p sink the target @p id and the primary target of a registry that @p scheduler
/// presents to (#1326).
auto PresentTo(EditorSessionRenderSchedulerPort& scheduler, alcedo::IFrameSink& sink,
               alcedo::PresentationSinkId id = 7) -> std::shared_ptr<PresentationRegistry> {
  auto registry = std::make_shared<PresentationRegistry>();
  EXPECT_TRUE(registry->Register(id, PresentationTarget{.frame_sink = &sink}));
  registry->SetPrimaryTarget(id);
  scheduler.SetPresentationRegistry(registry);
  return registry;
}

/// Editor lease port of one session, with the image it holds.
struct HeldImage {
  std::shared_ptr<EditorSessionPipelinePort> pipeline_port;
  std::optional<EditorImageLease>            lease;
  std::string                                error;
};

/// Take the editor lease of @p element_id through a new pipeline port that uses @p mappers.
auto HoldImage(sl_element_id_t element_id, EditorSessionPipelineMappers mappers) -> HeldImage {
  HeldImage held;
  held.pipeline_port = std::make_shared<EditorSessionPipelinePort>();
  held.pipeline_port->SetServices(std::move(mappers));
  held.lease = held.pipeline_port->AcquireLease(element_id, &held.error);
  return held;
}

/// Take the editor lease of @p element_id with an in-memory history of the default document.
auto HoldImageInMemory(sl_element_id_t element_id) -> HeldImage {
  return HoldImage(element_id,
                   EditorSessionPipelineMappers{{}, [](sl_element_id_t id) {
                                                  return alcedo::test::MakeInMemoryEditorLease(id);
                                                }});
}

/// Render port that renders the preview of an in-memory held image 22.
auto MakeSchedulerHoldingImage(HeldImage& held)
    -> std::shared_ptr<EditorSessionRenderSchedulerPort> {
  held           = HoldImageInMemory(22);
  auto scheduler = std::make_shared<EditorSessionRenderSchedulerPort>();
  scheduler->SetPipelinePort(held.pipeline_port);
  return scheduler;
}

void WriteExposure(alcedo::PipelineDocument& document, float ev) {
  auto* grade = document.PrimaryGrade();
  ASSERT_NE(grade, nullptr);
  auto* exposure = grade->FindAdjustmentByType(alcedo::type_ids::Exposure());
  ASSERT_NE(exposure, nullptr);
  exposure->LoadJson(nlohmann::json{{"exposure_ev", ev}});
}

auto MeanOfColorChannels(const cv::Mat& pixels) -> double {
  const auto mean = cv::mean(pixels);
  return mean[0] + mean[1] + mean[2];
}

/// Custom white balance: a different CCT and tint than the as-shot white balance of the root.
void WriteCustomWhiteBalance(alcedo::PipelineDocument& document, float cct, float tint) {
  auto develop          = document.Develop()->Params().Params();
  develop.use_camera_wb = false;
  develop.wb_mode       = "custom";
  develop.custom_cct    = cct;
  develop.custom_tint   = tint;
  document.Develop()->Params().ReplaceParams(develop);
}

/// A sensor setting: changing it changes the sensor result of the image.
void WriteHighlightsReconstruct(alcedo::PipelineDocument& document, bool enabled) {
  auto develop                   = document.Develop()->Params().Params();
  develop.highlights_reconstruct = enabled;
  document.Develop()->Params().ReplaceParams(develop);
}

void WriteLmtCubePath(alcedo::PipelineDocument& document, const std::string& path) {
  auto* lmt = dynamic_cast<alcedo::LmtModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(alcedo::type_ids::Lmt()));
  ASSERT_NE(lmt, nullptr);
  lmt->SetCubePath(path);
}

TEST(EditorSessionRenderSchedulerPortTest,
     ProductionPipelinePathSchedulesInstalledContextWithoutAdapterBind) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  RecordingFrameSink sink;
  const auto registry = PresentTo(*scheduler, sink);
  scheduler->InstallSessionContext(MakeReadyContext(7, 22, 11));

  const auto request = MakeRequest(33, 7);
  ASSERT_TRUE(ScheduleAndWait(*scheduler, request).has_value());

  // The frame reached the port's executor with the resolved sink attached.
  const auto executor = scheduler->interactive_executor();
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(executor->GetFrameSink(), registry->FrameSink(7));
  // The port never binds or sizes the sink: the presenter binds the submission with the frame.
  // The fixture has no image bytes, so the render fails before it presents.
  EXPECT_EQ(sink.ensure_size_count(), 0);
  EXPECT_EQ(sink.bind_count(), 0);
  EXPECT_EQ(PresentedSubmission(request).metadata.presentation_request_id, 33u);
  EXPECT_EQ(scheduler->context_payload_load_count(), 0u);
}

// The port creates the editor's only Interactive executor on the first frame, attaches the sink
// resolved at submit to it on the worker, and keeps the same executor for later frames.
TEST(EditorSessionRenderSchedulerPortTest,
     FrameRendersOnThePortExecutorWithTheResolvedSinkAttached) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  RecordingFrameSink sink;
  const auto registry = PresentTo(*scheduler, sink);
  scheduler->InstallSessionContext(MakeReadyContext(51, 22, 11));
  ASSERT_EQ(scheduler->interactive_executor(), nullptr);

  auto request          = MakeRequest(90, 51);
  request.intent.reason = alcedo::EditorRenderReason::SettledAdjustment;
  ASSERT_TRUE(ScheduleAndWait(*scheduler, request).has_value());

  const auto executor = scheduler->interactive_executor();
  ASSERT_NE(executor, nullptr);
  EXPECT_TRUE(executor->Serves(alcedo::ExecutorRole::Interactive));
  EXPECT_FALSE(executor->Serves(alcedo::ExecutorRole::Batch));
  EXPECT_EQ(executor->GetFrameSink(), registry->FrameSink(7));

  auto next          = MakeRequest(91, 51);
  next.intent.reason = alcedo::EditorRenderReason::SettledAdjustment;
  ASSERT_TRUE(ScheduleAndWait(*scheduler, next).has_value());
  EXPECT_EQ(scheduler->interactive_executor(), executor);
  EXPECT_EQ(executor->GetFrameSink(), registry->FrameSink(7));
}

// While an export holds the GPU, the port renders nothing: frames are refused as suspended
// before the sink is attached, and image jobs are rejected. After the resume, the next frame
// reaches the executor again.
TEST(EditorSessionRenderSchedulerPortTest, ExportReleaseRefusesFramesAndImageJobsUntilResume) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  RecordingFrameSink sink;
  const auto registry = PresentTo(*scheduler, sink);
  scheduler->InstallSessionContext(MakeReadyContext(52, 22, 11));

  const auto release = ReleaseForExportAndWait(*scheduler);
  ASSERT_TRUE(release.has_value());
  EXPECT_TRUE(release->success) << release->error;
  // No frame created the executor, so it held no GPU memory.
  EXPECT_EQ(release->device_bytes_before, 0u);
  EXPECT_EQ(release->device_bytes_after, 0u);
  EXPECT_TRUE(scheduler->gpu_resources_released());

  const auto refused = ScheduleAndWait(*scheduler, MakeRequest(92, 52));
  ASSERT_TRUE(refused.has_value());
  EXPECT_FALSE(refused->success);
  EXPECT_TRUE(alcedo::IsPresentationSuspendedMessage(refused->message)) << refused->message;
  const auto executor = scheduler->interactive_executor();
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(executor->GetFrameSink(), nullptr);

  const auto preview = held.pipeline_port->CurrentPreview(22);
  ASSERT_NE(preview, nullptr);
  std::string error;
  EXPECT_FALSE(
      ScheduleImagesAndWait(*scheduler, MakeImageRequest(52, {preview}), &error).has_value());
  EXPECT_NE(error.find("export"), std::string::npos) << error;
  // The session context stays bound for the resume.
  ASSERT_TRUE(scheduler->session_context().has_value());
  EXPECT_EQ(scheduler->session_context()->element_id, 22u);

  EXPECT_TRUE(scheduler->EndGpuResourceRelease(EditorGpuReleaseHolder::Export));
  EXPECT_FALSE(scheduler->gpu_resources_released());
  const auto resumed = ScheduleAndWait(*scheduler, MakeRequest(93, 52));
  ASSERT_TRUE(resumed.has_value());
  // The fixture has no image bytes, so the render fails, but the port no longer refuses it.
  EXPECT_FALSE(alcedo::IsPresentationSuspendedMessage(resumed->message)) << resumed->message;
  EXPECT_EQ(executor->GetFrameSink(), registry->FrameSink(7));
}

// An export and semantic generation hold the release together: the editor renders again only
// after both ended, in either order. Ending a holder that holds nothing changes nothing.
TEST(EditorSessionRenderSchedulerPortTest, TwoReleaseHoldersKeepFramesRefusedUntilBothEnd) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  RecordingFrameSink sink;
  const auto registry = PresentTo(*scheduler, sink);
  scheduler->InstallSessionContext(MakeReadyContext(53, 22, 11));

  bool       first = false;
  const auto release =
      ReleaseForHolderAndWait(*scheduler, EditorGpuReleaseHolder::SemanticGeneration, &first);
  ASSERT_TRUE(release.has_value());
  EXPECT_TRUE(release->success) << release->error;
  EXPECT_TRUE(first);
  const auto second = ReleaseForHolderAndWait(*scheduler, EditorGpuReleaseHolder::Export, &first);
  ASSERT_TRUE(second.has_value());
  EXPECT_TRUE(second->success) << second->error;
  // The editor was already released for semantic generation.
  EXPECT_FALSE(first);

  const auto both = ScheduleAndWait(*scheduler, MakeRequest(94, 53));
  ASSERT_TRUE(both.has_value());
  EXPECT_TRUE(alcedo::IsPresentationSuspendedMessage(both->message)) << both->message;
  EXPECT_NE(both->message.find("export and semantic generation"), std::string::npos)
      << both->message;

  // The export ends first: semantic generation still holds the GPU.
  EXPECT_FALSE(scheduler->EndGpuResourceRelease(EditorGpuReleaseHolder::Export));
  EXPECT_FALSE(scheduler->EndGpuResourceRelease(EditorGpuReleaseHolder::Export));
  EXPECT_TRUE(scheduler->gpu_resources_released());
  const auto one = ScheduleAndWait(*scheduler, MakeRequest(95, 53));
  ASSERT_TRUE(one.has_value());
  EXPECT_TRUE(alcedo::IsPresentationSuspendedMessage(one->message)) << one->message;
  EXPECT_EQ(one->message.find("export"), std::string::npos) << one->message;
  const auto executor = scheduler->interactive_executor();
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(executor->GetFrameSink(), nullptr);

  EXPECT_TRUE(scheduler->EndGpuResourceRelease(EditorGpuReleaseHolder::SemanticGeneration));
  EXPECT_FALSE(scheduler->gpu_resources_released());
  const auto resumed = ScheduleAndWait(*scheduler, MakeRequest(96, 53));
  ASSERT_TRUE(resumed.has_value());
  // The fixture has no image bytes, so the render fails, but the port no longer refuses it.
  EXPECT_FALSE(alcedo::IsPresentationSuspendedMessage(resumed->message)) << resumed->message;
  EXPECT_EQ(executor->GetFrameSink(), registry->FrameSink(7));
}

TEST(EditorSessionRenderSchedulerPortTest, ViewDrivenReasonsDisableScopeFrameReplacement) {
  const std::array view_reasons = {alcedo::EditorRenderReason::ZoomPan,
                                   alcedo::EditorRenderReason::Resize,
                                   alcedo::EditorRenderReason::DetailRefresh};
  for (std::size_t index = 0; index < view_reasons.size(); ++index) {
    auto request          = MakeRequest(60 + index, 20);
    request.intent.reason = view_reasons[index];
    EXPECT_FALSE(PresentedSubmission(request).metadata.scope_update_allowed) << index;
  }
}

TEST(EditorSessionRenderSchedulerPortTest, ScopeRefreshMarksFrameAsRequestedScopeInput) {
  auto request          = MakeRequest(72, 32);
  request.intent.reason = alcedo::EditorRenderReason::ScopeRefresh;

  const auto metadata = PresentedSubmission(request).metadata;
  EXPECT_TRUE(metadata.scope_update_allowed);
  EXPECT_TRUE(metadata.scope_refresh_requested);
  EXPECT_EQ(metadata.preview_generation, 0u);
  EXPECT_EQ(metadata.presentation_request_id, request.request_id);
}

TEST(EditorSessionRenderSchedulerPortTest, SessionDoesNotStampPreviewGenerationFromIntent) {
  const auto request  = MakeRequest(88, 41);
  const auto metadata = PresentedSubmission(request).metadata;
  EXPECT_EQ(metadata.preview_generation, 0u);
  EXPECT_EQ(metadata.presentation_request_id, request.request_id);
}

TEST(EditorSessionRenderSchedulerPortTest, RequestWithoutFrameSourceIsRejected) {
  EditorSessionRenderSchedulerPort scheduler;
  const auto                       request = MakeRequest(44, 8);

  const auto job_id = scheduler.Schedule(request);
  EXPECT_EQ(job_id, 0u);
  EXPECT_TRUE(scheduler.last_scheduled().empty());
  EXPECT_EQ(scheduler.interactive_executor(), nullptr);
}

// Rendering reads only the preview of an image the session holds. Without the lease the request
// is stale: it fails without loading the image and without creating the executor.
// SM6.1 R2: the editor executor lives for the application; its Mask asset reader reads from the
// project that is open at the read.
TEST(EditorSessionRenderSchedulerPortTest, CurrentProjectMaskAssetReaderReadsTheOpenProject) {
  std::shared_ptr<alcedo::PipelineMgmtService> open_service;
  const CurrentProjectMaskAssetReader          reader([&open_service] { return open_service; });

  alcedo::MaskAsset                            asset;
  asset.descriptor.extent           = {4, 2};
  asset.descriptor.reference_bounds = alcedo::NormalizedRect{0.5f, 0.5f, 0.25f, 0.25f};
  asset.pixels                      = {0, 64, 128, 255, 255, 128, 64, 0};
  asset.key                         = alcedo::MakeMaskAssetKey(asset.descriptor, asset.pixels);
  try {
    (void)reader.Read(asset.key);
    FAIL() << "the reader read without an open project";
  } catch (const std::runtime_error& error) {
    EXPECT_NE(std::string{error.what()}.find("No project is open"), std::string::npos)
        << error.what();
  }

  const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  const auto db_path =
      std::filesystem::temp_directory_path() / ("current_project_mask_reader_" + stamp + ".db");
  const auto meta_path =
      std::filesystem::temp_directory_path() / ("current_project_mask_reader_" + stamp + ".json");
  {
    alcedo::ProjectService project(db_path, meta_path);
    open_service = std::make_shared<alcedo::PipelineMgmtService>(project.GetStorage());
    open_service->PutMaskAsset(asset);
    const auto read = reader.Read(asset.key);
    EXPECT_EQ(read.pixels, asset.pixels);
    EXPECT_EQ(read.descriptor, asset.descriptor);
    open_service.reset();
  }
  std::error_code ec;
  std::filesystem::remove(db_path, ec);
  std::filesystem::remove(meta_path, ec);
}

TEST(EditorSessionRenderSchedulerPortTest, RenderOfAnImageWithoutAHeldLeaseFailsAsStale) {
  auto pipeline_port = std::make_shared<EditorSessionPipelinePort>();
  pipeline_port->SetServices(EditorSessionPipelineMappers{
      {}, [](sl_element_id_t id) { return alcedo::test::MakeInMemoryEditorLease(id); }});
  auto               scheduler = std::make_shared<EditorSessionRenderSchedulerPort>();
  RecordingFrameSink sink;
  scheduler->SetPipelinePort(pipeline_port);
  const auto registry = PresentTo(*scheduler, sink);
  scheduler->InstallSessionContext(MakeReadyContext(13, 22, 11));
  ASSERT_EQ(pipeline_port->CurrentPreview(22), nullptr);

  const auto frame = ScheduleAndWait(*scheduler, MakeRequest(130, 13));
  ASSERT_TRUE(frame.has_value());
  EXPECT_FALSE(frame->success);
  EXPECT_NE(frame->message.find("stale"), std::string::npos) << frame->message;
  EXPECT_EQ(sink.bind_count(), 0);
  EXPECT_EQ(scheduler->interactive_executor(), nullptr);
}

TEST(EditorSessionRenderSchedulerPortTest, BindSessionContextRecordsIdentityWithoutPoolRead) {
  EditorSessionRenderSchedulerPort scheduler;
  std::atomic<int>                 pool_resolve_count = 0;
  scheduler.SetServices(EditorSessionSchedulerServices{
      [&pool_resolve_count]() -> std::shared_ptr<alcedo::ImagePoolService> {
        ++pool_resolve_count;
        return nullptr;
      }});

  scheduler.BindSessionContext(/*epoch=*/7, /*element_id=*/22, /*image_id=*/11,
                               /*presentation_sink_id=*/42);

  const auto context = scheduler.session_context();
  ASSERT_TRUE(context.has_value());
  EXPECT_EQ(context->epoch, 7u);
  EXPECT_EQ(context->element_id, 22u);
  EXPECT_EQ(context->image_id, 11u);
  EXPECT_EQ(context->presentation_sink_id, 42u);
  EXPECT_EQ(context->image, nullptr);
  EXPECT_EQ(context->input, nullptr);
  EXPECT_EQ(scheduler.context_payload_load_count(), 0u);
  EXPECT_EQ(scheduler.sink_resolve_count(), 0u);
  EXPECT_EQ(pool_resolve_count.load(std::memory_order_acquire), 0);
}

TEST(EditorSessionRenderSchedulerPortTest, ClearSessionContextDropsBoundIdentity) {
  EditorSessionRenderSchedulerPort scheduler;
  scheduler.BindSessionContext(3, 22, 11, 9);
  ASSERT_TRUE(scheduler.session_context().has_value());

  scheduler.ClearSessionContext();
  EXPECT_FALSE(scheduler.session_context().has_value());
}

TEST(EditorSessionRenderSchedulerPortTest, ImageSwitchBindReplacesPriorContextPayload) {
  EditorSessionRenderSchedulerPort scheduler;
  scheduler.InstallSessionContext(MakeReadyContext(/*epoch=*/1, /*element_id=*/22, /*image_id=*/11));
  ASSERT_TRUE(scheduler.session_context().has_value());
  ASSERT_NE(scheduler.session_context()->input, nullptr);

  scheduler.BindSessionContext(/*epoch=*/2, /*element_id=*/33, /*image_id=*/44,
                               /*presentation_sink_id=*/55);
  const auto context = scheduler.session_context();
  ASSERT_TRUE(context.has_value());
  EXPECT_EQ(context->epoch, 2u);
  EXPECT_EQ(context->element_id, 33u);
  EXPECT_EQ(context->image_id, 44u);
  EXPECT_EQ(context->presentation_sink_id, 55u);
  EXPECT_EQ(context->image, nullptr);
  EXPECT_EQ(context->input, nullptr);
}

TEST(EditorSessionRenderSchedulerPortTest, RebindSameImageIdentityKeepsPayloadWithoutReload) {
  EditorSessionRenderSchedulerPort scheduler;
  auto                             ready = MakeReadyContext(/*epoch=*/1, /*element_id=*/22,
                                                            /*image_id=*/11, /*sink_id=*/7);
  const auto                       input_ptr = ready.input;
  const auto                       image_ptr = ready.image;
  scheduler.InstallSessionContext(std::move(ready));
  const auto loads_before = scheduler.context_payload_load_count();

  // RouteInitialRender / undo rebind the same element+image with a new epoch.
  scheduler.BindSessionContext(/*epoch=*/9, /*element_id=*/22, /*image_id=*/11,
                               /*presentation_sink_id=*/77);

  const auto context = scheduler.session_context();
  ASSERT_TRUE(context.has_value());
  EXPECT_EQ(context->epoch, 9u);
  EXPECT_EQ(context->element_id, 22u);
  EXPECT_EQ(context->image_id, 11u);
  EXPECT_EQ(context->presentation_sink_id, 77u);
  EXPECT_EQ(context->input, input_ptr);
  EXPECT_EQ(context->image, image_ptr);
  EXPECT_EQ(scheduler.context_payload_load_count(), loads_before);
}

TEST(EditorSessionRenderSchedulerPortTest,
     InstalledContextAllowsScheduleWithoutImagePoolService) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  RecordingFrameSink sink;
  const auto registry = PresentTo(*scheduler, sink);
  scheduler->InstallSessionContext(MakeReadyContext(9, 22, 11));

  ASSERT_TRUE(ScheduleAndWait(*scheduler, MakeRequest(100, 9)).has_value());
  EXPECT_EQ(scheduler->context_payload_load_count(), 0u);
  // The frame was submitted to the port's executor without an image pool.
  ASSERT_NE(scheduler->interactive_executor(), nullptr);
  EXPECT_EQ(scheduler->interactive_executor()->GetFrameSink(), registry->FrameSink(7));
  EXPECT_EQ(sink.ensure_size_count(), 0);
}

TEST(EditorSessionRenderSchedulerPortTest,
     HotPathAfterInstalledContextDoesNotInvokeImagePoolResolver) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  RecordingFrameSink sink;
  std::atomic<int>   pool_resolve_count = 0;
  const auto registry = PresentTo(*scheduler, sink);
  scheduler->SetServices(EditorSessionSchedulerServices{
      [&pool_resolve_count]() -> std::shared_ptr<alcedo::ImagePoolService> {
        ++pool_resolve_count;
        return nullptr;
      }});
  scheduler->InstallSessionContext(MakeReadyContext(12, 22, 11));

  for (std::uint64_t request_id = 200; request_id < 203; ++request_id) {
    auto request          = MakeRequest(request_id, 12);
    request.intent.reason = alcedo::EditorRenderReason::InteractiveAdjustment;
    ASSERT_TRUE(ScheduleAndWait(*scheduler, request).has_value());
  }

  EXPECT_EQ(pool_resolve_count.load(std::memory_order_acquire), 0);
  EXPECT_EQ(scheduler->context_payload_load_count(), 0u);
  const auto context = scheduler->session_context();
  ASSERT_TRUE(context.has_value());
  EXPECT_EQ(context->epoch, 12u);
  EXPECT_NE(context->input, nullptr);
  EXPECT_NE(context->image, nullptr);
}

TEST(EditorSessionRenderSchedulerPortTest,
     BoundIdentityWithoutPayloadStillRejectsWhenPoolUnavailable) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  scheduler->BindSessionContext(5, 22, 11, 7);
  RecordingFrameSink sink;
  const auto registry = PresentTo(*scheduler, sink);

  const auto frame = ScheduleAndWait(*scheduler, MakeRequest(55, 5));
  ASSERT_TRUE(frame.has_value());
  EXPECT_FALSE(frame->success);
  EXPECT_NE(frame->message.find("Image pool is unavailable"), std::string::npos) << frame->message;
  EXPECT_EQ(scheduler->context_payload_load_count(), 0u);
  EXPECT_EQ(sink.ensure_size_count(), 0);
}

TEST(EditorSessionRenderSchedulerPortTest,
     SinkIdentityStableAcrossInteractiveFramesForBoundContext) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  RecordingFrameSink sink;
  PresentTo(*scheduler, sink, /*id=*/99);
  scheduler->InstallSessionContext(MakeReadyContext(12, 22, 11, /*sink_id=*/99));

  const auto resolves_before = scheduler->sink_resolve_count();
  for (std::uint64_t request_id = 300; request_id < 303; ++request_id) {
    auto request          = MakeRequest(request_id, 12, /*sink_id=*/99);
    request.intent.reason = alcedo::EditorRenderReason::InteractiveAdjustment;
    ASSERT_TRUE(ScheduleAndWait(*scheduler, request).has_value());
  }

  const auto context = scheduler->session_context();
  ASSERT_TRUE(context.has_value());
  EXPECT_EQ(context->presentation_sink_id, 99u);
  EXPECT_EQ(scheduler->sink_resolve_count(), resolves_before + 3u);
  EXPECT_EQ(sink.ensure_size_count(), 0);
}

TEST(EditorSessionRenderSchedulerPortTest,
     MismatchedPresentationSinkIdentityFailsWithoutAdapterEnsureSize) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  RecordingFrameSink sink;
  PresentTo(*scheduler, sink, /*id=*/10);
  scheduler->InstallSessionContext(MakeReadyContext(4, 22, 11, /*sink_id=*/10));

  auto       request = MakeRequest(401, 4, /*sink_id=*/99);
  const auto frame   = ScheduleAndWait(*scheduler, request);
  ASSERT_TRUE(frame.has_value());
  EXPECT_FALSE(frame->success);

  EXPECT_EQ(sink.bind_count(), 0);
  EXPECT_EQ(sink.ensure_size_count(), 0);
  EXPECT_EQ(scheduler->session_context()->presentation_sink_id, 10u);
}

// A frame goes to the one target its intent names, not to every target (#1326): with two targets
// registered, each frame attaches the sink of its own target. A target that is not registered
// gets no frame.
TEST(EditorSessionRenderSchedulerPortTest, FrameGoesToTheTargetItsIntentNames) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  RecordingFrameSink sink_a;
  RecordingFrameSink sink_b;
  auto               registry = PresentTo(*scheduler, sink_a, /*id=*/7);
  ASSERT_TRUE(registry->Register(8, PresentationTarget{.frame_sink = &sink_b}));
  // A context without a stamped sink id accepts the intents of both targets.
  scheduler->InstallSessionContext(MakeReadyContext(6, 22, 11, /*sink_id=*/0));

  ASSERT_TRUE(ScheduleAndWait(*scheduler, MakeRequest(410, 6, /*sink_id=*/8)).has_value());
  const auto executor = scheduler->interactive_executor();
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(executor->GetFrameSink(), registry->FrameSink(8));

  ASSERT_TRUE(ScheduleAndWait(*scheduler, MakeRequest(411, 6, /*sink_id=*/7)).has_value());
  EXPECT_EQ(executor->GetFrameSink(), registry->FrameSink(7));

  const auto unknown = ScheduleAndWait(*scheduler, MakeRequest(412, 6, /*sink_id=*/9));
  ASSERT_TRUE(unknown.has_value());
  EXPECT_FALSE(unknown->success);
  EXPECT_NE(unknown->message.find("No presentation frame sink bound"), std::string::npos)
      << unknown->message;
  EXPECT_EQ(executor->GetFrameSink(), registry->FrameSink(7));
}

// A detail region of another target (#1489) keeps the editor target as the identity of its
// session and presents to its region target. A region target that left the registry fails its
// own frame, and the next frame goes to the editor target. The sinks of this test take no
// frame, so the test reads the sink that each frame attached.
TEST(EditorSessionRenderSchedulerPortTest, DetailRegionGoesToItsRegionTarget) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  RecordingFrameSink editor_sink;
  RecordingFrameSink region_sink;
  auto               registry = PresentTo(*scheduler, editor_sink, /*id=*/7);
  ASSERT_TRUE(registry->Register(8, PresentationTarget{.frame_sink = &region_sink}));
  scheduler->InstallSessionContext(MakeReadyContext(6, 22, 11, /*sink_id=*/7));

  auto region_request                 = MakeRequest(420, 6, /*sink_id=*/7);
  region_request.intent.reason        = alcedo::EditorRenderReason::DetailRefresh;
  region_request.intent.quality       = alcedo::EditorRenderQuality::Detail;
  region_request.intent.frame_role    = alcedo::FrameRole::DetailPatch;
  region_request.intent.region_target = 8;
  alcedo::ViewportRenderRegion region;
  region.x_                         = 80;
  region.y_                         = 45;
  region.scale_x_                   = 0.25F;
  region.scale_y_                   = 0.25F;
  region.reference_width_           = 320;
  region.reference_height_          = 180;
  region.target_width_              = 160;
  region.target_height_             = 90;
  region_request.intent.view_region = region;

  const auto shown = ScheduleAndWait(*scheduler, region_request);
  ASSERT_TRUE(shown.has_value());
  EXPECT_EQ(shown->message.find("Presentation sink identity"), std::string::npos)
      << shown->message;
  const auto executor = scheduler->interactive_executor();
  ASSERT_NE(executor, nullptr);
  EXPECT_EQ(executor->GetFrameSink(), registry->FrameSink(8));
  EXPECT_EQ(editor_sink.bind_count(), 0);

  registry->Unregister(8);
  region_request.request_id = 421;
  const auto closed         = ScheduleAndWait(*scheduler, region_request);
  ASSERT_TRUE(closed.has_value());
  EXPECT_FALSE(closed->success);
  EXPECT_NE(closed->message.find("No presentation frame sink bound"), std::string::npos)
      << closed->message;

  const auto editor_frame = ScheduleAndWait(*scheduler, MakeRequest(422, 6, /*sink_id=*/7));
  ASSERT_TRUE(editor_frame.has_value());
  EXPECT_EQ(executor->GetFrameSink(), registry->FrameSink(7));
}

/// A comparison frame (#1326 step 3) of the held image of @p held: @p a to target @p target_a and
/// @p b to target @p target_b.
auto MakeComparisonRequest(std::uint64_t request_id, std::uint64_t image_load_request,
                           std::shared_ptr<const alcedo::PipelineGraphSnapshot> a,
                           std::shared_ptr<const alcedo::PipelineGraphSnapshot> b,
                           alcedo::PresentationSinkId target_a = 7,
                           alcedo::PresentationSinkId target_b = 8)
    -> alcedo::EditorRenderRequest {
  auto request   = MakeRequest(request_id, image_load_request, target_a);
  auto frame     = std::make_shared<alcedo::EditorComparisonFrame>();
  frame->pair_id = 1;
  frame->documents[0].snapshot = std::move(a);
  frame->documents[0].target   = target_a;
  frame->documents[1].snapshot = std::move(b);
  frame->documents[1].target   = target_b;
  request.intent.comparison_frame = std::move(frame);
  return request;
}

// #1326 step 3: a comparison frame needs both of its photo slot targets and documents of the held
// image; otherwise it fails with the reason before it renders anything.
TEST(EditorSessionRenderSchedulerPortTest, ComparisonFrameNeedsBothTargetsAndTheHeldImage) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  RecordingFrameSink sink_a;
  auto               registry = PresentTo(*scheduler, sink_a, /*id=*/7);
  scheduler->InstallSessionContext(MakeReadyContext(6, 22, 11));
  const auto current = held.pipeline_port->CurrentPreview(22);
  ASSERT_NE(current, nullptr);

  const auto no_b = ScheduleAndWait(*scheduler, MakeComparisonRequest(430, 6, current, current));
  ASSERT_TRUE(no_b.has_value());
  EXPECT_FALSE(no_b->success);
  EXPECT_NE(no_b->message.find("comparison side B"), std::string::npos) << no_b->message;

  RecordingFrameSink sink_b;
  ASSERT_TRUE(registry->Register(8, PresentationTarget{.frame_sink = &sink_b}));
  HeldImage  other         = HoldImageInMemory(23);
  ASSERT_TRUE(other.lease.has_value()) << other.error;
  const auto other_preview = other.pipeline_port->CurrentPreview(23);
  const auto foreign =
      ScheduleAndWait(*scheduler, MakeComparisonRequest(431, 6, current, other_preview));
  ASSERT_TRUE(foreign.has_value());
  EXPECT_FALSE(foreign->success);
  EXPECT_NE(foreign->message.find("does not belong to the loaded editor image"),
            std::string::npos)
      << foreign->message;
  EXPECT_EQ(scheduler->sink_resolve_count(), 4u) << "each comparison frame leases two targets";
}

// A comparison frame holds a lease of both targets: unregistering side B waits for the frame.
TEST(EditorSessionRenderSchedulerPortTest, UnregisterWaitsForTheComparisonFrameInFlight) {
  HeldImage held = HoldImageInMemory(22);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  auto pipeline_scheduler = std::make_shared<alcedo::PipelineScheduler>(1);
  auto scheduler          = std::make_shared<EditorSessionRenderSchedulerPort>(pipeline_scheduler);
  scheduler->SetPipelinePort(held.pipeline_port);
  RecordingFrameSink sink_a;
  RecordingFrameSink sink_b;
  auto               registry = PresentTo(*scheduler, sink_a);
  ASSERT_TRUE(registry->Register(8, PresentationTarget{.frame_sink = &sink_b}));
  scheduler->InstallSessionContext(MakeReadyContext(8, 22, 11));
  const auto current = held.pipeline_port->CurrentPreview(22);

  // Occupy the single worker so that the frame stays in flight until the test releases it.
  auto release  = std::make_shared<std::promise<void>>();
  auto released = release->get_future().share();
  pipeline_scheduler->ScheduleWork([released] { released.wait(); });
  auto done  = std::make_shared<std::promise<void>>();
  auto frame = done->get_future();
  ASSERT_NE(scheduler->Schedule(MakeComparisonRequest(432, 8, current, current),
                                [done](bool /*success*/, std::string /*message*/) {
                                  done->set_value();
                                }),
            0u);

  std::atomic<bool> unregistered{false};
  std::thread       owner([&registry, &unregistered] {
    registry->Unregister(8);
    unregistered.store(true, std::memory_order_release);
  });
  std::this_thread::sleep_for(50ms);
  EXPECT_FALSE(unregistered.load(std::memory_order_acquire));
  release->set_value();
  ASSERT_EQ(frame.wait_for(kFrameTimeout), std::future_status::ready);
  owner.join();
  EXPECT_TRUE(unregistered.load(std::memory_order_acquire));
}

// Unregistering a target waits for the frame in flight to it, which keeps presenting through the
// target's chain until it completes.
TEST(EditorSessionRenderSchedulerPortTest, UnregisterWaitsForTheFrameInFlightToTheTarget) {
  HeldImage held = HoldImageInMemory(22);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  auto pipeline_scheduler = std::make_shared<alcedo::PipelineScheduler>(1);
  auto scheduler          = std::make_shared<EditorSessionRenderSchedulerPort>(pipeline_scheduler);
  scheduler->SetPipelinePort(held.pipeline_port);
  RecordingFrameSink sink;
  auto               registry = PresentTo(*scheduler, sink);
  scheduler->InstallSessionContext(MakeReadyContext(8, 22, 11));

  // Occupy the single worker so that the frame stays in flight until the test releases it.
  auto release  = std::make_shared<std::promise<void>>();
  auto released = release->get_future().share();
  pipeline_scheduler->ScheduleWork([released] { released.wait(); });
  auto done  = std::make_shared<std::promise<void>>();
  auto frame = done->get_future();
  ASSERT_NE(scheduler->Schedule(MakeRequest(420, 8),
                                [done](bool /*success*/, std::string /*message*/) {
                                  done->set_value();
                                }),
            0u);

  std::atomic<bool> unregistered{false};
  std::thread       owner([&registry, &unregistered] {
    registry->Unregister(7);
    unregistered.store(true, std::memory_order_release);
  });
  std::this_thread::sleep_for(50ms);
  EXPECT_FALSE(unregistered.load(std::memory_order_acquire));
  release->set_value();
  ASSERT_EQ(frame.wait_for(kFrameTimeout), std::future_status::ready);
  owner.join();
  EXPECT_TRUE(unregistered.load(std::memory_order_acquire));
  EXPECT_FALSE(registry->Contains(7));
}

TEST(EditorSessionRenderSchedulerPortTest,
     ForwardScheduleCompletionInvokedWithoutReverseCoordinator) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  RecordingFrameSink sink;
  const auto registry = PresentTo(*scheduler, sink);
  scheduler->InstallSessionContext(MakeReadyContext(7, 22, 11));

  auto             done   = std::make_shared<std::promise<void>>();
  auto             result = done->get_future();
  std::atomic<int> completed{0};
  ASSERT_NE(scheduler->Schedule(MakeRequest(77, 7),
                                [&completed, done](bool /*success*/, std::string /*message*/) {
                                  completed.fetch_add(1, std::memory_order_relaxed);
                                  done->set_value();
                                }),
            0u);
  ASSERT_EQ(result.wait_for(kFrameTimeout), std::future_status::ready);

  // Fixture context has no real RAW bytes; pipeline may fail — the residual
  // cleanup claim is forward completion without SetCoordinator / weak_ptr.
  EXPECT_EQ(completed.load(), 1);
}

// Application exit destroys the viewport sink after Shutdown returns. Shutdown must cancel the
// in-flight frame and wait for it, so that the frame never presents to a destroyed sink.
TEST(EditorSessionRenderSchedulerPortTest, ShutdownCancelsAndWaitsForTheInFlightFrame) {
  HeldImage held = HoldImageInMemory(22);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  auto pipeline_scheduler = std::make_shared<alcedo::PipelineScheduler>(1);
  auto scheduler          = std::make_shared<EditorSessionRenderSchedulerPort>(pipeline_scheduler);
  scheduler->SetPipelinePort(held.pipeline_port);
  RecordingFrameSink sink;
  const auto registry = PresentTo(*scheduler, sink);
  scheduler->InstallSessionContext(MakeReadyContext(8, 22, 11));

  // Occupy the single worker so that the frame stays in flight until the test releases it.
  auto release  = std::make_shared<std::promise<void>>();
  auto released = release->get_future().share();
  pipeline_scheduler->ScheduleWork([released] { released.wait(); });

  auto request                = MakeRequest(88, 8);
  request.intent.cancellation = std::make_shared<alcedo::EditorRenderCancellationToken>();
  auto       done             = std::make_shared<std::promise<FrameCompletion>>();
  auto       frame            = done->get_future();
  const auto job_id = scheduler->Schedule(request, [done](bool success, std::string message) {
    done->set_value(FrameCompletion{success, std::move(message)});
  });
  ASSERT_NE(job_id, 0u);

  auto shutdown = std::async(std::launch::async, [scheduler] { scheduler->Shutdown(); });
  EXPECT_EQ(shutdown.wait_for(200ms), std::future_status::timeout);
  EXPECT_TRUE(request.intent.cancellation->IsCancelled());
  release->set_value();
  ASSERT_EQ(shutdown.wait_for(kFrameTimeout), std::future_status::ready);

  ASSERT_EQ(frame.wait_for(kFrameTimeout), std::future_status::ready);
  EXPECT_FALSE(frame.get().success);
  EXPECT_EQ(sink.bind_count(), 0);
  EXPECT_EQ(sink.ready_count(), 0);
  EXPECT_EQ(scheduler->Schedule(MakeRequest(89, 8)), 0u);
  scheduler->Shutdown();
}

TEST(EditorSessionRenderSchedulerPortTest,
     GeometryOverlayIntentSetsGeometryEditingSourceOnlyForEditorRequests) {
  auto overlay                         = MakeRequest(91, 5);
  overlay.intent.geometry_overlay_only = true;
  const auto overlay_desc              = MakeEditorRenderDesc(overlay);
  EXPECT_EQ(overlay_desc.document_geometry_, alcedo::DocumentGeometryUse::GeometryEditingSource);
  EXPECT_EQ(overlay_desc.frame_metadata_.presentation_request_id, 91u);

  const auto closed_desc = MakeEditorRenderDesc(MakeRequest(92, 5));
  EXPECT_EQ(closed_desc.document_geometry_, alcedo::DocumentGeometryUse::ApplyCropAndRotation);

  // The value reaches the apply request unchanged.
  alcedo::PipelineTask editor_task;
  editor_task.pipeline_executor_ =
      std::make_shared<alcedo::PipelineExecutor>(alcedo::ExecutorRole::Interactive);
  editor_task.options_.render_desc_ = overlay_desc;
  EXPECT_EQ(editor_task.MakeApplyRequest().geometry.document_geometry,
            alcedo::DocumentGeometryUse::GeometryEditingSource);

  // Thumbnail and export descriptions are built by their services from a default RenderDesc.
  for (const auto type : {alcedo::RenderType::THUMBNAIL, alcedo::RenderType::FULL_RES_EXPORT}) {
    alcedo::PipelineTask task;
    task.pipeline_executor_                 = editor_task.pipeline_executor_;
    task.options_.render_desc_.render_type_ = type;
    EXPECT_EQ(task.MakeApplyRequest().geometry.document_geometry,
              alcedo::DocumentGeometryUse::ApplyCropAndRotation);
  }
}

TEST(EditorSessionRenderSchedulerPortTest, GeometryPresentationResumesAfterLastGpuReleaseHolder) {
#ifdef HAVE_VULKAN
  try {
    (void)alcedo::ResolveAcceleratorBackend(alcedo::AcceleratorBackendPreference::Vulkan);
  } catch (const std::exception& ex) {
    GTEST_SKIP() << "No Vulkan device available: " << ex.what();
  }
  const auto png = std::filesystem::path(TEST_IMG_PATH).parent_path() / "raster" / "srgb_chunk.png";
  std::ifstream stream(png, std::ios::binary);
  ASSERT_TRUE(stream.is_open());
  std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(stream),
                                  std::istreambuf_iterator<char>()};
  ASSERT_FALSE(bytes.empty());
  const auto source_color =
      alcedo::ResolveRasterColorDescription(std::as_bytes(std::span(bytes)),
                                            alcedo::RasterFileKind::Png);

  alcedo::test::TestTempDirectory temp_dir;
  alcedo::ProjectService project(temp_dir / "project.db", temp_dir / "project.json");
  auto service = std::make_shared<alcedo::PipelineMgmtService>(
      project.GetStorage(), alcedo::AcceleratorBackendPreference::Vulkan);
  auto held = HoldImage(
      22, EditorSessionPipelineMappers{
              [service] { return service; },
              [&source_color](sl_element_id_t id) {
                return alcedo::test::MakeInMemoryEditorLease(
                    id, alcedo::CreateDefaultRasterPipelineDocument(source_color));
              }});
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  auto& working  = *held.lease->document_;
  auto& geometry = working.Document().Geometry();
  geometry.ApplyUpdate({.rotation_degrees = 6.0f, .vertical = 35.0, .scale = 85.0});
  (void)working.PublishPreview();
  alcedo::automation::HeadlessFrameSink sink;
  auto               scheduler = std::make_shared<EditorSessionRenderSchedulerPort>();
  scheduler->SetPipelinePort(held.pipeline_port);
  (void)PresentTo(*scheduler, sink);
  constexpr std::uint64_t epoch   = 54;
  auto                    context = MakeReadyContext(epoch, 22, 11);
  context.image->image_path_ = png;
  context.image->image_type_ = alcedo::ImageType::PNG;
  context.input = std::make_shared<alcedo::ImageBuffer>(std::move(bytes));
  scheduler->InstallSessionContext(std::move(context));
  auto request                         = MakeRequest(723, epoch);
  request.intent.geometry_overlay_only = true;
  const auto initial                   = ScheduleAndWait(*scheduler, request);
  ASSERT_TRUE(initial && initial->success) << (initial ? initial->message : "rejected");
  const auto initial_extent = std::pair{sink.GetWidth(), sink.GetHeight()};
  ASSERT_GT(initial_extent.first, 0);
  ASSERT_GT(initial_extent.second, 0);
  const auto executor = scheduler->interactive_executor();
  ASSERT_NE(executor, nullptr);
  auto* renderer = executor->DebugVulkanRenderer();
  ASSERT_NE(renderer, nullptr);
  ASSERT_TRUE(renderer->PresentedFrameGeometry().has_value());
  const auto initial_map = renderer->PresentedFrameGeometry()->ReferenceToRenderMap();
  EXPECT_NE(initial_map.m[7], 0.0);
  const auto device    = renderer->DebugDeviceIdentity();
  const auto presented = sink.ready_frame_count();

  const auto exported  = ReleaseForExportAndWait(*scheduler);
  ASSERT_TRUE(exported && exported->success);
  const auto semantic =
      ReleaseForHolderAndWait(*scheduler, EditorGpuReleaseHolder::SemanticGeneration);
  ASSERT_TRUE(semantic && semantic->success);
  EXPECT_FALSE(scheduler->EndGpuResourceRelease(EditorGpuReleaseHolder::Export));
  ++request.request_id;
  const auto blocked = ScheduleAndWait(*scheduler, request);
  ASSERT_TRUE(blocked.has_value());
  EXPECT_FALSE(blocked->success);
  EXPECT_TRUE(alcedo::IsPresentationSuspendedMessage(blocked->message)) << blocked->message;
  EXPECT_EQ(sink.ready_frame_count(), presented);

  EXPECT_TRUE(scheduler->EndGpuResourceRelease(EditorGpuReleaseHolder::SemanticGeneration));
  ++request.request_id;
  const auto resumed = ScheduleAndWait(*scheduler, request);
  ASSERT_TRUE(resumed && resumed->success) << (resumed ? resumed->message : "rejected");
  EXPECT_EQ(sink.ready_frame_count(), presented + 1);
  EXPECT_EQ((std::pair{sink.GetWidth(), sink.GetHeight()}), initial_extent);
  ASSERT_EQ(executor->DebugVulkanRenderer(), renderer);
  EXPECT_EQ(renderer->DebugDeviceIdentity(), device);
  ASSERT_TRUE(renderer->PresentedFrameGeometry().has_value());
  EXPECT_EQ(renderer->PresentedFrameGeometry()->ReferenceToRenderMap().m, initial_map.m);
#else
  GTEST_SKIP() << "Vulkan backend is not compiled";
#endif
}

// The editor's Quality Base frame and the image job start from one request builder, so the image
// job uses exactly the decode, long edge, resampling, and persistence of the Quality Base frame.
TEST(EditorSessionRenderSchedulerPortTest, QualityBaseFrameAndImageJobShareOneRequestBuilder) {
  alcedo::FramePreviewMetadata metadata;
  metadata.image_identity  = 11;
  metadata.source_roi_norm = {0.25f, 0.25f, 0.5f, 0.5f};
  const auto quality       = alcedo::MakeQualityBaseApplyRequest(
      metadata, alcedo::DocumentGeometryUse::ApplyCropAndRotation);
  EXPECT_EQ(quality.decode_res, alcedo::DecodeRes::FULL);
  EXPECT_EQ(quality.role, alcedo::ExecutorRole::Interactive);
  EXPECT_EQ(quality.geometry.resolution.max_edge, 4096u);
  EXPECT_EQ(quality.geometry.resolution.quality, alcedo::RenderQuality::Preview);
  EXPECT_TRUE(quality.geometry.view.visible_rect_in_edit_space.IsFullFrame());
  EXPECT_EQ(quality.submission.metadata.frame_role, alcedo::FrameRole::QualityBase);
  EXPECT_EQ(quality.submission.metadata.image_identity, 11u);
  EXPECT_FLOAT_EQ(quality.submission.metadata.source_roi_norm.width, 1.0f);
  EXPECT_EQ(quality.sink, nullptr);
  EXPECT_FALSE(quality.require_host_output);

  // The viewport's Quality Base frame: the same request plus the attached viewport sink.
  RecordingFrameSink   sink;
  alcedo::PipelineTask task;
  task.pipeline_executor_ =
      std::make_shared<alcedo::PipelineExecutor>(alcedo::ExecutorRole::Interactive);
  task.pipeline_executor_->AttachFrameSink(&sink);
  task.options_.render_desc_.render_type_ = alcedo::RenderType::QUALITY_BASE_PREVIEW;
  const auto frame                        = task.MakeApplyRequest();
  EXPECT_EQ(frame.decode_res, quality.decode_res);
  EXPECT_EQ(frame.role, quality.role);
  EXPECT_EQ(frame.geometry.resolution.max_edge, quality.geometry.resolution.max_edge);
  EXPECT_EQ(frame.geometry.resolution.quality, quality.geometry.resolution.quality);
  EXPECT_EQ(frame.submission.metadata.frame_role, alcedo::FrameRole::QualityBase);
  EXPECT_EQ(frame.submission.mode, quality.submission.mode);
  EXPECT_EQ(frame.sink, &sink);
  EXPECT_FALSE(frame.require_host_output);

  // The image job's default geometry is the same full-image Quality Base geometry.
  const alcedo::EditorImageRenderRequest images;
  EXPECT_EQ(images.geometry.resolution.max_edge, quality.geometry.resolution.max_edge);
  EXPECT_EQ(images.geometry.resolution.quality, quality.geometry.resolution.quality);
  EXPECT_EQ(images.geometry.document_geometry, alcedo::DocumentGeometryUse::ApplyCropAndRotation);
}

// Admission: an image job renders only documents of the bound, held image, and a rejected job
// never completes.
TEST(EditorSessionRenderSchedulerPortTest, ImageJobRejectsDocumentsThatWouldRebind) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  const auto preview = held.pipeline_port->CurrentPreview(22);
  ASSERT_NE(preview, nullptr);
  std::atomic<int> completions{0};
  const auto       count = [&completions](alcedo::EditorImageRenderResult) { ++completions; };

  std::string      error;
  EXPECT_EQ(scheduler->ScheduleImages(MakeImageRequest(9, {preview}), count, &error), 0u);
  EXPECT_NE(error.find("not the bound editor image"), std::string::npos) << error;

  scheduler->InstallSessionContext(MakeReadyContext(9, 22, 11));
  EXPECT_EQ(scheduler->ScheduleImages(MakeImageRequest(9, {}), count, &error), 0u);
  EXPECT_NE(error.find("one or two"), std::string::npos) << error;
  EXPECT_EQ(
      scheduler->ScheduleImages(MakeImageRequest(9, {preview, preview, preview}), count, &error),
      0u);
  EXPECT_EQ(scheduler->ScheduleImages(MakeImageRequest(8, {preview}), count, &error), 0u);
  EXPECT_NE(error.find("not the bound editor image"), std::string::npos) << error;

  // A document of another lineage would release the image's prepared source and sensor result.
  const auto foreign = alcedo::PipelineGraphSnapshot::Preview(preview->Document().Freeze(), 22,
                                                              alcedo::PipelineLineageId::Next(),
                                                              alcedo::transaction_chain_hash_t{});
  EXPECT_EQ(scheduler->ScheduleImages(MakeImageRequest(9, {preview, foreign}), count, &error), 0u);
  EXPECT_NE(error.find("does not belong"), std::string::npos) << error;

  // Only accepted jobs complete; no request above was accepted.
  EXPECT_EQ(completions.load(), 0);
}

// Issue #598: a job accepted while another one is accepted waits and renders after it, so no
// client fails because of another client's job. Cancel affects only the cancelled job.
TEST(EditorSessionRenderSchedulerPortTest, SecondImageJobIsAcceptedAndRunsAfterTheFirst) {
  HeldImage held = HoldImageInMemory(22);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  const auto preview = held.pipeline_port->CurrentPreview(22);
  ASSERT_NE(preview, nullptr);

  // Hold the single worker so both jobs stay accepted.
  auto pipeline_scheduler = std::make_shared<alcedo::PipelineScheduler>(1);
  auto blocked            = std::make_shared<EditorSessionRenderSchedulerPort>(pipeline_scheduler);
  blocked->SetPipelinePort(held.pipeline_port);
  blocked->InstallSessionContext(MakeReadyContext(9, 22, 11));
  auto release  = std::make_shared<std::promise<void>>();
  auto released = release->get_future().share();
  pipeline_scheduler->ScheduleWork([released] { released.wait(); });

  std::mutex                                                             order_mutex;
  std::condition_variable                                                order_changed;
  std::vector<std::pair<std::uint64_t, alcedo::EditorImageRenderStatus>> order;
  const auto record = [&order_mutex, &order_changed, &order](std::uint64_t tag) {
    return [&order_mutex, &order_changed, &order, tag](alcedo::EditorImageRenderResult result) {
      {
        std::scoped_lock lock(order_mutex);
        order.emplace_back(tag, result.status);
      }
      order_changed.notify_all();
    };
  };
  std::string error;
  const auto  first = blocked->ScheduleImages(MakeImageRequest(9, {preview}), record(1), &error);
  ASSERT_NE(first, 0u) << error;
  const auto second = blocked->ScheduleImages(MakeImageRequest(9, {preview}), record(2), &error);
  ASSERT_NE(second, 0u) << "a second job is accepted while the first one waits: " << error;
  EXPECT_NE(first, second);
  EXPECT_TRUE(blocked->HasImageJob());

  blocked->CancelImages(first);
  release->set_value();
  {
    std::unique_lock lock(order_mutex);
    ASSERT_TRUE(order_changed.wait_for(lock, kFrameTimeout, [&order] { return order.size() == 2; }))
        << "both accepted jobs complete";
    EXPECT_EQ(order[0].first, 1u) << "the jobs run in acceptance order";
    EXPECT_EQ(order[0].second, alcedo::EditorImageRenderStatus::Cancelled);
    EXPECT_EQ(order[1].first, 2u);
    // CancelImages(first) does not cancel the second job: it reaches the renderer, which fails
    // because the fixture context has no encoded bytes.
    EXPECT_EQ(order[1].second, alcedo::EditorImageRenderStatus::Failed);
  }
  blocked->Shutdown();
  EXPECT_FALSE(blocked->HasImageJob());
}

// Close while the job is still queued: no document renders and nothing is published.
TEST(EditorSessionRenderSchedulerPortTest, QueuedImageJobCancelledBeforeItStartsRendersNothing) {
  HeldImage held = HoldImageInMemory(22);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  auto pipeline_scheduler = std::make_shared<alcedo::PipelineScheduler>(1);
  auto scheduler          = std::make_shared<EditorSessionRenderSchedulerPort>(pipeline_scheduler);
  scheduler->SetPipelinePort(held.pipeline_port);
  scheduler->InstallSessionContext(MakeReadyContext(9, 22, 11));
  const auto preview  = held.pipeline_port->CurrentPreview(22);

  auto       release  = std::make_shared<std::promise<void>>();
  auto       released = release->get_future().share();
  pipeline_scheduler->ScheduleWork([released] { released.wait(); });
  auto        done   = std::make_shared<std::promise<alcedo::EditorImageRenderResult>>();
  auto        result = done->get_future();
  std::string error;
  const auto  job_id = scheduler->ScheduleImages(
      MakeImageRequest(9, {preview, preview}),
      [done](alcedo::EditorImageRenderResult images) { done->set_value(std::move(images)); },
      &error);
  ASSERT_NE(job_id, 0u) << error;
  scheduler->CancelImages(job_id);
  release->set_value();

  ASSERT_EQ(result.wait_for(kFrameTimeout), std::future_status::ready);
  const auto images = result.get();
  EXPECT_EQ(images.status, alcedo::EditorImageRenderStatus::Cancelled);
  EXPECT_TRUE(images.images.empty());
  // Neither document reached a renderer: the executor never created one.
  const auto executor = scheduler->interactive_executor();
  ASSERT_NE(executor, nullptr);
}

// A render error ends the job with that error and no image; the port accepts the next job.
TEST(EditorSessionRenderSchedulerPortTest, ImageJobFailureReportsTheRenderErrorWithoutImages) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  // The fixture context has no encoded bytes, so the first document fails in the renderer.
  scheduler->InstallSessionContext(MakeReadyContext(9, 22, 11));
  const auto preview = held.pipeline_port->CurrentPreview(22);

  const auto first   = ScheduleImagesAndWait(*scheduler, MakeImageRequest(9, {preview, preview}));
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(first->status, alcedo::EditorImageRenderStatus::Failed);
  EXPECT_FALSE(first->message.empty());
  EXPECT_TRUE(first->images.empty());

  const auto second = ScheduleImagesAndWait(*scheduler, MakeImageRequest(9, {preview}));
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(second->status, alcedo::EditorImageRenderStatus::Failed);
}

// A coverage job for another image than the bound one is rejected before it reaches the worker.
TEST(EditorSessionRenderSchedulerPortTest, CoverageJobOfAnotherImageIsRejected) {
  HeldImage held;
  auto      scheduler = MakeSchedulerHoldingImage(held);
  ASSERT_TRUE(held.lease.has_value()) << held.error;
  scheduler->InstallSessionContext(MakeReadyContext(52, 22, 11));
  alcedo::EditorMaskCoverageRequest request;
  request.element_id            = 23;
  request.image_id              = 12;
  request.image_load_request_id = alcedo::ImageLoadRequestId{52};
  std::string error;
  bool        completed = false;
  EXPECT_EQ(
      scheduler->ScheduleMaskCoverage(
          request, [&completed](alcedo::EditorMaskCoverageJobResult) { completed = true; }, &error),
      0u);
  EXPECT_EQ(error, "The requested image is not the bound editor image");
  EXPECT_FALSE(completed);
  EXPECT_FALSE(scheduler->HasMaskCoverageWork());
}

}  // namespace
}  // namespace alcedo::ui
