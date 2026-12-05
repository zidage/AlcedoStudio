//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

/// @file editor_comparison_pair_frame_test.cpp
/// @brief Comparison frames of a 45 MP Bayer RAW through the production render port on Vulkan
///        (#1326 step 3): a base frame and a detail region for each side present to their own
///        photo slot targets, both sides share one sensor result, and the device memory of the
///        two base frames and two detail regions is recorded.

#include <gtest/gtest.h>
#include <libraw/libraw.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../support/default_document_with_method.hpp"
#include "../support/editor_lease_test_support.hpp"
#include "app/editor_comparison_inputs.hpp"
#include "app/editor_comparison_types.hpp"
#include "app/editor_render_intent.hpp"
#include "app/editor_working_document.hpp"
#include "app/pipeline_service.hpp"
#include "app/project_service.hpp"
#include "edit/graph/develop_color_transform.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/pipeline/pipeline_accelerator.hpp"
#include "edit/pipeline/pipeline_executor.hpp"
#include "image/image.hpp"
#include "image/image_buffer.hpp"
#include "image/metadata_extractor.hpp"
#include "renderer/pipeline_scheduler.hpp"
#include "ui/alcedo_main/album_backend/editor_session_pipeline_port.hpp"
#include "ui/alcedo_main/album_backend/editor_session_render_scheduler_port.hpp"
#include "ui/alcedo_main/album_backend/presentation_registry.hpp"
#include "ui/alcedo_main/automation/headless_frame_sink.hpp"

#ifdef HAVE_VULKAN
#include "edit/runtime/vulkan/vulkan_renderer.hpp"
#endif

namespace alcedo::ui {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

/// One 45 MP frame of a debug build can take minutes.
constexpr auto               kFrameTimeout = 600s;
constexpr std::uint64_t      kEpoch        = 90;
constexpr sl_element_id_t    kElementId    = 22;
constexpr image_id_t         kImageId      = 11;
/// Photo slot 0 (side A, the editor target) and photo slot 1 (side B).
constexpr PresentationSinkId kTargetA      = 7;
constexpr PresentationSinkId kTargetB      = 8;
constexpr int                kViewportWidth  = 1600;
constexpr int                kViewportHeight = 1000;

auto Milliseconds(Clock::duration duration) -> double {
  return std::chrono::duration<double, std::milli>(duration).count();
}

auto MiB(std::size_t bytes) -> double { return static_cast<double>(bytes) / (1024.0 * 1024.0); }

/**
 * @brief The editor render port of one 45 MP Bayer RAW on Vulkan, with two headless frame sinks
 *        registered as the photo slot targets of the two sides.
 *
 * Skipped when Vulkan is not compiled, no Vulkan device exists, or the sample RAW is missing.
 */
class EditorComparisonPairFrameTest : public ::testing::Test {
 protected:
  void SetUp() override {
#ifndef HAVE_VULKAN
    GTEST_SKIP() << "Vulkan backend is not compiled.";
#else
    raw_path_ = std::filesystem::path(TEST_IMG_PATH) / "raw" / "batch" / "_DSC2664.NEF";
    if (!std::filesystem::exists(raw_path_)) {
      GTEST_SKIP() << "45 MP RAW sample is missing: " << raw_path_.string();
    }
    try {
      (void)ResolveAcceleratorBackend(AcceleratorBackendPreference::Vulkan);
    } catch (const std::exception& ex) {
      GTEST_SKIP() << "No Vulkan device available: " << ex.what();
    }
    const auto stamp = std::to_string(Clock::now().time_since_epoch().count());
    db_path_   = std::filesystem::temp_directory_path() / ("comparison_frame_" + stamp + ".db");
    meta_path_ = std::filesystem::temp_directory_path() / ("comparison_frame_" + stamp + ".json");
    project_   = std::make_unique<ProjectService>(db_path_, meta_path_);
    service_   = std::make_shared<PipelineMgmtService>(project_->GetStorage(),
                                                       AcceleratorBackendPreference::Vulkan);

    std::ifstream             stream(raw_path_, std::ios::binary);
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(stream),
                                    std::istreambuf_iterator<char>()};
    ASSERT_FALSE(bytes.empty());
    auto raw = std::make_unique<LibRaw>();
    ASSERT_EQ(raw->open_buffer(bytes.data(), bytes.size()), LIBRAW_SUCCESS);
    source_width_  = raw->imgdata.sizes.raw_width;
    source_height_ = raw->imgdata.sizes.raw_height;
    RawRuntimeColorContext imported;
    MetadataExtractor::PopulateRuntimeContextFromOpenLibRaw(*raw, imported);
    ASSERT_TRUE(imported.color_matrices_valid_);
    auto root = alcedo::test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::Aces20);
    BindImportedCameraProfile(root, imported);
    input_      = std::make_shared<ImageBuffer>(std::move(bytes));

    auto shared = std::make_shared<PipelineDocument>(std::move(root));
    pipeline_   = std::make_shared<EditorSessionPipelinePort>();
    pipeline_->SetServices(EditorSessionPipelineMappers{
        [service = service_] { return service; }, [shared](sl_element_id_t id) {
          return test::MakeInMemoryEditorLease(id, ClonePipelineDocument(*shared));
        }});
    std::string error;
    lease_ = pipeline_->AcquireLease(kElementId, &error);
    ASSERT_TRUE(lease_.has_value()) << error;

    pipeline_scheduler_ = std::make_shared<PipelineScheduler>(1);
    port_               = std::make_shared<EditorSessionRenderSchedulerPort>(pipeline_scheduler_);
    port_->SetPipelinePort(pipeline_);
    ASSERT_TRUE(registry_->Register(kTargetA, PresentationTarget{.frame_sink = &sink_a_}));
    ASSERT_TRUE(registry_->Register(kTargetB, PresentationTarget{.frame_sink = &sink_b_}));
    registry_->SetPrimaryTarget(kTargetA);
    port_->SetPresentationRegistry(registry_);
    EditorRenderSessionContext context;
    context.epoch                = kEpoch;
    context.element_id           = kElementId;
    context.image_id             = kImageId;
    context.presentation_sink_id = kTargetA;
    context.image                = std::make_shared<Image>(kImageId);
    context.image->image_path_   = raw_path_;
    context.input                = input_;
    port_->InstallSessionContext(std::move(context));
#endif
  }

  void TearDown() override {
    if (port_) {
      port_->Shutdown();
    }
    registry_->Unregister(kTargetB);
    registry_->Unregister(kTargetA);
    port_.reset();
    pipeline_scheduler_.reset();
    lease_.reset();
    pipeline_.reset();
    service_.reset();
    project_.reset();
    std::error_code ec;
    if (!db_path_.empty()) {
      std::filesystem::remove(db_path_, ec);
      std::filesystem::remove(meta_path_, ec);
    }
  }

#ifdef HAVE_VULKAN
  auto Working() -> EditorWorkingDocument& { return *lease_->document_; }
  auto Renderer() -> VulkanRenderer* {
    const auto executor = port_->interactive_executor();
    return executor ? executor->DebugVulkanRenderer() : nullptr;
  }
  auto DeviceBytes() -> std::size_t {
    const auto executor = port_->interactive_executor();
    return executor ? executor->DeviceResourceBytes() : 0;
  }

  /// Root and Current inputs from the production builder; Current has a different white balance.
  auto BuildRootAndCurrent() -> EditorComparisonInputPair {
    std::string error;
    auto pair = BuildEditorComparisonInputs(*lease_->graph_, *lease_->root_,
                                            pipeline_->CurrentPreview(kElementId), kElementId,
                                            EditorComparisonSource::Root(),
                                            EditorComparisonSource::Current(),
                                            EditorComparisonDevelopSettings::CurrentSensor, &error);
    EXPECT_TRUE(pair.has_value()) << error;
    return pair.value_or(EditorComparisonInputPair{});
  }

  /// Render one comparison frame of @p pair: a Quality base frame, or with regions a Detail frame.
  /// Returns the wall time, or nullopt when the frame failed.
  auto RenderPairFrame(const EditorComparisonInputPair&    pair,
                       std::optional<ViewportRenderRegion> region_a,
                       std::optional<ViewportRenderRegion> region_b, std::uint64_t request_id)
      -> std::optional<Clock::duration> {
    auto frame                      = std::make_shared<EditorComparisonFrame>();
    frame->pair_id                  = 1;
    frame->documents[0].snapshot    = pair.a.snapshot;
    frame->documents[0].target      = kTargetA;
    frame->documents[0].view_region = region_a;
    frame->documents[1].snapshot    = pair.b.snapshot;
    frame->documents[1].target      = kTargetB;
    frame->documents[1].view_region = region_b;
    const bool detail               = region_a.has_value();

    EditorRenderRequest request;
    request.request_id                   = request_id;
    request.intent.element_id            = kElementId;
    request.intent.image_id              = kImageId;
    request.intent.image_load_request_id = ImageLoadRequestId{kEpoch};
    request.intent.reason                = detail ? EditorRenderReason::DetailRefresh
                                                  : EditorRenderReason::ComparisonSourcesChanged;
    request.intent.quality = detail ? EditorRenderQuality::Detail : EditorRenderQuality::Quality;
    request.intent.frame_role            = FrameRoleForQuality(request.intent.quality);
    request.intent.requested_width       = kViewportWidth;
    request.intent.requested_height      = kViewportHeight;
    request.intent.presentation_sink_id  = kTargetA;
    request.intent.comparison_frame      = std::move(frame);
    auto       done   = std::make_shared<std::promise<std::pair<bool, std::string>>>();
    auto       result = done->get_future();
    const auto start  = Clock::now();
    const auto job_id = port_->Schedule(request, [done](bool success, std::string message) {
      done->set_value({success, std::move(message)});
    });
    EXPECT_NE(job_id, 0u);
    if (job_id == 0 || result.wait_for(kFrameTimeout) != std::future_status::ready) {
      ADD_FAILURE() << "The comparison frame did not complete";
      return std::nullopt;
    }
    const auto elapsed       = Clock::now() - start;
    const auto [ok, message] = result.get();
    EXPECT_TRUE(ok) << message;
    return ok ? std::optional<Clock::duration>(elapsed) : std::nullopt;
  }

  /// The detail region of a 1:1 view at the center of a base frame of @p sink.
  static auto CenterDetailRegion(const automation::HeadlessFrameSink& sink) -> ViewportRenderRegion {
    ViewportRenderRegion region;
    region.reference_width_  = sink.GetWidth();
    region.reference_height_ = sink.GetHeight();
    region.scale_x_          = 0.25f;
    region.scale_y_          = 0.25f;
    region.x_                = sink.GetWidth() * 3 / 8;
    region.y_                = sink.GetHeight() * 3 / 8;
    region.target_width_     = kViewportWidth;
    region.target_height_    = kViewportHeight;
    return region;
  }
#endif

  std::filesystem::path                             raw_path_;
  std::filesystem::path                             db_path_;
  std::filesystem::path                             meta_path_;
  std::unique_ptr<ProjectService>                   project_;
  std::shared_ptr<PipelineMgmtService>              service_;
  std::shared_ptr<ImageBuffer>                      input_;
  std::shared_ptr<EditorSessionPipelinePort>        pipeline_;
  std::optional<EditorImageLease>                   lease_;
  std::shared_ptr<PipelineScheduler>                pipeline_scheduler_;
  std::shared_ptr<EditorSessionRenderSchedulerPort> port_;
  automation::HeadlessFrameSink                     sink_a_;
  automation::HeadlessFrameSink                     sink_b_;
  std::shared_ptr<PresentationRegistry> registry_ = std::make_shared<PresentationRegistry>();
  std::uint32_t                                     source_width_  = 0;
  std::uint32_t                                     source_height_ = 0;
};

TEST_F(EditorComparisonPairFrameTest,
       PairFramesPresentEachSideToItsSlotShareTheSensorResultAndRecordDeviceMemory) {
#ifdef HAVE_VULKAN
  auto develop          = Working().Document().Develop()->Params().Params();
  develop.use_camera_wb = false;
  develop.wb_mode       = "custom";
  develop.custom_cct    = 4300.0f;
  develop.custom_tint   = 8.0f;
  Working().Document().Develop()->Params().ReplaceParams(develop);
  (void)Working().PublishPreview();
  const auto pair = BuildRootAndCurrent();
  ASSERT_TRUE(pair.a.snapshot && pair.b.snapshot);

  // Base frames of both sides: one job, A then B, each in its own slot.
  const auto base = RenderPairFrame(pair, std::nullopt, std::nullopt, 901);
  ASSERT_TRUE(base.has_value());
  auto* renderer = Renderer();
  ASSERT_NE(renderer, nullptr);
  const auto base_stats = renderer->Stats();
  const auto base_bytes = DeviceBytes();
  EXPECT_EQ(sink_a_.ready_frame_count(), 1u);
  EXPECT_EQ(sink_b_.ready_frame_count(), 1u);
  EXPECT_GT(sink_a_.GetWidth(), 0);
  EXPECT_EQ(sink_a_.GetWidth(), sink_b_.GetWidth()) << "Root and Current share the geometry";
  EXPECT_LE(base_stats.pass.sensor_develop_execute, 1u) << "both sides share one sensor result";

  // Detail regions of both sides at a 1:1 view, as one job.
  renderer->ResetStats();
  const auto region_a = CenterDetailRegion(sink_a_);
  const auto region_b = CenterDetailRegion(sink_b_);
  const auto detail   = RenderPairFrame(pair, region_a, region_b, 902);
  ASSERT_TRUE(detail.has_value());
  const auto detail_stats = renderer->Stats();
  const auto detail_bytes = DeviceBytes();
  EXPECT_EQ(sink_a_.ready_frame_count(), 2u);
  EXPECT_EQ(sink_b_.ready_frame_count(), 2u);
  EXPECT_EQ(detail_stats.pass.sensor_develop_execute, 0u);

  // The base frames again after the detail frames: the sides alternate on one executor, and the
  // shared sensor result stays.
  renderer->ResetStats();
  const auto again = RenderPairFrame(pair, std::nullopt, std::nullopt, 903);
  ASSERT_TRUE(again.has_value());
  const auto again_stats = renderer->Stats();
  const auto again_bytes = DeviceBytes();
  const auto resources   = renderer->Resources();
  EXPECT_EQ(again_stats.libraw_open_unpack_count, 0u);
  EXPECT_EQ(again_stats.pass.sensor_develop_execute, 0u);
  EXPECT_EQ(sink_a_.ready_frame_count(), 3u);
  EXPECT_EQ(sink_b_.ready_frame_count(), 3u);

  std::cout << "[comparison pair frame] source " << raw_path_.filename().string() << " "
            << source_width_ << "x" << source_height_ << ", Vulkan\n"
            << "[comparison pair frame] base " << sink_a_.GetWidth() << "x"
            << sink_a_.GetHeight() << ", detail target " << kViewportWidth << "x"
            << kViewportHeight << "\n"
            << "[comparison pair frame] cold base pair " << Milliseconds(*base) << " ms (sensor "
            << "develop " << base_stats.pass.sensor_develop_execute << "), device "
            << MiB(base_bytes) << " MiB\n"
            << "[comparison pair frame] detail pair " << Milliseconds(*detail) << " ms, device "
            << MiB(detail_bytes) << " MiB\n"
            << "[comparison pair frame] base pair again " << Milliseconds(*again)
            << " ms (sensor develop " << again_stats.pass.sensor_develop_execute
            << ", skip " << again_stats.pass.sensor_develop_skip << "), device "
            << MiB(again_bytes) << " MiB, published results " << resources.published_result_count
            << ", transient used " << MiB(resources.transient_used_bytes) << " of "
            << MiB(resources.transient_capacity_bytes) << " MiB\n";
  RecordProperty("cold_base_pair_ms", std::to_string(Milliseconds(*base)));
  RecordProperty("detail_pair_ms", std::to_string(Milliseconds(*detail)));
  RecordProperty("base_pair_again_ms", std::to_string(Milliseconds(*again)));
  RecordProperty("device_bytes_after_base", std::to_string(base_bytes));
  RecordProperty("device_bytes_after_detail", std::to_string(detail_bytes));
  RecordProperty("device_bytes_after_base_again", std::to_string(again_bytes));
#endif
}

}  // namespace
}  // namespace alcedo::ui
