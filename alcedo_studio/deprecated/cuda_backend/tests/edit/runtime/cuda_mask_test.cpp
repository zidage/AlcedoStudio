//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include <cuda_runtime.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "../../support/default_document_with_method.hpp"
#include "../graph/grade_owned_mask_support.hpp"
#include "../graph/test_camera_profile.hpp"
#include "../input/prepared_raw_test_support.hpp"
#include "ai_mask_gpu_coverage_test_support.hpp"
#include "ai_mask_raster_test_support.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/runtime/cuda/cuda_develop_pass.hpp"
#include "edit/runtime/cuda/cuda_mask_pass.hpp"
#include "edit/runtime/cuda/cuda_primary_grade_pass.hpp"
#include "edit/runtime/cuda/cuda_scene_work.hpp"
#include "edit/runtime/frame_scene_binding.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/pass_kind.hpp"
#include "edit/runtime/result_content_key.hpp"
#include "edit/runtime/texture_format.hpp"
#include "gpu/transient_allocation_policy.hpp"
#include "mask_range_test_support.hpp"
#include "multi_grade_runtime_test_support.hpp"
#include "multi_mask_runtime_test_support.hpp"

namespace alcedo {
namespace {

auto HasCudaDevice() -> bool {
  int count = 0;
  return ::cudaGetDeviceCount(&count) == cudaSuccess && count > 0;
}

class CudaMaskFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    if (!HasCudaDevice()) GTEST_SKIP() << "No CUDA device available.";
    SetExtent(16, 12);
  }

  void SetExtent(std::uint32_t width, std::uint32_t height) {
    width_    = width;
    height_   = height;
    prepared_ = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(width, height),
                                              gpu_dag_test::FullSensor(width, height));
    document_ = test::CreateDefaultPipelineDocumentWithMethod(DrtMethod::Aces20);
    gpu_dag_test::EnsureTestCameraProfile(document_);
  }

  auto AttachAnalytic(MaskSourceKind kind) -> const MaskModel& {
    MaskModel mask;
    mask.id = MaskId{"mask.analytic"};
    if (kind == MaskSourceKind::Radial) {
      mask.source = RadialMaskSource{};
    } else {
      mask.source = LinearGradientMaskSource{};
    }
    const auto& result = grade_mask_test::AddMask(*document_.PrimaryGrade(), std::move(mask));
    document_.MarkTopologyChanged();
    return result;
  }

  void Compile(RenderRequest request = {}) {
    plan_ = GraphCompiler::Compile(document_, prepared_.CompileSource(), request);
  }

  void RenderMask() {
    device_.BeginRender();
    (void)ExecuteCudaMask(device_, plan_, document_);
    device_.EndRender();
    device_.WaitIdle();
  }

  auto RenderGrade() -> CudaPrimaryGradeResult {
    device_.BeginRender();
    (void)ExecuteCudaDevelop(device_, plan_, prepared_, document_);
    ExecuteCudaGeometryResample(device_, plan_);
    ExecuteCudaCameraColor(device_, plan_, document_);
    (void)ExecuteCudaMask(device_, plan_, document_);
    auto result = ExecuteCudaPrimaryGrade(device_, plan_, prepared_, document_);
    last_grade_binding_ = result.output_binding;
    device_.EndRender();
    device_.WaitIdle();
    return result;
  }

  auto DownloadMask() -> std::vector<std::uint8_t> {
    return DownloadR8(plan_.FirstGrade()->mask_output);
  }

  auto DownloadR8(const GraphValueId& id) -> std::vector<std::uint8_t> {
    auto* lease = device_.Workspace().Images().Find(id);
    EXPECT_NE(lease, nullptr);
    if (lease == nullptr) return {};
    std::vector<std::uint8_t> pixels(lease->Texture().Bytes());
    device_.Workspace().Device().DownloadTexture2D(
        lease->Texture(),
        std::span<std::byte>(reinterpret_cast<std::byte*>(pixels.data()), pixels.size()),
        device_.CommandContext());
    return pixels;
  }

  void ExecutePlan() {
    ASSERT_EQ(device_.Execute(plan_, prepared_, document_), plan_.display_output);
    device_.WaitIdle();
  }

  void ExpectPrimaryUnionMatchesReference() {
    const auto expected = multi_mask_test::EvaluateEnabledUnionR8(
        document_.PrimaryGrade()->Masks(), plan_.geometry);
    multi_mask_test::ExpectR8WithinTolerance(DownloadMask(), expected);
  }

  struct Rgba {
    float r, g, b, a;
  };
  auto DownloadImage(const GraphValueId& id) -> std::vector<Rgba> {
    auto* lease = device_.Workspace().Images().Find(id);
    EXPECT_NE(lease, nullptr);
    if (lease == nullptr) return {};
    std::vector<Rgba> pixels(static_cast<std::size_t>(lease->Texture().Width()) *
                             lease->Texture().Height());
    device_.Workspace().Device().DownloadTexture2D(
        lease->Texture(),
        std::span<std::byte>(reinterpret_cast<std::byte*>(pixels.data()),
                             pixels.size() * sizeof(Rgba)),
        device_.CommandContext());
    return pixels;
  }

  auto DownloadGrade() -> std::vector<Rgba> {
    auto& texture = CudaSceneTexture(device_, last_grade_binding_);
    std::vector<Rgba> pixels(static_cast<std::size_t>(texture.Width()) * texture.Height());
    device_.Workspace().Device().DownloadTexture2D(
        texture,
        std::span<std::byte>(reinterpret_cast<std::byte*>(pixels.data()),
                             pixels.size() * sizeof(Rgba)),
        device_.CommandContext());
    return pixels;
  }

  /// SM6.2: the shared AI Mask checks over this fixture, at the 64 x 48 analysis size.
  auto AiMaskHarness() -> ai_mask_test::AiMaskBackendHarness {
    SetExtent(ai_mask_test::kAnalysisExtent.width, ai_mask_test::kAnalysisExtent.height);
    ai_mask_test::AiMaskBackendHarness h;
    h.document    = [this]() -> PipelineDocument& { return document_; };
    h.compile     = [this](RenderRequest request) { Compile(request); };
    h.plan        = [this]() -> const ExecutionPlan& { return plan_; };
    h.render_mask = [this] {
      device_.BeginRender();
      try {
        (void)ExecuteCudaMask(device_, plan_, document_);
      } catch (...) {
        device_.CancelRender();
        throw;
      }
      device_.EndRender();
      device_.WaitIdle();
    };
    h.download_mask = [this] { return DownloadMask(); };
    h.set_reader    = [this](std::shared_ptr<const MaskAssetReader> reader) {
      device_.Workspace().SetMaskAssets(std::move(reader));
    };
    h.cache_entries   = [this] { return device_.Workspace().MaskCoverage().EntryCount(); };
    h.cache_uploads   = [this] { return device_.Workspace().MaskCoverage().UploadCount(); };
    h.release_session = [this] {
      device_.WaitIdle();
      device_.Workspace().ReleaseSessionResources();
    };
    h.execute_plan     = [this] { ExecutePlan(); };
    h.photo_result_ids = [this] { return ai_mask_test::PublishedPhotoResultIds(device_, plan_); };
    h.published_count  = [this] { return device_.Workspace().Images().PublishedCount(); };
    h.texture_allocations = [this] { return device_.Workspace().Textures().AllocationCount(); };
    h.pass_stats          = [this] { return device_.PassStats(); };
    h.reset_pass_stats    = [this] { device_.ResetPassStats(); };
    h.candidate_coverage  = [this](const AiMaskCoveragePixels& pixels, Extent2D analysis,
                                  AiMaskEdgeAdjustment edge) {
      return ai_mask_test::AcquireCandidateInCoverageWork(device_, pixels, analysis, edge);
    };
    h.stored_coverage = [this](const AiSegmentationMaskSource& source) {
      return ai_mask_test::AcquireStoredInCoverageWork(device_, source);
    };
    h.cache_edge_work  = [this] { return device_.Workspace().MaskCoverage().EdgeWorkCount(); };
    h.cache_used_bytes = [this] { return device_.Workspace().MaskCoverage().UsedBytes(); };
    h.fail_texture_allocation_after = [this](std::uint32_t allocations_to_pass) {
      device_.Workspace().Device().FailTextureAllocationAfter(allocations_to_pass);
    };
    return h;
  }

  /// The shared Luminance Range and Hue Range checks over this fixture, at the 64 x 48 scene size.
  auto MaskRangeHarness() -> mask_range_test::MaskRangeBackendHarness {
    using mask_range_reference::ScenePixel;
    SetExtent(mask_range_reference::kSceneExtent.width, mask_range_reference::kSceneExtent.height);
    mask_range_test::MaskRangeBackendHarness h;
    h.backend                = "cuda";
    h.document               = [this]() -> PipelineDocument& { return document_; };
    h.compile                = [this] { Compile(); };
    h.plan                   = [this]() -> const ExecutionPlan& { return plan_; };
    h.render_mask_with_scene = [this](const MaskId& mask_id, std::span<const ScenePixel> scene) {
      const auto& grade  = *plan_.FirstGrade();
      const auto* source = grade.mask_stack->FindSource(mask_id);
      EXPECT_NE(source, nullptr);
      const auto binding = FrameSceneBinding::CachedImage(
          GraphValueId{NodeId{"test.range_scene"}, PortId{scene.empty() ? "missing" : "image"}});
      device_.BeginRender();
      try {
        if (!scene.empty()) {
          auto& lease = device_.Workspace().AcquireImageForWrite(
              binding.graph_id, {width_, height_, TextureFormat::Rgba32f});
          device_.Workspace().Device().UploadTexture2D(lease.Texture(), std::as_bytes(scene),
                                                       device_.CommandContext());
        }
        (void)ExecuteCudaMask(device_, plan_, document_, grade, *source, binding);
      } catch (...) {
        device_.CancelRender();
        throw;
      }
      device_.EndRender();
      device_.WaitIdle();
      return DownloadR8(source->effective_output);
    };
    h.set_reader = [this](std::shared_ptr<const MaskAssetReader> reader) {
      device_.Workspace().SetMaskAssets(std::move(reader));
    };
    h.execute_plan   = [this] { ExecutePlan(); };
    h.download_scene = [this](const FrameSceneBinding& binding) {
      auto&                   texture = CudaSceneTexture(device_, binding);
      std::vector<ScenePixel> pixels(static_cast<std::size_t>(texture.Width()) * texture.Height());
      device_.Workspace().Device().DownloadTexture2D(
          texture, std::as_writable_bytes(std::span(pixels)), device_.CommandContext());
      return pixels;
    };
    h.download_r8 = [this](const GraphValueId& id) { return DownloadR8(id); };
    return h;
  }

  std::uint32_t    width_  = 0;
  std::uint32_t    height_ = 0;
  PreparedRawInput prepared_;
  PipelineDocument document_;
  ExecutionPlan       plan_;
  CudaRenderDevice    device_;
  FrameSceneBinding   last_grade_binding_{};
};

TEST_F(CudaMaskFixture, CudaRadialMaskMatchesReferenceSpaceEllipseAtPreviewScales) {
  auto radial = std::get<RadialMaskSource>(AttachAnalytic(MaskSourceKind::Radial).source);
  radial.major_radius = 0.3f;
  radial.minor_radius = 0.2f;
  document_.PrimaryGrade()->ReplaceMaskSource(MaskId{"mask.analytic"}, radial);
  Compile();
  RenderMask();
  const auto full = DownloadMask();
  EXPECT_GT(full[(height_ / 2) * width_ + width_ / 2], 240);
  EXPECT_LT(full.front(), 10);
  RenderRequest request;
  request.resolution.render_scale = 0.5f;
  Compile(request);
  RenderMask();
  const auto preview = DownloadMask();
  EXPECT_GT(preview[(plan_.geometry.render_extent.height / 2) * plan_.geometry.render_extent.width +
                    plan_.geometry.render_extent.width / 2],
            230);
  EXPECT_LT(preview.front(), 20);
}

TEST_F(CudaMaskFixture, CudaLinearGradientMaskFollowsReferenceSpaceNormal) {
  AttachAnalytic(MaskSourceKind::LinearGradient);
  LinearGradientMaskSource params;
  params.normal_x            = 0.0f;
  params.normal_y            = 1.0f;
  params.transition_distance = 1.0f;
  document_.PrimaryGrade()->ReplaceMaskSource(MaskId{"mask.analytic"}, params);
  Compile();
  RenderMask();
  const auto pixels = DownloadMask();
  EXPECT_GT(pixels[width_ / 2], pixels[(height_ - 1) * width_ + width_ / 2]);
}

TEST_F(CudaMaskFixture, CudaColorGradeMixUsesInputAtMaskZeroAndAdjustedAtMaskOne) {
  LinearGradientMaskSource full_coverage;
  full_coverage.start_value         = 1.0f;
  full_coverage.end_value           = 1.0f;
  grade_mask_test::AddLinearGradientMask(document_, MaskId{"mask.linear"}, full_coverage);
  auto* exposure = dynamic_cast<ExposureModel*>(
      document_.PrimaryGrade()->FindAdjustmentByType(type_ids::Exposure()));
  ASSERT_NE(exposure, nullptr);
  exposure->SetValue(1.0f);
  Compile();
  const auto full_result = RenderGrade();
  const auto full        = DownloadGrade();

  LinearGradientMaskSource split;
  split.origin_x            = 0.5f;
  split.normal_x            = 1.0f;
  split.normal_y            = 0.0f;
  split.transition_distance = 0.001f;
  split.start_value         = 0.0f;
  split.end_value           = 1.0f;
  document_.PrimaryGrade()->ReplaceMaskSource(MaskId{"mask.linear"}, split);
  Compile();
  const auto mixed  = RenderGrade();
  const auto source = DownloadImage(plan_.develop_output);
  const auto output = DownloadGrade();
  ASSERT_EQ(source.size(), output.size());
  const auto left  = 5 * width_ + 2;
  const auto right = 5 * width_ + width_ - 2;
  EXPECT_NEAR(output[left].r, source[left].r, 1.0e-6f);
  EXPECT_NEAR(output[right].r, full[right].r, 1.0e-6f);
}

TEST_F(CudaMaskFixture, EmptyMaskListUsesFullGradeCoverage) {
  auto* exposure = dynamic_cast<ExposureModel*>(
      document_.PrimaryGrade()->FindAdjustmentByType(type_ids::Exposure()));
  ASSERT_NE(exposure, nullptr);
  exposure->SetValue(1.0f);
  Compile();
  EXPECT_FALSE(plan_.Contains(GpuPassKind::MaskEvaluate));
  ASSERT_EQ(device_.Execute(plan_, prepared_, document_), plan_.display_output);
  device_.WaitIdle();
  last_grade_binding_    = FrameSceneBinding::WorkImage(SceneWorkMember::Member0);
  const auto empty_grade = DownloadGrade();
  const auto empty_keys  = BuildFrameResultContentKeys(plan_, prepared_, document_);

  grade_mask_test::AddRadialMask(document_, MaskId{"mask.radial"});
  Compile();
  ASSERT_EQ(device_.Execute(plan_, prepared_, document_), plan_.display_output);
  device_.WaitIdle();
  last_grade_binding_     = FrameSceneBinding::WorkImage(SceneWorkMember::Member0);
  const auto masked_grade = DownloadGrade();

  document_.PrimaryGrade()->RemoveMask(MaskId{"mask.radial"});
  Compile();
  ASSERT_EQ(device_.Execute(plan_, prepared_, document_), plan_.display_output);
  device_.WaitIdle();
  last_grade_binding_       = FrameSceneBinding::WorkImage(SceneWorkMember::Member0);
  const auto restored_grade = DownloadGrade();
  const auto restored_keys  = BuildFrameResultContentKeys(plan_, prepared_, document_);
  ASSERT_EQ(empty_grade.size(), restored_grade.size());
  EXPECT_NEAR(empty_grade.front().r, restored_grade.front().r, 1.0e-5f);
  EXPECT_EQ(restored_keys.primary_grade, empty_keys.primary_grade);
  EXPECT_GT(std::abs(empty_grade.front().r - masked_grade.front().r), 1.0e-4f);
}

TEST_F(CudaMaskFixture, AllDisabledMasksUseZeroGradeCoverage) {
  auto* exposure = dynamic_cast<ExposureModel*>(
      document_.PrimaryGrade()->FindAdjustmentByType(type_ids::Exposure()));
  ASSERT_NE(exposure, nullptr);
  exposure->SetValue(1.0f);
  grade_mask_test::AddRadialMask(document_, MaskId{"mask.a"});
  grade_mask_test::AddRadialMask(document_, MaskId{"mask.z"});
  document_.PrimaryGrade()->SetMaskEnabled(MaskId{"mask.a"}, false);
  document_.PrimaryGrade()->SetMaskEnabled(MaskId{"mask.z"}, false);
  Compile();
  ASSERT_TRUE(plan_.FirstGrade()->mask_stack.has_value());
  ASSERT_EQ(device_.Execute(plan_, prepared_, document_), plan_.display_output);
  device_.WaitIdle();
  last_grade_binding_ = FrameSceneBinding::WorkImage(SceneWorkMember::Member0);
  const auto keys = BuildFrameResultContentKeys(plan_, prepared_, document_);
  EXPECT_EQ(keys.Value(plan_.FirstGrade()->mask_output), AllDisabledMaskUnionKey());
  const auto scene = DownloadImage(plan_.FirstGrade()->scene_input);
  const auto grade = DownloadGrade();
  ASSERT_EQ(scene.size(), grade.size());
  EXPECT_NEAR(grade.front().r, scene.front().r, 1.0e-5f);
  EXPECT_NEAR(grade[grade.size() / 2].r, scene[scene.size() / 2].r, 1.0e-5f);
}

TEST_F(CudaMaskFixture, OneMaskEditReusesSiblingAndUpstreamResults) {
  RadialMaskSource wide;
  wide.major_radius = 0.45f;
  RadialMaskSource narrow;
  narrow.major_radius = 0.2f;
  grade_mask_test::AddRadialMask(document_, MaskId{"mask.a"}, wide);
  grade_mask_test::AddRadialMask(document_, MaskId{"mask.z"}, narrow);
  Compile();
  ASSERT_EQ(device_.Execute(plan_, prepared_, document_), plan_.display_output);
  device_.WaitIdle();
  const auto before = BuildFrameResultContentKeys(plan_, prepared_, document_);
  ASSERT_TRUE(plan_.FirstGrade()->mask_stack.has_value());
  const auto sibling = plan_.FirstGrade()->mask_stack->sources[1].effective_output;
  document_.PrimaryGrade()->SetMaskOpacity(MaskId{"mask.a"}, 0.4f);
  const auto after = BuildFrameResultContentKeys(plan_, prepared_, document_);
  EXPECT_EQ(after.develop_image, before.develop_image);
  EXPECT_EQ(after.Value(sibling), before.Value(sibling));
  EXPECT_NE(after.mask, before.mask);
  device_.ResetPassStats();
  ASSERT_EQ(device_.Execute(plan_, prepared_, document_), plan_.display_output);
  device_.WaitIdle();
  EXPECT_GE(device_.PassStats().camera_color_skip, 1U);
  EXPECT_EQ(device_.PassStats().mask_skip, 1U);
  EXPECT_EQ(device_.PassStats().mask_execute, 1U);
  EXPECT_EQ(device_.PassStats().mask_union_execute, 1U);
  EXPECT_EQ(device_.PassStats().mask_union_skip, 0U);
}

TEST_F(CudaMaskFixture, EnabledMasksUseMaximumCoverage) {
  RadialMaskSource left;
  left.center_x     = 0.25f;
  left.major_radius = 0.2f;
  left.minor_radius = 0.2f;
  RadialMaskSource right;
  right.center_x     = 0.75f;
  right.major_radius = 0.2f;
  right.minor_radius = 0.2f;
  grade_mask_test::AddRadialMask(document_, MaskId{"mask.a"}, left);
  grade_mask_test::AddRadialMask(document_, MaskId{"mask.z"}, right);
  document_.PrimaryGrade()->SetMaskOpacity(MaskId{"mask.a"}, 180.0f / 255.0f);
  document_.PrimaryGrade()->SetMaskOpacity(MaskId{"mask.z"}, 200.0f / 255.0f);
  Compile();
  ExecutePlan();
  ExpectPrimaryUnionMatchesReference();
  const auto unified = DownloadMask();
  const auto left_px  = (height_ / 2) * width_ + width_ / 4;
  const auto right_px = (height_ / 2) * width_ + width_ - width_ / 4;
  EXPECT_NEAR(unified[left_px], 180, multi_mask_test::kR8ToleranceCodes);
  EXPECT_NEAR(unified[right_px], 200, multi_mask_test::kR8ToleranceCodes);
  EXPECT_NE(unified[left_px], unified[right_px]);
}

TEST_F(CudaMaskFixture, RadialAndLinearGradientShareUnionRules) {
  RadialMaskSource radial;
  radial.major_radius = 0.25f;
  radial.minor_radius = 0.25f;
  grade_mask_test::AddRadialMask(document_, MaskId{"mask.radial"}, radial);
  LinearGradientMaskSource gradient;
  gradient.transition_distance = 1.0f;
  grade_mask_test::AddLinearGradientMask(document_, MaskId{"mask.linear"}, gradient);
  Compile();
  ExecutePlan();
  const auto combined = DownloadMask();
  ExpectPrimaryUnionMatchesReference();

  document_.PrimaryGrade()->SetMaskEnabled(MaskId{"mask.linear"}, false);
  Compile();
  ExecutePlan();
  const auto radial_only = DownloadMask();
  document_.PrimaryGrade()->SetMaskEnabled(MaskId{"mask.radial"}, false);
  document_.PrimaryGrade()->SetMaskEnabled(MaskId{"mask.linear"}, true);
  Compile();
  ExecutePlan();
  const auto linear_only = DownloadMask();
  ASSERT_EQ(combined.size(), radial_only.size());
  for (std::size_t i = 0; i < combined.size(); ++i) {
    const auto separate_max =
        static_cast<std::uint8_t>(std::max(radial_only[i], linear_only[i]));
    EXPECT_NEAR(combined[i], separate_max, multi_mask_test::kR8ToleranceCodes) << "index " << i;
  }
}

TEST_F(CudaMaskFixture, MaskOpacityAndInvertApplyBeforeUnion) {
  RadialMaskSource radial;
  radial.major_radius = 0.45f;
  radial.minor_radius = 0.45f;
  grade_mask_test::AddRadialMask(document_, MaskId{"mask.invert"}, radial, true);
  document_.PrimaryGrade()->SetMaskOpacity(MaskId{"mask.invert"}, 0.25f);
  LinearGradientMaskSource flat;
  flat.start_value         = 128.0f / 255.0f;
  flat.end_value           = 128.0f / 255.0f;
  flat.transition_distance = 1.0f;
  grade_mask_test::AddLinearGradientMask(document_, MaskId{"mask.flat"}, flat);
  Compile();
  ExecutePlan();
  ExpectPrimaryUnionMatchesReference();
  const auto unified = DownloadMask();
  EXPECT_NEAR(unified.front(), 128, multi_mask_test::kR8ToleranceCodes);
  EXPECT_LT(unified.front(), 200);
  EXPECT_NEAR(unified[(height_ / 2) * width_ + width_ / 2], 128,
              multi_mask_test::kR8ToleranceCodes);
}

TEST_F(CudaMaskFixture, CudaMultiMaskUnionMatchesReference) {
  {
    SCOPED_TRACE("empty list");
    Compile();
    EXPECT_FALSE(plan_.Contains(GpuPassKind::MaskEvaluate));
    ExecutePlan();
  }
  {
    SCOPED_TRACE("three disabled");
    SetExtent(16, 12);
    grade_mask_test::AddRadialMask(document_, MaskId{"mask.a"});
    grade_mask_test::AddRadialMask(document_, MaskId{"mask.b"});
    grade_mask_test::AddRadialMask(document_, MaskId{"mask.c"});
    document_.PrimaryGrade()->SetMaskEnabled(MaskId{"mask.a"}, false);
    document_.PrimaryGrade()->SetMaskEnabled(MaskId{"mask.b"}, false);
    document_.PrimaryGrade()->SetMaskEnabled(MaskId{"mask.c"}, false);
    Compile();
    ExecutePlan();
    ExpectPrimaryUnionMatchesReference();
    const auto disabled = DownloadMask();
    EXPECT_TRUE(std::all_of(disabled.begin(), disabled.end(),
                            [](std::uint8_t value) { return value == 0; }));
  }
  {
    SCOPED_TRACE("one radial");
    SetExtent(16, 12);
    RadialMaskSource radial;
    radial.major_radius = 0.35f;
    grade_mask_test::AddRadialMask(document_, MaskId{"mask.radial"}, radial);
    Compile();
    ExecutePlan();
    ExpectPrimaryUnionMatchesReference();
  }
  {
    SCOPED_TRACE("one linear gradient");
    SetExtent(16, 12);
    LinearGradientMaskSource gradient;
    gradient.transition_distance = 0.8f;
    grade_mask_test::AddLinearGradientMask(document_, MaskId{"mask.linear"}, gradient);
    Compile();
    ExecutePlan();
    ExpectPrimaryUnionMatchesReference();
  }
  {
    SCOPED_TRACE("two source kinds");
    SetExtent(16, 12);
    grade_mask_test::AddRadialMask(document_, MaskId{"mask.radial"});
    grade_mask_test::AddLinearGradientMask(document_, MaskId{"mask.linear"});
    Compile();
    ExecutePlan();
    ExpectPrimaryUnionMatchesReference();
  }
  {
    SCOPED_TRACE("two grades");
    SetExtent(16, 12);
    multi_grade_test::AddCleanGradesBeforeDrt(document_, {"grade.b"});
    RadialMaskSource wide;
    wide.major_radius = 0.4f;
    grade_mask_test::AddRadialMask(document_, MaskId{"mask.primary"}, wide);
    auto* extra = multi_grade_test::GradeNode(document_, "grade.b");
    ASSERT_NE(extra, nullptr);
    LinearGradientMaskSource gradient;
    gradient.transition_distance = 1.0f;
    grade_mask_test::AddMask(*extra, grade_mask_test::MakeLinearGradientMask(
                                         MaskId{"mask.second"}, gradient));
    document_.MarkTopologyChanged();
    Compile();
    ExecutePlan();
    ASSERT_EQ(plan_.grade_nodes.size(), 2U);
    const auto primary = multi_mask_test::EvaluateEnabledUnionR8(
        document_.PrimaryGrade()->Masks(), plan_.geometry);
    multi_mask_test::ExpectR8WithinTolerance(
        DownloadR8(plan_.grade_nodes[0].mask_output), primary);
    const auto second =
        multi_mask_test::EvaluateEnabledUnionR8(extra->Masks(), plan_.geometry);
    multi_mask_test::ExpectR8WithinTolerance(
        DownloadR8(plan_.grade_nodes[1].mask_output), second);
    EXPECT_NE(primary, second);
  }
}

TEST_F(CudaMaskFixture, AiMaskCoverageMatchesIndependentReferenceAtFullAndPreviewScale) {
  auto h = AiMaskHarness();
  ai_mask_test::CheckAiMaskMatchesReferenceAtFullAndPreviewScale(h);
}

TEST_F(CudaMaskFixture, AiMaskCoverageFollowsCropAndRotation) {
  auto h = AiMaskHarness();
  ai_mask_test::CheckAiMaskFollowsCropAndRotation(h);
}

TEST_F(CudaMaskFixture, AiMaskOutsideTextureBoundsIsZero) {
  auto h = AiMaskHarness();
  ai_mask_test::CheckAiMaskOutsideTextureBoundsIsZero(h);
}

TEST_F(CudaMaskFixture, AiMaskInvertAndOpacityApplyBeforeUnion) {
  auto h = AiMaskHarness();
  ai_mask_test::CheckAiMaskInvertAndOpacityApplyBeforeUnion(h);
}

TEST_F(CudaMaskFixture, AiMaskFeatherAndExpandChangeCoverage) {
  auto h = AiMaskHarness();
  ai_mask_test::CheckAiMaskFeatherAndExpandChangeCoverage(h);
}

TEST_F(CudaMaskFixture, AiMaskCoverageTextureUploadsOncePerAsset) {
  auto h = AiMaskHarness();
  ai_mask_test::CheckAiMaskCoverageTextureUploadsOncePerAsset(h);
}

TEST_F(CudaMaskFixture, CoverageOnlyWorkKeepsPhotoResults) {
  auto h = AiMaskHarness();
  ai_mask_test::CheckCoverageOnlyWorkKeepsPhotoResults(h);
}

TEST_F(CudaMaskFixture, AiMaskMissingAssetFailsRender) {
  auto h = AiMaskHarness();
  ai_mask_test::CheckAiMaskMissingAssetFailsRender(h);
}

TEST_F(CudaMaskFixture, GpuExpandMatchesAlternatingMorphologyExactly) {
  auto h = AiMaskHarness();
  ai_mask_test::CheckGpuExpandMatchesAlternatingMorphologyExactly(h);
}

TEST_F(CudaMaskFixture, GpuFeatherMatchesIndependentGaussianWithinOneCode) {
  auto h = AiMaskHarness();
  ai_mask_test::CheckGpuFeatherMatchesIndependentGaussianWithinOneCode(h);
}

TEST_F(CudaMaskFixture, GpuCoverageIncludesFullMarginAtImageBorders) {
  auto h = AiMaskHarness();
  ai_mask_test::CheckGpuCoverageIncludesFullMarginAtImageBorders(h);
}

TEST_F(CudaMaskFixture, EdgeChangeDoesNotUploadOriginalAgain) {
  auto h = AiMaskHarness();
  ai_mask_test::CheckEdgeChangeDoesNotUploadOriginalAgain(h);
}

TEST_F(CudaMaskFixture, FailedEdgeWorkKeepsPublishedCoverage) {
  auto h = AiMaskHarness();
  ai_mask_test::CheckFailedEdgeWorkKeepsPublishedCoverage(h);
}

TEST_F(CudaMaskFixture, LuminanceAndHueRangesMatchTheDoublePrecisionReference) {
  auto h = MaskRangeHarness();
  mask_range_test::CheckRangesMatchDoublePrecisionReference(h);
}

TEST_F(CudaMaskFixture, WrappingHueRangeSelectsHuesOnBothSidesOfZero) {
  auto h = MaskRangeHarness();
  mask_range_test::CheckWrappingHueRangeSelectsHuesOnBothSidesOfZero(h);
}

TEST_F(CudaMaskFixture, FullySelectingRangeMatchesTheMaskWithoutRangesByteForByte) {
  auto h = MaskRangeHarness();
  mask_range_test::CheckFullySelectingRangeMatchesTheMaskWithoutRangesByteForByte(h);
}

TEST_F(CudaMaskFixture, OnlyRangedMasksReadTheGradeInput) {
  auto h = MaskRangeHarness();
  mask_range_test::CheckOnlyRangedMasksReadTheGradeInput(h);
}

TEST_F(CudaMaskFixture, DefaultSaturationThresholdKeepsTheFixedChromaGate) {
  auto h = MaskRangeHarness();
  mask_range_test::CheckDefaultMinChromaKeepsTheFixedChromaGate(h);
}

TEST_F(CudaMaskFixture, RaisedSaturationThresholdDropsLowChromaPixels) {
  auto h = MaskRangeHarness();
  mask_range_test::CheckRaisedMinChromaDropsLowChromaPixels(h);
}

TEST_F(CudaMaskFixture, AiMaskRangeMatchesReference) {
  auto h = MaskRangeHarness();
  mask_range_test::CheckAiMaskRangeMatchesReference(h);
}

TEST_F(CudaMaskFixture, SecondGradeHueRangeReadsFirstGradeOutput) {
  auto h = MaskRangeHarness();
  mask_range_test::CheckSecondGradeHueRangeReadsFirstGradeOutput(h);
}

}  // namespace
}  // namespace alcedo
