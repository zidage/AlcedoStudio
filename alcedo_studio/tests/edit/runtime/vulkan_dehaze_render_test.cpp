//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "../graph/grade_owned_mask_support.hpp"
#include "../graph/test_camera_profile.hpp"
#include "../input/prepared_raw_test_support.hpp"
#include "edit/geometry/render_request.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/develop_color_transform.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/input/prepared_raw_input.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/runtime/dehaze_analysis_plan.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/pipeline_point_sample.hpp"
#include "edit/runtime/result_content_key.hpp"
#include "edit/runtime/result_persistence.hpp"
#include "edit/runtime/vulkan/vulkan_command_context.hpp"
#include "edit/runtime/vulkan/vulkan_dehaze_pass.hpp"
#include "edit/runtime/vulkan/vulkan_pass_encoder.hpp"
#include "edit/runtime/vulkan/vulkan_primary_grade_pass.hpp"
#include "gpu/transient_allocation_policy.hpp"
#include "image/image.hpp"
#include "image/metadata_extractor.hpp"
#include "io/image/export_color_profile_config.hpp"
#include "utils/diagnostics/preview_performance.hpp"
#include "vulkan_pass_test_support.hpp"
#include "vulkan_workspace_test_support.hpp"

namespace alcedo {
namespace {

using vulkan_pass_test::DownloadImage;
using vulkan_pass_test::ExpectFiniteImage;

constexpr Extent2D kExtent{192, 96};

/// The right half of the image holds airlight outside the detail region.
auto               SceneInput(float extra_light = 0.0F) -> PreparedRawInput {
  const auto [width, height] = kExtent;
  HostImagePlane plane;
  plane.extent       = kExtent;
  plane.stride_bytes = width * 4 * sizeof(float);
  plane.format       = HostPixelFormat::F32Rgba;
  auto  storage      = std::shared_ptr<std::byte[]>(new std::byte[plane.ByteCount()]);
  auto* pixel        = reinterpret_cast<float*>(storage.get());
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const float value =
          x >= width * 3 / 4 ? 0.80F : 0.36F + 0.01F * static_cast<float>((x + y) % 9);
      pixel[0] = pixel[1] = pixel[2] = value + extra_light;
      pixel[3]                       = 1.0F;
      pixel += 4;
    }
  }
  plane.bytes = std::shared_ptr<const std::byte>(storage, storage.get());
  return RawInputLoader::FromDirectRgb(std::move(plane), gpu_dag_test::FullSensor(width, height));
}

auto Document() -> PipelineDocument {
  auto document = CreateDefaultPipelineDocument();
  gpu_dag_test::EnsureTestCameraProfile(document);
  return document;
}

auto DehazePlan(const PipelineDocument& document, const PreparedRawInput& input, float strength,
                const RenderRequest& request = {}) -> ExecutionPlan {
  auto plan = GraphCompiler::Compile(document, input.CompileSource(), request);
  GraphCompiler::BindDehaze(plan, document, strength);
  return plan;
}

/// The middle-left rectangle with integer boundaries and the original pixel footprint.
auto DetailRequest() -> RenderRequest {
  RenderRequest request;
  request.view.visible_rect_in_edit_space = {0.125F, 0.25F, 0.5F, 0.5F};
  return request;
}

/// Execute the ordinary Vulkan graph, publish on success, then read the display texture.
auto Render(VulkanRenderDevice& device, const ExecutionPlan& plan, const PreparedRawInput& input,
            const PipelineDocument&    document,
            ResultPersistenceScope     persistence  = ResultPersistenceScope::AllCurrentResults,
            TransientAllocationPolicy  allocation   = TransientAllocationPolicy::SessionPacked,
            PipelinePointSampleRecord* point_sample = nullptr) -> std::vector<float> {
  device.ResetPassStats();
  const auto result = device.Execute(plan, input, document, true, allocation, persistence, nullptr,
                                     nullptr, nullptr, point_sample);
  device.WaitIdle();
  return DownloadImage(device, result);
}

/// Replay the scene from the published Develop result and analysis, stopping before the DRT.
auto ReadDehazedLinear(VulkanRenderDevice& device, const ExecutionPlan& plan,
                       const PreparedRawInput& input, const PipelineDocument& document)
    -> std::vector<float> {
  device.BeginRender();
  const auto graded = ExecuteVulkanPrimaryGrade(device, plan, input, document);
  if (!BindVulkanDehazeAnalysis(device, plan)) {
    device.CancelRender();
    ADD_FAILURE() << "the completed render did not retain Dehaze analysis";
    return {};
  }
  const auto output = ApplyVulkanDehazeAnalysis(device, plan, graded.output_binding);
  device.EndRender();
  device.WaitIdle();
  return vulkan_pass_test::DownloadScene(device, output);
}

using VulkanDehazeRenderTest = vulkan_workspace_test::VulkanWorkspaceFixture;

class VulkanDehazeTimingTest : public VulkanDehazeRenderTest {
 protected:
  void TearDown() override {
    diag::PreviewPerformance::ResetForTesting();
    VulkanDehazeRenderTest::TearDown();
  }
};

TEST_F(VulkanDehazeTimingTest, NativePreviewTimestampsSeparateAnalysisFromReconstruction) {
  const auto         document = Document();
  const auto         input    = SceneInput();
  VulkanRenderDevice device;
  struct PassTimes {
    std::int64_t analysis         = 0;
    std::int64_t apply            = 0;
    unsigned     skipped_analyses = 0;
  };
  const auto observed = std::make_shared<std::array<PassTimes, 2>>();
  diag::PreviewPerformance::SetMode(diag::PreviewPerformanceMode::Detail);
  diag::PreviewPerformance::InstallRecordSink([observed](const diag::PreviewRequestRecord& frame) {
    auto& times = observed->at(frame.request_id - 1);
    for (const auto& pass : frame.passes) {
      if (pass.kind == diag::PreviewPassKind::DehazeAnalysis) {
        if (pass.state == diag::PreviewExecutionState::Skipped) {
          ++times.skipped_analyses;
        } else if (pass.gpu_status == diag::PreviewGpuTimeStatus::Available) {
          times.analysis = pass.gpu_ns;
        }
      }
      if (pass.kind == diag::PreviewPassKind::DehazeApply &&
          pass.gpu_status == diag::PreviewGpuTimeStatus::Available) {
        times.apply = pass.gpu_ns;
      }
    }
  });

  for (std::uint64_t id : {1u, 2u}) {
    diag::PreviewPerformance::NoteSubmit(id, diag::PreviewFrameRole::InteractivePrimary,
                                         diag::PreviewQuality::Interactive, "dehaze", true);
    diag::PreviewPerformance::BindCurrentRequest(id);
    device.CommandContext().SetPreviewTimingRequest(id);
    const auto plan = DehazePlan(document, input, id == 1 ? 50.0f : -50.0f);
    (void)Render(device, plan, input, document);
    device.CommandContext().SetPreviewTimingRequest(0);
    diag::PreviewPerformance::ClearCurrentRequest();
    diag::PreviewPerformance::NoteDisplayed(id);
  }
  diag::PreviewPerformance::FlushWriter();
  EXPECT_GT((*observed)[0].analysis, 0);
  EXPECT_GT((*observed)[0].apply, 0);
  EXPECT_EQ((*observed)[0].skipped_analyses, 0u);
  EXPECT_EQ((*observed)[1].analysis, 0);
  EXPECT_GT((*observed)[1].apply, 0);
  EXPECT_EQ((*observed)[1].skipped_analyses, 1u);
}

TEST_F(VulkanDehazeRenderTest, FirstDetailRequestUsesWholeImageAnalysis) {
  const auto         document = Document();
  const auto         input    = SceneInput();
  VulkanRenderDevice detail_device;
  VulkanRenderDevice full_device;
  const auto         detail_plan = DehazePlan(document, input, 50.0F, DetailRequest());
  const auto         detail      = Render(detail_device, detail_plan, input, document);
  const auto full = Render(full_device, DehazePlan(document, input, 50.0F), input, document);
  EXPECT_EQ(detail_device.PassStats().dehaze_analysis_build, 1U);
  EXPECT_EQ(detail_device.PassStats().dehaze_analysis_reuse, 0U);

  const auto extent = detail_plan.geometry.render_extent;
  ASSERT_EQ(extent, (Extent2D{96, 48}));
  ASSERT_EQ(detail.size(), 4U * extent.width * extent.height);
  ASSERT_EQ(full.size(), 4U * kExtent.width * kExtent.height);
  const auto zero =
      Render(detail_device, DehazePlan(document, input, 0.0F, DetailRequest()), input, document);
  EXPECT_NE(detail, zero);
  EXPECT_EQ(detail_device.PassStats().dehaze_analysis_build, 0U);
  const auto& transform = detail_plan.geometry.render_to_reference.m;
  ASSERT_FLOAT_EQ(transform[0], 1.0F);
  ASSERT_FLOAT_EQ(transform[4], 1.0F);
  const auto offset_x = static_cast<std::uint32_t>(transform[2]);
  const auto offset_y = static_cast<std::uint32_t>(transform[5]);
  float      largest  = 0.0F;
  for (std::uint32_t y = 0; y < extent.height; ++y) {
    for (std::uint32_t x = 0; x < extent.width * 4U; ++x) {
      const float reference = full[((y + offset_y) * kExtent.width + offset_x) * 4 + x];
      const float error     = std::abs(detail[y * extent.width * 4 + x] - reference);
      largest               = std::max(largest, error / std::max(1.0F, std::abs(reference)));
    }
  }
  EXPECT_LE(largest, 1e-4F);
  RecordProperty("matched_relative_pixel_error", std::to_string(largest));
}

TEST_F(VulkanDehazeRenderTest, PointSamplesReadTheRequestedDetailBeforeDehaze) {
  const auto document     = Document();
  const auto input        = SceneInput();
  const auto detail       = DetailRequest();
  const auto neutral_plan = DehazePlan(document, input, 0.0F, detail);
  const auto dehaze_plan  = DehazePlan(document, input, 50.0F, detail);
  ASSERT_TRUE(dehaze_plan.dehaze.has_value());
  ASSERT_NE(dehaze_plan.geometry.render_extent,
            dehaze_plan.dehaze->analysis_geometry.render_extent);

  for (auto stage : {PipelineSampleStage::DevelopCameraRgb, PipelineSampleStage::GradeInput,
                     PipelineSampleStage::GradeHlsInput}) {
    SCOPED_TRACE(static_cast<int>(stage));
    VulkanRenderDevice        neutral_device;
    VulkanRenderDevice        dehaze_device;
    const auto                grade_id = document.PrimaryGrade()->Id();
    PipelinePointSampleRecord neutral_record{stage, grade_id, 0.83F, 0.50F, false};
    auto                      dehaze_record = neutral_record;
    const auto neutral_pixels = Render(neutral_device, neutral_plan, input, document,
                                       ResultPersistenceScope::AllCurrentResults,
                                       TransientAllocationPolicy::SessionPacked, &neutral_record);
    const auto dehaze_pixels  = Render(dehaze_device, dehaze_plan, input, document,
                                       ResultPersistenceScope::AllCurrentResults,
                                       TransientAllocationPolicy::SessionPacked, &dehaze_record);
    EXPECT_NE(neutral_pixels, dehaze_pixels);
    EXPECT_EQ(dehaze_device.PassStats().dehaze_analysis_build, 1U);
    EXPECT_EQ(dehaze_device.PassStats().pipeline_point_sample_execute, 1U);

    ASSERT_TRUE(neutral_record.recorded);
    ASSERT_TRUE(dehaze_record.recorded);
    const auto neutral_sample =
        PipelinePointSampleFromSums(neutral_record, ReadPipelinePointSampleSums(neutral_device));
    const auto dehaze_sample =
        PipelinePointSampleFromSums(dehaze_record, ReadPipelinePointSampleSums(dehaze_device));
    ASSERT_TRUE(neutral_sample.has_value());
    ASSERT_TRUE(dehaze_sample.has_value());
    EXPECT_EQ(neutral_sample->pixel_count, kPipelinePointSampleSquareSize);
    EXPECT_EQ(dehaze_sample->pixel_count, kPipelinePointSampleSquareSize);
    for (std::size_t channel = 0; channel < neutral_sample->rgb.size(); ++channel) {
      EXPECT_NEAR(neutral_sample->rgb[channel], dehaze_sample->rgb[channel], 1.0e-5F);
    }
  }
}

TEST_F(VulkanDehazeRenderTest, FitDetailAndPanReuseTheRotatedAnalysisAndMatchAtPatchEdges) {
  auto document = Document();
  document.Geometry().SetRotationDegrees(19.0f);
  document.Geometry().SetCropRect({0.21f, 0.17f, 0.59f, 0.61f});
  const auto input = SceneInput();
  const auto draw  = [&](VulkanRenderDevice& device, const RenderRequest& request,
                         ResultPersistenceScope persistence =
                             ResultPersistenceScope::AllCurrentResults) {
    const auto plan = GraphCompiler::Compile(document, input.CompileSource(), request);
    return Render(device, plan, input, document, persistence);
  };
  for (const auto strength : {-50.0f, 50.0f}) {
    SCOPED_TRACE(strength);
    document.Drt()->Params().ApplyDehazeStrength(strength);
    VulkanRenderDevice preview;
    VulkanRenderDevice reference;
    const auto         full_plan = GraphCompiler::Compile(document, input.CompileSource(), {});
    (void)draw(reference, {});
    const auto full   = ReadDehazedLinear(reference, full_plan, input, document);
    const auto extent = full_plan.geometry.render_extent;
    ASSERT_EQ(full.size(), static_cast<std::size_t>(extent.width) * extent.height * 4);
    ASSERT_GE(extent.width, 50u);
    ASSERT_GE(extent.height, 30u);

    RenderRequest fit;
    fit.resolution.max_edge = 46;
    const auto fit_pixels   = draw(preview, fit, ResultPersistenceScope::SensorDevelopOnly);
    const auto id           = DehazeTransmissionId(document.Drt()->Id());
    const auto identity     = preview.Workspace().Images().PublishedRepresentation(id).identity;
    ASSERT_NE(identity, 0u);
    EXPECT_EQ(preview.PassStats().dehaze_analysis_build, 1u);
    std::vector<float> errors;
    float              edge_error = 0.0f;
    // Integer edit-space rectangles at native sampling: 100%, a narrower 200% viewport,
    // and the same 200% viewport panned right.
    for (const RectI roi : {RectI{8, 6, 36, 22}, RectI{16, 10, 18, 11}, RectI{28, 14, 18, 11}}) {
      RenderRequest request;
      request.view.visible_rect_in_edit_space = {static_cast<float>(roi.x) / extent.width,
                                                 static_cast<float>(roi.y) / extent.height,
                                                 static_cast<float>(roi.width) / extent.width,
                                                 static_cast<float>(roi.height) / extent.height};
      const auto plan = GraphCompiler::Compile(document, input.CompileSource(), request);
      (void)draw(preview, request);
      EXPECT_EQ(preview.Workspace().Images().PublishedRepresentation(id).identity, identity);
      EXPECT_EQ(preview.PassStats().dehaze_analysis_build, 0u);
      EXPECT_EQ(preview.PassStats().dehaze_analysis_reuse, 1u);
      const auto actual = ReadDehazedLinear(preview, plan, input, document);
      ASSERT_EQ(actual.size(), static_cast<std::size_t>(roi.width) * roi.height * 4);
      const auto mapping =
          full_plan.geometry.reference_to_render * plan.geometry.render_to_reference;
      const auto offset = TransformPoint(mapping, {0.5f, 0.5f});
      ASSERT_EQ(plan.geometry.render_extent, (Extent2D{static_cast<std::uint32_t>(roi.width),
                                                       static_cast<std::uint32_t>(roi.height)}));
      EXPECT_NEAR(offset.x, roi.x + 0.5f, 1e-4f);
      EXPECT_NEAR(offset.y, roi.y + 0.5f, 1e-4f);
      for (int y = 0; y < roi.height; ++y) {
        for (int x = 0; x < roi.width; ++x) {
          for (int c = 0; c < 4; ++c) {
            const auto expected = full[4 * ((y + roi.y) * extent.width + x + roi.x) + c];
            const auto value    = actual[4 * (y * roi.width + x) + c];
            const auto error    = std::abs(value - expected) / std::max(1.0f, std::abs(expected));
            ASSERT_TRUE(std::isfinite(error));
            errors.push_back(error);
            if (x < 2 || y < 2 || x >= roi.width - 2 || y >= roi.height - 2) {
              edge_error = std::max(edge_error, error);
            }
          }
        }
      }
    }
    EXPECT_EQ(draw(preview, fit, ResultPersistenceScope::SensorDevelopOnly), fit_pixels);
    ASSERT_FALSE(errors.empty());
    std::sort(errors.begin(), errors.end());
    EXPECT_LE(errors.back(), 1e-4f);
    EXPECT_LE(edge_error, 1e-4f);
    const auto prefix = strength < 0.0f ? "negative_" : "positive_";
    RecordProperty(std::string(prefix) + "matched_p99",
                   std::to_string(errors[(errors.size() - 1) * 99 / 100]));
    RecordProperty(std::string(prefix) + "matched_max", std::to_string(errors.back()));
    RecordProperty(std::string(prefix) + "edge_max", std::to_string(edge_error));
  }
}

TEST_F(VulkanDehazeRenderTest, ResizedSdrEffectMatchesTheAreaFilteredNativeEffect) {
  auto          document = Document();
  const auto    input    = SceneInput();
  RenderRequest reduced;
  reduced.resolution.max_edge = kExtent.width / 2;
  // Read each size in its own workspace, then align the native effect with the reduced grid.
  VulkanRenderDevice native_device;
  VulkanRenderDevice reduced_device;
  const auto draw = [&](VulkanRenderDevice& device, const RenderRequest& request, float strength) {
    document.Drt()->Params().ApplyDehazeStrength(strength);
    const auto plan   = GraphCompiler::Compile(document, input.CompileSource(), request);
    const auto extent = plan.geometry.render_extent;
    auto       pixels = Render(device, plan, input, document);
    return cv::Mat(static_cast<int>(extent.height), static_cast<int>(extent.width), CV_32FC4,
                   pixels.data())
        .clone();
  };
  const auto native_zero  = draw(native_device, {}, 0.0f);
  const auto reduced_zero = draw(reduced_device, reduced, 0.0f);
  ASSERT_EQ(reduced_zero.size(), cv::Size(kExtent.width / 2, kExtent.height / 2));
  for (const auto strength : {-50.0f, 50.0f}) {
    SCOPED_TRACE(strength);
    const auto native = draw(native_device, {}, strength);
    const auto scaled = draw(reduced_device, reduced, strength);
    cv::Mat    aligned;
    cv::resize(native - native_zero, aligned, reduced_zero.size(), 0.0, 0.0, cv::INTER_AREA);
    const cv::Mat                     delta = scaled - reduced_zero;
    std::array<std::vector<float>, 3> channel_errors;
    for (int y = 0; y < scaled.rows; ++y) {
      for (int x = 0; x < scaled.cols; ++x) {
        for (int c = 0; c < 3; ++c) {
          const auto error =
              std::abs(delta.at<cv::Vec4f>(y, x)[c] - aligned.at<cv::Vec4f>(y, x)[c]);
          ASSERT_TRUE(std::isfinite(error));
          channel_errors[c].push_back(error);
        }
      }
    }
    EXPECT_GT(cv::norm(delta, cv::NORM_INF), 0.01);
    float largest_p95 = 0.0f;
    for (auto& errors : channel_errors) {
      std::sort(errors.begin(), errors.end());
      const float p95 = errors[(errors.size() - 1) * 95 / 100];
      EXPECT_LE(p95, 0.02f);
      largest_p95 = std::max(largest_p95, p95);
    }
    RecordProperty(strength < 0.0f ? "negative_effect_p95" : "positive_effect_p95",
                   std::to_string(largest_p95));
  }
}

TEST_F(VulkanDehazeRenderTest, QualityBaseRetainsAnalysisForDetailPatch) {
  const auto         document = Document();
  const auto         input    = SceneInput();
  VulkanRenderDevice device;
  RenderRequest      base;
  base.resolution.max_edge = 72;
  const auto base_plan     = DehazePlan(document, input, 32.0F, base);
  (void)Render(device, base_plan, input, document, ResultPersistenceScope::SensorDevelopOnly);
  const auto id             = DehazeTransmissionId(base_plan.drt.node_id);
  const auto atmosphere     = DehazeAtmosphereId(base_plan.drt.node_id);
  const auto representation = device.Workspace().Images().PublishedRepresentation(id);
  EXPECT_EQ(device.PassStats().dehaze_analysis_build, 1U);
  EXPECT_NE(representation.identity, 0U);
  EXPECT_EQ(representation.extent, (ImageExtent{kExtent.width, kExtent.height}));
  EXPECT_NE(device.Workspace().Images().PublishedRevision(atmosphere), 0U);
  EXPECT_EQ(device.Workspace().Images().PublishedRevision(base_plan.display_output), 0U);

  (void)Render(device, DehazePlan(document, input, 32.0F, DetailRequest()), input, document);
  EXPECT_EQ(device.PassStats().dehaze_analysis_build, 0U);
  EXPECT_EQ(device.PassStats().dehaze_analysis_reuse, 1U);
  EXPECT_EQ(device.Workspace().Images().PublishedRepresentation(id).identity,
            representation.identity);
}

TEST_F(VulkanDehazeRenderTest, StrengthChangesReuseAnalysisAndGradeChangesRebuildIt) {
  auto               document = Document();
  const auto         input    = SceneInput();
  VulkanRenderDevice device;
  const auto         id   = DehazeTransmissionId(document.Drt()->Id());
  const auto         draw = [&](const PreparedRawInput& source, float strength) {
    return Render(device, DehazePlan(document, source, strength), source, document);
  };
  const auto key = [&] { return device.Workspace().Images().PublishedRepresentation(id).identity; };

  // Exercise active Diffusion as a linear consumer of both signs of Dehaze.
  document.Drt()->Params().ApplyDiffusionStrength(0.2F);
  const auto first     = draw(input, 35.0F);
  const auto first_key = key();
  const auto first_display_key =
      BuildFrameResultContentKeys(DehazePlan(document, input, 35.0F), input, document).drt_display;
  const auto changed_display_key =
      BuildFrameResultContentKeys(DehazePlan(document, input, -20.0F), input, document).drt_display;
  EXPECT_NE(first_display_key, changed_display_key);
  const auto changed = draw(input, -20.0F);
  EXPECT_NE(first, changed);
  EXPECT_EQ(device.PassStats().dehaze_analysis_reuse, 1U);
  EXPECT_EQ(device.PassStats().dehaze_analysis_build, 0U);
  EXPECT_EQ(device.PassStats().diffusion_scatter_rebuild, 1U);
  EXPECT_EQ(key(), first_key);
  document.Drt()->Params().ApplyDiffusionStrength(0.35F);
  (void)draw(input, -20.0F);
  EXPECT_EQ(device.PassStats().dehaze_analysis_reuse, 1U);
  EXPECT_EQ(key(), first_key);

  auto* exposure = dynamic_cast<ExposureModel*>(
      document.PrimaryGrade()->FindAdjustmentByType(type_ids::Exposure()));
  ASSERT_NE(exposure, nullptr);
  exposure->SetValue(0.4F);
  (void)draw(input, 35.0F);
  EXPECT_EQ(device.PassStats().dehaze_analysis_build, 1U);
  const auto exposure_key = key();
  EXPECT_NE(exposure_key, first_key);

  grade_mask_test::AddRadialMask(document, MaskId{"mask.dehaze"});
  (void)draw(input, 35.0F);
  const auto mask_key = key();
  EXPECT_EQ(device.PassStats().dehaze_analysis_build, 1U);
  EXPECT_NE(mask_key, exposure_key);
  document.PrimaryGrade()->SetMaskOpacity(MaskId{"mask.dehaze"}, 0.4F);
  (void)draw(input, 35.0F);
  const auto opacity_key = key();
  EXPECT_EQ(device.PassStats().dehaze_analysis_build, 1U);
  EXPECT_NE(opacity_key, mask_key);

  const auto new_input = SceneInput(0.08F);
  (void)draw(new_input, 35.0F);
  EXPECT_EQ(device.PassStats().dehaze_analysis_build, 1U);
  EXPECT_NE(key(), opacity_key);
}

TEST_F(VulkanDehazeRenderTest, FrameBindingUsesDocumentStrengthWithoutRecompilingTheStaticPlan) {
  auto               document = Document();
  const auto         input    = SceneInput();
  VulkanRenderDevice device;
  auto               plan    = GraphCompiler::CompileStatic(document, input.CompileSource());
  const auto         request = DetailRequest();
  const auto         draw    = [&] {
    GraphCompiler::BindFrameGeometry(plan, document, request);
    return Render(device, plan, input, document);
  };
  const auto original = draw();
  EXPECT_FALSE(plan.dehaze.has_value());

  document.Drt()->Params().ApplyDehazeStrength(-42.0f);
  const auto edited = draw();
  ASSERT_TRUE(plan.dehaze.has_value());
  EXPECT_FLOAT_EQ(plan.dehaze->strength, -42.0f);
  EXPECT_NE(edited, original);
  EXPECT_EQ(device.PassStats().dehaze_analysis_build, 1U);

  document.Drt()->Params().ApplyDehazeStrength(0.0f);
  EXPECT_EQ(draw(), original);
  EXPECT_FALSE(plan.dehaze.has_value());
  EXPECT_EQ(device.PassStats().dehaze_analysis_build, 0U);
}

TEST_F(VulkanDehazeRenderTest, FailedAnalysisDoesNotPublishCacheResult) {
  const auto                     document = Document();
  const auto                     input    = SceneInput();
  VulkanRenderDevice             device;
  auto                           plan       = DehazePlan(document, input, 50.0F, DetailRequest());
  const auto                     id         = DehazeTransmissionId(plan.drt.node_id);
  const auto                     atmosphere = DehazeAtmosphereId(plan.drt.node_id);
  // Reject the output after analysis has recorded writes into the same workspace.
  const ExportColorProfileConfig invalid_hdr{ColorUtils::ColorSpace::REC2020,
                                             ColorUtils::EOTF::ST2084, -1.0F};
  plan.output_color_override = invalid_hdr;
  EXPECT_THROW((void)Render(device, plan, input, document), std::runtime_error);
  EXPECT_EQ(device.PassStats().dehaze_analysis_build, 1U);
  EXPECT_FALSE(device.Workspace().IsRendering());
  EXPECT_EQ(device.Workspace().Images().PublishedRevision(id), 0U);
  EXPECT_EQ(device.Workspace().Images().PublishedRevision(atmosphere), 0U);
  EXPECT_EQ(device.Workspace().Images().Find(id), nullptr);

  plan.output_color_override.reset();
  const auto recovered = Render(device, plan, input, document);
  ExpectFiniteImage("retry", recovered, plan.geometry.render_extent.width,
                    plan.geometry.render_extent.height);
  EXPECT_EQ(device.PassStats().dehaze_analysis_build, 1U);
  EXPECT_NE(device.Workspace().Images().PublishedRevision(id), 0U);
  EXPECT_NE(device.Workspace().Images().PublishedRevision(atmosphere), 0U);

  const auto previous_identity   = device.Workspace().Images().PublishedRepresentation(id).identity;
  const auto previous_revision   = device.Workspace().Images().PublishedRevision(id);
  const auto changed             = SceneInput(0.12F);
  auto       new_plan            = DehazePlan(document, changed, 50.0F, DetailRequest());
  new_plan.output_color_override = invalid_hdr;
  EXPECT_THROW((void)Render(device, new_plan, changed, document), std::runtime_error);
  EXPECT_EQ(device.PassStats().dehaze_analysis_build, 1U);
  EXPECT_EQ(device.Workspace().Images().PublishedRepresentation(id).identity, previous_identity);
  EXPECT_EQ(device.Workspace().Images().PublishedRevision(id), previous_revision);
  new_plan.output_color_override.reset();
  (void)Render(device, new_plan, changed, document);
  EXPECT_NE(device.Workspace().Images().PublishedRepresentation(id).identity, previous_identity);
}

TEST_F(VulkanDehazeRenderTest, RotatedAnalysisExcludesPaddingAndKeepsTheKeyAfterCropping) {
  auto       document = Document();
  const auto input    = SceneInput();
  document.Geometry().SetRotationDegrees(27.0F);
  VulkanRenderDevice device;
  const auto         plan = DehazePlan(document, input, -40.0F);
  (void)Render(device, plan, input, document);
  const auto  id       = DehazeTransmissionId(plan.drt.node_id);
  const auto  map      = DownloadImage(device, id);
  const auto& geometry = plan.dehaze->analysis_geometry;
  const auto  extent   = geometry.render_extent;
  ASSERT_EQ(map.size(), 4U * extent.width * extent.height);
  EXPECT_EQ(map[2], 0.0F);
  EXPECT_EQ(map[((extent.height / 2) * extent.width + extent.width / 2) * 4 + 2], 1.0F);
  const auto key = device.Workspace().Images().PublishedRepresentation(id).identity;

  document.Geometry().SetCropRect({0.15F, 0.20F, 0.62F, 0.58F});
  (void)Render(device, DehazePlan(document, input, -40.0F, DetailRequest()), input, document);
  EXPECT_EQ(device.PassStats().dehaze_analysis_reuse, 1U);
  EXPECT_EQ(device.Workspace().Images().PublishedRepresentation(id).identity, key);
}

TEST_F(VulkanDehazeRenderTest, FirstRawExportBuildsTheSameFixedAnalysisRegardlessOfOutputSize) {
  const auto path =
      std::filesystem::path{ALCEDO_CI_RAW_FIXTURE_ROOT} / "credit @ryanbreitkreutz _DSC0027.ARW";
  std::ifstream stream(path, std::ios::binary | std::ios::ate);
  ASSERT_TRUE(stream.is_open()) << path;
  const auto bytes = static_cast<std::streamsize>(stream.tellg());
  ASSERT_GT(bytes, 0);
  std::vector<std::byte> encoded(static_cast<std::size_t>(bytes));
  stream.seekg(0);
  ASSERT_TRUE(stream.read(reinterpret_cast<char*>(encoded.data()), bytes));
  const auto input    = RawInputLoader::LoadEncoded(encoded, DecodeRes::FULL);
  auto       document = CreateDefaultPipelineDocument();
  Image      source;
  MetadataExtractor::ExtractEXIF_ToImage(path, source);
  ASSERT_TRUE(source.HasRawColorContext());
  ASSERT_TRUE(source.GetRawColorContext().color_matrices_valid_);
  BindImportedCameraProfile(document, source.GetRawColorContext());
  RenderRequest export_request;
  export_request.resolution.quality  = RenderQuality::Export;
  export_request.resolution.max_edge = 640;
  const auto plan                    = DehazePlan(document, input, 25.0F, export_request);
  const auto extent                  = plan.dehaze->analysis_geometry.render_extent;
  ASSERT_EQ(std::max(extent.width, extent.height), kDehazeAnalysisLongEdge);

  VulkanRenderDevice device;
  const auto         first =
      Render(device, plan, input, document, ResultPersistenceScope::AllCurrentResults,
             TransientAllocationPolicy::ExactRelease);
  ExpectFiniteImage("cold RAW export", first, plan.geometry.render_extent.width,
                    plan.geometry.render_extent.height);
  EXPECT_EQ(device.PassStats().dehaze_analysis_build, 1U);
  EXPECT_EQ(device.PassStats().sensor_develop_execute, 1U);
  const auto id       = DehazeTransmissionId(plan.drt.node_id);
  const auto identity = device.Workspace().Images().PublishedRepresentation(id).identity;
  export_request.resolution.max_edge = 520;
  auto smaller                       = DehazePlan(document, input, 25.0F, export_request);
  smaller.output_color_override =
      ExportColorProfileConfig{ColorUtils::ColorSpace::REC2020, ColorUtils::EOTF::ST2084, 600.0F};
  const auto second =
      Render(device, smaller, input, document, ResultPersistenceScope::AllCurrentResults,
             TransientAllocationPolicy::ExactRelease);
  ExpectFiniteImage("resized RAW export", second, smaller.geometry.render_extent.width,
                    smaller.geometry.render_extent.height);
  EXPECT_EQ(device.PassStats().dehaze_analysis_reuse, 1U);
  EXPECT_EQ(device.Workspace().Images().PublishedRepresentation(id).identity, identity);
}

}  // namespace
}  // namespace alcedo
