//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The pipeline point sample on the Vulkan backend (EY1 of the eyedropper plan, issue #1457): the
// mean of a 5 x 5 pixel square of the camera RGB (`geometry:scene_source`), of the input of a
// Color Grade, and of the HLS input of a Color Grade. Each case checks the sample against the
// values that the render wrote (downloaded images) or against the change that an adjustment makes
// in ACEScc, never against stored values. The renders run the plan executor (`device.Execute`),
// except the Local Laplacian case, which needs the Grade output of `ExecuteVulkanPrimaryGrade`.

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../graph/test_camera_profile.hpp"
#include "../input/prepared_raw_test_support.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/operators/models/curve_model.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/operators/models/sharpen_model.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/pipeline_point_sample.hpp"
#include "edit/runtime/vulkan/vulkan_develop_pass.hpp"
#include "edit/runtime/vulkan/vulkan_geometry_camera_pass.hpp"
#include "edit/runtime/vulkan/vulkan_pass_encoder.hpp"
#include "edit/runtime/vulkan/vulkan_primary_grade_pass.hpp"
#include "multi_grade_runtime_test_support.hpp"
#include "tone_curve_test_curves.hpp"
#include "vulkan_pass_test_support.hpp"
#include "vulkan_workspace_test_support.hpp"

namespace alcedo {
namespace {

using namespace vulkan_pass_test;

constexpr std::uint32_t kWidth         = 64;
constexpr std::uint32_t kHeight        = 48;
/// The ACEScc offset of one stop of Exposure.
constexpr float         kStopAcescc    = 1.0F / 17.52F;
/// Largest difference between a sample and the host mean of the same float values: the order of
/// the sum differs.
constexpr float         kMeanTolerance = 1.0e-5F;

/// Scene-linear camera RGB from 2^-6 to 2^2 along x, with hues that change along y: no two
/// neighbor pixels are equal, so a square at a wrong position gives another mean.
auto MakeSamplePlane(std::uint32_t width, std::uint32_t height) -> HostImagePlane {
  HostImagePlane plane;
  plane.extent       = {width, height};
  plane.stride_bytes = width * 16U;
  plane.format       = HostPixelFormat::F32Rgba;
  auto  storage      = std::shared_ptr<std::byte>(new std::byte[plane.ByteCount()],
                                                  [](std::byte* pointer) { delete[] pointer; });
  auto* pixels       = reinterpret_cast<float*>(storage.get());
  for (std::uint32_t y = 0; y < height; ++y) {
    const float hue = 6.2831853F * static_cast<float>(y) / static_cast<float>(height);
    for (std::uint32_t x = 0; x < width; ++x) {
      const float level =
          std::exp2(-6.0F + 8.0F * static_cast<float>(x) / static_cast<float>(width - 1));
      const auto index  = (static_cast<std::size_t>(y) * width + x) * 4;
      pixels[index + 0] = level * (1.0F + 0.5F * std::cos(hue));
      pixels[index + 1] = level * (1.0F + 0.5F * std::cos(hue - 2.0943951F));
      pixels[index + 2] = level * (1.0F + 0.5F * std::cos(hue + 2.0943951F));
      pixels[index + 3] = 1.0F;
    }
  }
  plane.bytes = std::const_pointer_cast<const std::byte>(storage);
  return plane;
}

auto MakeSampleInput() -> PreparedRawInput {
  return RawInputLoader::FromDirectRgb(MakeSamplePlane(kWidth, kHeight),
                                       gpu_dag_test::FullSensor(kWidth, kHeight));
}

auto Compile(const PipelineDocument& document, const PreparedRawInput& input) -> ExecutionPlan {
  return GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
}

/// UV of the center of pixel (@p x, @p y).
auto PixelCenterUv(std::uint32_t x, std::uint32_t y) -> std::array<float, 2> {
  return {(static_cast<float>(x) + 0.5F) / static_cast<float>(kWidth),
          (static_cast<float>(y) + 0.5F) / static_cast<float>(kHeight)};
}

auto MakeRecord(PipelineSampleStage stage, const NodeId& grade_id, std::uint32_t x, std::uint32_t y)
    -> PipelinePointSampleRecord {
  const auto uv = PixelCenterUv(x, y);
  return PipelinePointSampleRecord{stage, grade_id, uv[0], uv[1], false};
}

/// Host mean of the square of radius kPipelinePointSampleRadius around (@p x, @p y) of the RGBA
/// values @p image, of the pixels inside the image, after @p map of each value.
template <class Map>
auto SquareMean(const std::vector<float>& image, std::uint32_t x, std::uint32_t y, Map&& map)
    -> PipelinePointSample {
  constexpr int         kRadius = static_cast<int>(kPipelinePointSampleRadius);
  std::array<double, 3> sum{};
  std::uint32_t         count = 0;
  for (int dy = -kRadius; dy <= kRadius; ++dy) {
    for (int dx = -kRadius; dx <= kRadius; ++dx) {
      const int px = static_cast<int>(x) + dx;
      const int py = static_cast<int>(y) + dy;
      if (px < 0 || py < 0 || px >= static_cast<int>(kWidth) || py >= static_cast<int>(kHeight)) {
        continue;
      }
      const auto           index = (static_cast<std::size_t>(py) * kWidth + px) * 4;
      std::array<float, 3> value{image[index], image[index + 1], image[index + 2]};
      value = map(value);
      for (std::size_t c = 0; c < 3; ++c) {
        sum[c] += value[c];
      }
      ++count;
    }
  }
  PipelinePointSample mean;
  mean.pixel_count = count;
  for (std::size_t c = 0; c < 3; ++c) {
    mean.rgb[c] = static_cast<float>(sum[c] / count);
  }
  return mean;
}

auto SquareMean(const std::vector<float>& image, std::uint32_t x, std::uint32_t y)
    -> PipelinePointSample {
  return SquareMean(image, x, y, [](const std::array<float, 3>& value) { return value; });
}

void ExpectRgbNear(const std::string& label, const std::array<float, 3>& actual,
                   const std::array<float, 3>& expected, float tolerance) {
  for (std::size_t c = 0; c < 3; ++c) {
    EXPECT_NEAR(actual[c], expected[c], tolerance) << label << ": channel " << c;
  }
}

/// The images and the sample of one render of the plan executor.
struct PlanRender {
  std::optional<PipelinePointSample> sample;
  /// Downloaded for a DevelopCameraRgb record only.
  std::vector<float>                 camera;
  std::vector<float>                 develop;
  std::vector<float>                 display;
};

/// One render of @p document through the plan executor (`VulkanRenderDevice::Execute`), with
/// @p record when it is not null. Reads the sample when the render recorded it.
auto RenderPlan(VulkanRenderDevice& device, const PipelineDocument& document,
                const PreparedRawInput& input, PipelinePointSampleRecord* record = nullptr)
    -> PlanRender {
  const auto plan = Compile(document, input);
  const auto output =
      device.Execute(plan, input, document, true, TransientAllocationPolicy::SessionPacked,
                     ResultPersistenceScope::AllCurrentResults, nullptr, nullptr, nullptr, record);
  device.WaitIdle();
  PlanRender render;
  if (record != nullptr && record->recorded) {
    render.sample = PipelinePointSampleFromSums(*record, ReadPipelinePointSampleSums(device));
  }
  if (record != nullptr && record->stage == PipelineSampleStage::DevelopCameraRgb) {
    render.camera = DownloadImage(device, plan.geometry_output);
  }
  render.develop = DownloadImage(device, plan.develop_output);
  render.display = DownloadImage(device, output);
  return render;
}

auto SetExposure(PipelineDocument& document, const NodeId& grade_id, float stops) -> void {
  multi_grade_test::GradeAdjustment<ExposureModel>(document, grade_id, type_ids::Exposure())
      .SetValue(stops);
}

class VulkanPipelinePointSampleTest : public vulkan_workspace_test::VulkanWorkspaceFixture {};

TEST_F(VulkanPipelinePointSampleTest, GradeInputSampleEqualsMeanOfDevelopImageSquare) {
  const auto input    = MakeSampleInput();
  auto       document = multi_grade_test::MakeIdentityGradeDocument();
  // An adjustment of the Grade itself is after its input: the sample does not see it.
  SetExposure(document, document.PrimaryGrade()->Id(), 1.5F);
  VulkanRenderDevice device;
  auto record = MakeRecord(PipelineSampleStage::GradeInput, document.PrimaryGrade()->Id(), 37, 21);
  const auto render = RenderPlan(device, document, input, &record);
  ASSERT_TRUE(record.recorded);
  ASSERT_TRUE(render.sample.has_value());
  EXPECT_EQ(render.sample->stage, PipelineSampleStage::GradeInput);
  EXPECT_EQ(render.sample->grade_id, document.PrimaryGrade()->Id());
  EXPECT_EQ(render.sample->u, record.u);
  EXPECT_EQ(render.sample->v, record.v);
  EXPECT_EQ(render.sample->pixel_count, kPipelinePointSampleSquareSize);
  ExpectRgbNear("Color Grade input", render.sample->rgb, SquareMean(render.develop, 37, 21).rgb,
                1.0e-4F);
  EXPECT_EQ(device.PassStats().pipeline_point_sample_execute, 1U);
}

TEST_F(VulkanPipelinePointSampleTest,
       GradeHlsInputSampleFollowsExposureAndCurveAndIgnoresSaturation) {
  const auto         input    = MakeSampleInput();
  auto               document = multi_grade_test::MakeIdentityGradeDocument();
  const auto         grade_id = document.PrimaryGrade()->Id();
  constexpr auto     kX       = 30U;
  constexpr auto     kY       = 17U;
  VulkanRenderDevice device;
  const auto         sample_of = [&](const PipelineDocument& current) {
    auto record = MakeRecord(PipelineSampleStage::GradeHlsInput, grade_id, kX, kY);
    auto render = RenderPlan(device, current, input, &record);
    EXPECT_TRUE(record.recorded);
    return render;
  };

  const auto base = sample_of(document);
  ASSERT_TRUE(base.sample.has_value());
  ExpectRgbNear("identity Grade", base.sample->rgb, SquareMean(base.develop, kX, kY).rgb,
                kMeanTolerance);

  SetExposure(document, grade_id, 1.0F);
  const auto exposed = sample_of(document);
  ASSERT_TRUE(exposed.sample.has_value());
  for (std::size_t c = 0; c < 3; ++c) {
    EXPECT_NEAR(exposed.sample->rgb[c] - base.sample->rgb[c], kStopAcescc, kMeanTolerance)
        << "Exposure +1, channel " << c;
  }

  auto& curve =
      multi_grade_test::GradeAdjustment<CurveModel>(document, grade_id, type_ids::Curve());
  curve.SetPoints(tone_curve_test::LiftedMidtonePoints(5, 0.15F, 0.75F, 0.25F));
  const auto splines = tone_curve_test::SolveCurveSplines(curve);
  const auto curved  = sample_of(document);
  ASSERT_TRUE(curved.sample.has_value());
  const auto expected = SquareMean(curved.develop, kX, kY, [&](std::array<float, 3> value) {
    for (std::size_t c = 0; c < 3; ++c) {
      const float shifted = value[c] + kStopAcescc;
      value[c]            = tone_curve::EvaluateToneCurveSpline(
          splines[c + 1], tone_curve::EvaluateToneCurveSpline(splines[0], shifted));
    }
    return value;
  });
  ExpectRgbNear("Exposure +1 and the lifted curve", curved.sample->rgb, expected.rgb,
                kMeanTolerance + tone_curve_test::kGpuCurveTolerance);
  float curve_change = 0.0F;
  for (std::size_t c = 0; c < 3; ++c) {
    curve_change =
        std::max(curve_change, std::fabs(curved.sample->rgb[c] - exposed.sample->rgb[c]));
  }
  EXPECT_GT(curve_change, 1.0e-3F) << "the curve does not change the sampled square";

  // Saturation runs after the HLS adjustment: the HLS input does not change.
  multi_grade_test::GradeAdjustment<SaturationModel>(document, grade_id, type_ids::Saturation())
      .SetValue(1.6F);
  const auto saturated = sample_of(document);
  ASSERT_TRUE(saturated.sample.has_value());
  EXPECT_EQ(saturated.sample->rgb, curved.sample->rgb);
  EXPECT_NE(saturated.display, curved.display) << "the Saturation edit did not render";
}

/// The Grade images of one render of `ExecuteVulkanPrimaryGrade`.
struct GradeRender {
  std::vector<float>                 output;
  std::optional<PipelinePointSample> sample;
};

auto RenderGrades(VulkanRenderDevice& device, const PipelineDocument& document,
                  const PreparedRawInput& input, PipelinePointSampleRecord* record) -> GradeRender {
  const auto plan = Compile(document, input);
  device.BeginRender();
  VulkanPrimaryGradeResult result;
  try {
    ExecuteVulkanDevelop(device, plan, input, document);
    ExecuteVulkanGeometryResample(device, plan);
    ExecuteVulkanCameraColor(device, plan, document);
    result = ExecuteVulkanPrimaryGrade(device, plan, input, document, nullptr, record);
    device.EndRender();
    device.WaitIdle();
  } catch (...) {
    device.CancelRender();
    throw;
  }
  GradeRender render;
  render.output = DownloadScene(device, result.output_binding);
  if (record != nullptr && record->recorded) {
    render.sample = PipelinePointSampleFromSums(*record, ReadPipelinePointSampleSums(device));
  }
  device.PublishResults();
  return render;
}

void RemoveColorAdjustments(PipelineDocument& document) {
  auto* grade = document.PrimaryGrade();
  ASSERT_NE(grade, nullptr);
  for (const auto& type : ColorGradeCompileOrder()) {
    if (ColorGradeCompileGroupOf(type) != ColorGradeCompileGroup::Color) {
      continue;
    }
    const auto* id = grade->FindAdjustmentIdByType(type);
    ASSERT_NE(id, nullptr) << type.Text();
    grade->RemoveAdjustment(AdjustmentInstanceId{*id});
  }
}

// #1492: Grade Sharpen runs before Basic Tone, so the HLS input reads its output. As the only write
// with a mix, it writes the unmixed output, which the sample reads, and a pass without commands
// mixes.
TEST_F(VulkanPipelinePointSampleTest, GradeHlsInputSampleReadsGradeSharpenOutputBeforeMix) {
  constexpr auto kX       = 22U;
  constexpr auto kY       = 30U;
  const auto     input    = MakeSampleInput();
  auto           document = multi_grade_test::MakeIdentityGradeDocument();
  RemoveColorAdjustments(document);
  if (HasFatalFailure()) {
    return;
  }
  const auto grade_id = document.PrimaryGrade()->Id();
  auto&      sharpen  = multi_grade_test::GradeAdjustment<GradeSharpenModel>(document, grade_id,
                                                                             type_ids::GradeSharpen());
  sharpen.SetAmount(80.0F);
  sharpen.SetRadius(2.0F);
  VulkanRenderDevice device;
  const auto         unsharpened = [&] {
    auto copy = PipelineDocument::FromJson(document.ToJson());
    multi_grade_test::GradeAdjustment<GradeSharpenModel>(copy, grade_id, type_ids::GradeSharpen())
        .SetAmount(0.0F);
    return RenderGrades(device, copy, input, nullptr);
  }();
  auto       full_record = MakeRecord(PipelineSampleStage::GradeHlsInput, grade_id, kX, kY);
  const auto full        = RenderGrades(device, document, input, &full_record);
  ASSERT_TRUE(full.sample.has_value());
  ExpectRgbNear("mix 1 against its Grade output", full.sample->rgb,
                SquareMean(full.output, kX, kY).rgb, kMeanTolerance);
  float sharpen_change = 0.0F;
  for (std::size_t i = 0; i < full.output.size(); ++i) {
    sharpen_change = std::max(sharpen_change, std::fabs(full.output[i] - unsharpened.output[i]));
  }
  EXPECT_GT(sharpen_change, 1.0e-3F) << "Grade Sharpen does not change the Grade output";

  document.PrimaryGrade()->SetMix(0.5F);
  const auto plain       = RenderGrades(device, document, input, nullptr);
  auto       half_record = MakeRecord(PipelineSampleStage::GradeHlsInput, grade_id, kX, kY);
  const auto half        = RenderGrades(device, document, input, &half_record);
  ASSERT_TRUE(half.sample.has_value());
  ExpectRgbNear("mix 0.5 against mix 1", half.sample->rgb, full.sample->rgb, 1.0e-6F);
  ExpectEqualToReference("mix 0.5 with the sample against the render without it", plain.output,
                         half.output, kWidth, Uniform(1.0e-6), "the render without it");
  float mix_change = 0.0F;
  for (std::size_t i = 0; i < half.output.size(); ++i) {
    mix_change = std::max(mix_change, std::fabs(half.output[i] - full.output[i]));
  }
  EXPECT_GT(mix_change, 1.0e-4F) << "the mix does not change the Grade output";
}

TEST_F(VulkanPipelinePointSampleTest, GradeHlsInputSampleReadsLocalLaplacianOutputBeforeMix) {
  constexpr auto kX    = 22U;
  constexpr auto kY    = 30U;
  const auto     input = MakeSampleInput();
  {
    // The Local Laplacian stage is the last write: with a mix it writes the unmixed output, which
    // the sample reads, and a pass without commands mixes. The mix-1 output is the unmixed output.
    auto document = multi_grade_test::MakeIdentityGradeDocument();
    RemoveColorAdjustments(document);
    if (HasFatalFailure()) {
      return;
    }
    const auto grade_id = document.PrimaryGrade()->Id();
    multi_grade_test::GradeAdjustment<ShadowsModel>(document, grade_id, type_ids::Shadows())
        .SetValue(70.0F);
    VulkanRenderDevice device;
    auto       full_record = MakeRecord(PipelineSampleStage::GradeHlsInput, grade_id, kX, kY);
    const auto full        = RenderGrades(device, document, input, &full_record);
    ASSERT_TRUE(full.sample.has_value());
    ExpectRgbNear("mix 1 against its Grade output", full.sample->rgb,
                  SquareMean(full.output, kX, kY).rgb, kMeanTolerance);

    document.PrimaryGrade()->SetMix(0.5F);
    const auto plain       = RenderGrades(device, document, input, nullptr);
    auto       half_record = MakeRecord(PipelineSampleStage::GradeHlsInput, grade_id, kX, kY);
    const auto half        = RenderGrades(device, document, input, &half_record);
    ASSERT_TRUE(half.sample.has_value());
    ExpectRgbNear("mix 0.5 against mix 1", half.sample->rgb, full.sample->rgb, 1.0e-6F);
    // The separate mix pass gives the photo pixels of the render without the sample.
    ExpectEqualToReference("mix 0.5 with the sample against the render without it", plain.output,
                           half.output, kWidth, Uniform(1.0e-6), "the render without it");
    float mix_change = 0.0F;
    for (std::size_t i = 0; i < half.output.size(); ++i) {
      mix_change = std::max(mix_change, std::fabs(half.output[i] - full.output[i]));
    }
    EXPECT_GT(mix_change, 1.0e-3F) << "the mix does not change the Grade output";
  }
  {
    // With the Curve after the stage, the mix does not change the HLS input either, and Shadows
    // does: the sample is after the stage.
    auto               document = multi_grade_test::MakeIdentityGradeDocument();
    const auto         grade_id = document.PrimaryGrade()->Id();
    VulkanRenderDevice device;
    auto       flat_record = MakeRecord(PipelineSampleStage::GradeHlsInput, grade_id, kX, kY);
    const auto flat        = RenderGrades(device, document, input, &flat_record);
    multi_grade_test::GradeAdjustment<ShadowsModel>(document, grade_id, type_ids::Shadows())
        .SetValue(70.0F);
    auto       full_record = MakeRecord(PipelineSampleStage::GradeHlsInput, grade_id, kX, kY);
    const auto full        = RenderGrades(device, document, input, &full_record);
    document.PrimaryGrade()->SetMix(0.5F);
    auto       half_record = MakeRecord(PipelineSampleStage::GradeHlsInput, grade_id, kX, kY);
    const auto half        = RenderGrades(device, document, input, &half_record);
    ASSERT_TRUE(flat.sample.has_value());
    ASSERT_TRUE(full.sample.has_value());
    ASSERT_TRUE(half.sample.has_value());
    ExpectRgbNear("mix 0.5 against mix 1 with the Curve", half.sample->rgb, full.sample->rgb,
                  1.0e-6F);
    float shadows_change = 0.0F;
    for (std::size_t c = 0; c < 3; ++c) {
      shadows_change =
          std::max(shadows_change, std::fabs(full.sample->rgb[c] - flat.sample->rgb[c]));
    }
    EXPECT_GT(shadows_change, 1.0e-3F) << "Shadows does not change the HLS input";
  }
}

TEST_F(VulkanPipelinePointSampleTest, SecondGradeSampleIncludesFirstGradeOutput) {
  constexpr auto kX       = 41U;
  constexpr auto kY       = 9U;
  const auto     input    = MakeSampleInput();
  auto           document = multi_grade_test::MakeIdentityGradeDocument();
  multi_grade_test::AddCleanGradesBeforeDrt(document, {"grade.second"});
  const NodeId       second{"grade.second"};
  const auto         first = document.PrimaryGrade()->Id();
  VulkanRenderDevice device;
  const auto         sample_of = [&](const NodeId& grade_id) {
    auto record = MakeRecord(PipelineSampleStage::GradeInput, grade_id, kX, kY);
    auto render = RenderPlan(device, document, input, &record);
    EXPECT_TRUE(record.recorded) << grade_id.Value();
    return render.sample.value_or(PipelinePointSample{});
  };

  const auto second_before = sample_of(second);
  const auto first_before  = sample_of(first);
  SetExposure(document, first, 1.0F);
  const auto second_after = sample_of(second);
  const auto first_after  = sample_of(first);
  for (std::size_t c = 0; c < 3; ++c) {
    EXPECT_NEAR(second_after.rgb[c] - second_before.rgb[c], kStopAcescc, kMeanTolerance)
        << "channel " << c;
  }
  EXPECT_EQ(first_after.rgb, first_before.rgb) << "the first Grade input follows its Exposure";
}

TEST_F(VulkanPipelinePointSampleTest, DevelopCameraRgbSampleIgnoresTemperatureAndTint) {
  constexpr auto     kX       = 12U;
  constexpr auto     kY       = 33U;
  const auto         input    = MakeSampleInput();
  auto               document = multi_grade_test::MakeIdentityGradeDocument();
  VulkanRenderDevice device;
  const auto         render_with = [&](float cct, float tint) {
    DevelopColorTemperatureUpdate update;
    update.wb_mode     = "custom";
    update.custom_cct  = cct;
    update.custom_tint = tint;
    document.Develop()->Params().ApplyColorTemperatureUpdate(update);
    auto record = MakeRecord(PipelineSampleStage::DevelopCameraRgb, NodeId{}, kX, kY);
    auto render = RenderPlan(device, document, input, &record);
    EXPECT_TRUE(record.recorded);
    return render;
  };

  const auto warm = render_with(3500.0F, 20.0F);
  const auto cool = render_with(7500.0F, -15.0F);
  ASSERT_TRUE(warm.sample.has_value());
  ASSERT_TRUE(cool.sample.has_value());
  EXPECT_EQ(warm.sample->stage, PipelineSampleStage::DevelopCameraRgb);
  EXPECT_TRUE(warm.sample->grade_id.Empty());
  EXPECT_EQ(warm.sample->pixel_count, kPipelinePointSampleSquareSize);
  ExpectRgbNear("camera RGB square", warm.sample->rgb, SquareMean(warm.camera, kX, kY).rgb,
                kMeanTolerance);
  EXPECT_EQ(cool.sample->rgb, warm.sample->rgb);
  // The white balance reached the render: the AP1 image after the camera matrix changed.
  const auto warm_ap1 = SquareMean(warm.develop, kX, kY).rgb;
  const auto cool_ap1 = SquareMean(cool.develop, kX, kY).rgb;
  float      change   = 0.0F;
  for (std::size_t c = 0; c < 3; ++c) {
    change = std::max(change, std::fabs(warm_ap1[c] - cool_ap1[c]));
  }
  EXPECT_GT(change, 1.0e-3F);
}

TEST_F(VulkanPipelinePointSampleTest, SampleRequestLeavesPhotoPixelsAndResultKeysEqual) {
  const auto input    = MakeSampleInput();
  auto       document = multi_grade_test::MakeIdentityGradeDocument();
  SetExposure(document, document.PrimaryGrade()->Id(), 0.4F);
  VulkanRenderDevice device;
  // The work of one render: the stages that run, the stages that reuse a valid result, and the
  // result lookups. A render with a sample must do the same work as a render without one: a
  // changed result key would miss the results of the render before it.
  struct Work {
    std::uint64_t sensor_execute                        = 0;
    std::uint64_t sensor_skip                           = 0;
    std::uint64_t geometry_execute                      = 0;
    std::uint64_t geometry_skip                         = 0;
    std::uint64_t camera_execute                        = 0;
    std::uint64_t camera_skip                           = 0;
    std::uint64_t drt_execute                           = 0;
    std::uint64_t drt_skip                              = 0;
    std::uint64_t content_hits                          = 0;
    std::uint64_t content_misses                        = 0;
    std::uint64_t revision_misses                       = 0;

    auto          operator==(const Work&) const -> bool = default;
  };
  const auto work_of = [&device](const auto& render) {
    const auto before = device.PassStats();
    render();
    const auto& after = device.PassStats();
    return Work{after.sensor_develop_execute - before.sensor_develop_execute,
                after.sensor_develop_skip - before.sensor_develop_skip,
                after.geometry_execute - before.geometry_execute,
                after.geometry_skip - before.geometry_skip,
                after.camera_color_execute - before.camera_color_execute,
                after.camera_color_skip - before.camera_color_skip,
                after.drt_execute - before.drt_execute,
                after.drt_skip - before.drt_skip,
                after.result_content_hits - before.result_content_hits,
                after.result_content_misses - before.result_content_misses,
                after.result_revision_misses - before.result_revision_misses};
  };
  PlanRender plain;
  (void)work_of([&] { plain = RenderPlan(device, document, input); });
  const auto repeated = work_of([&] { (void)RenderPlan(device, document, input); });
  EXPECT_EQ(repeated.sensor_execute, 0U) << "the second render did not reuse the Develop result";
  for (const auto stage : {PipelineSampleStage::DevelopCameraRgb, PipelineSampleStage::GradeInput,
                           PipelineSampleStage::GradeHlsInput}) {
    const std::string label{PipelineSampleStageName(stage)};
    auto              record = MakeRecord(
        stage,
        stage == PipelineSampleStage::DevelopCameraRgb ? NodeId{} : document.PrimaryGrade()->Id(),
        20, 20);
    PlanRender sampled;
    const auto samples_before = device.PassStats().pipeline_point_sample_execute;
    const auto work = work_of([&] { sampled = RenderPlan(device, document, input, &record); });
    ASSERT_TRUE(record.recorded) << label;
    EXPECT_EQ(sampled.display, plain.display) << label;
    EXPECT_TRUE(work == repeated) << label << ": the sampled render did other cache work";
    EXPECT_EQ(device.PassStats().pipeline_point_sample_execute, samples_before + 1) << label;
  }
  const auto before_plain = device.PassStats().pipeline_point_sample_execute;
  const auto again        = RenderPlan(device, document, input);
  EXPECT_EQ(again.display, plain.display);
  EXPECT_EQ(device.PassStats().pipeline_point_sample_execute, before_plain)
      << "a render without a request sampled";
}

TEST_F(VulkanPipelinePointSampleTest, SampleOfGradeMissingFromPlanReportsFailure) {
  const auto         input    = MakeSampleInput();
  auto               document = multi_grade_test::MakeIdentityGradeDocument();
  VulkanRenderDevice device;
  auto missing = MakeRecord(PipelineSampleStage::GradeHlsInput, NodeId{"grade.missing"}, 10, 10);
  (void)RenderPlan(device, document, input, &missing);
  EXPECT_FALSE(missing.recorded);

  // A hidden Color Grade is not in the execution plan.
  const auto grade_id = document.PrimaryGrade()->Id();
  document.PrimaryGrade()->SetEnabled(false);
  document.MarkTopologyChanged();
  auto hidden = MakeRecord(PipelineSampleStage::GradeInput, grade_id, 10, 10);
  (void)RenderPlan(device, document, input, &hidden);
  EXPECT_FALSE(hidden.recorded);
  EXPECT_EQ(device.PassStats().pipeline_point_sample_execute, 0U);

  // A record of an earlier render does not carry over: Execute clears it.
  document.PrimaryGrade()->SetEnabled(true);
  document.MarkTopologyChanged();
  auto shown = MakeRecord(PipelineSampleStage::GradeInput, grade_id, 10, 10);
  (void)RenderPlan(device, document, input, &shown);
  ASSERT_TRUE(shown.recorded);
  shown.grade_id = NodeId{"grade.missing"};
  (void)RenderPlan(device, document, input, &shown);
  EXPECT_FALSE(shown.recorded);
}

TEST_F(VulkanPipelinePointSampleTest, SquareAtImageCornerCountsOnlyInsidePixels) {
  const auto         input    = MakeSampleInput();
  auto               document = multi_grade_test::MakeIdentityGradeDocument();
  VulkanRenderDevice device;
  struct Corner {
    float         u;
    float         v;
    std::uint32_t x;
    std::uint32_t y;
  };
  // UV 1 is the last pixel: floor(1 * size) is limited to size - 1.
  for (const auto corner : {Corner{0.0F, 0.0F, 0, 0}, Corner{1.0F, 1.0F, kWidth - 1, kHeight - 1},
                            Corner{0.0F, 1.0F, 0, kHeight - 1}}) {
    PipelinePointSampleRecord record{PipelineSampleStage::GradeInput, document.PrimaryGrade()->Id(),
                                     corner.u, corner.v, false};
    const auto                render = RenderPlan(device, document, input, &record);
    ASSERT_TRUE(render.sample.has_value());
    const auto expected = SquareMean(render.develop, corner.x, corner.y);
    EXPECT_EQ(expected.pixel_count, 9U);
    EXPECT_EQ(render.sample->pixel_count, expected.pixel_count) << corner.u << "," << corner.v;
    ExpectRgbNear("corner", render.sample->rgb, expected.rgb, kMeanTolerance);
  }
  // One pixel from the edge: three columns of five rows.
  auto record = MakeRecord(PipelineSampleStage::GradeInput, document.PrimaryGrade()->Id(), 0, 20);
  const auto render = RenderPlan(device, document, input, &record);
  ASSERT_TRUE(render.sample.has_value());
  EXPECT_EQ(render.sample->pixel_count, 15U);
}

TEST(PipelinePointSamplePixelTest, PointPixelIsFloorOfUvTimesSizeLimitedToTheImage) {
  EXPECT_EQ(PipelinePointSamplePixel(0.0F, 64), 0U);
  EXPECT_EQ(PipelinePointSamplePixel(0.5F, 64), 32U);
  EXPECT_EQ(PipelinePointSamplePixel((10.0F + 0.5F) / 64.0F, 64), 10U);
  EXPECT_EQ(PipelinePointSamplePixel(1.0F, 64), 63U);
  EXPECT_EQ(PipelinePointSamplePixel(-0.2F, 64), 0U);
  EXPECT_EQ(PipelinePointSamplePixel(1.7F, 64), 63U);
  EXPECT_EQ(PipelinePointSamplePixel(std::nanf(""), 64), 0U);
}

TEST(PipelinePointSamplePixelTest, SumsWithoutPixelsGiveNoSample) {
  const PipelinePointSampleRecord record{PipelineSampleStage::GradeInput, NodeId{"grade.a"}, 0.2F,
                                         0.3F, true};
  EXPECT_FALSE(PipelinePointSampleFromSums(record, {0.0F, 0.0F, 0.0F, 0.0F}).has_value());
  const auto sample = PipelinePointSampleFromSums(record, {2.5F, 5.0F, 7.5F, 25.0F});
  ASSERT_TRUE(sample.has_value());
  EXPECT_EQ(sample->pixel_count, 25U);
  EXPECT_EQ(sample->rgb, (std::array<float, 3>{0.1F, 0.2F, 0.3F}));
  EXPECT_EQ(sample->grade_id, NodeId{"grade.a"});
  EXPECT_EQ(sample->u, 0.2F);
  EXPECT_EQ(sample->v, 0.3F);
}

}  // namespace
}  // namespace alcedo
