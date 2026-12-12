//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// Grade Sharpen on the Vulkan backend (#1492, plan node_detail_and_inspection_plan.md phases 2 and
// 3): the Detail stage at the head of its Color Grade, the mix and the mask applied once, the
// curve input histogram after the stage, and a region render against the full render.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "../graph/grade_owned_mask_support.hpp"
#include "../graph/test_camera_profile.hpp"
#include "../input/prepared_raw_test_support.hpp"
#include "curve_input_histogram_test_support.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/mask/mask_model.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/operators/models/sharpen_model.hpp"
#include "edit/runtime/curve_input_histogram.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/vulkan/vulkan_develop_pass.hpp"
#include "edit/runtime/vulkan/vulkan_geometry_camera_pass.hpp"
#include "edit/runtime/vulkan/vulkan_primary_grade_pass.hpp"
#include "edit/runtime/vulkan/vulkan_renderer.hpp"
#include "image/image_buffer.hpp"
#include "multi_grade_runtime_test_support.hpp"
#include "vulkan_pass_test_support.hpp"
#include "vulkan_workspace_test_support.hpp"

namespace alcedo {
namespace {

using namespace vulkan_pass_test;

constexpr std::uint32_t kWidth  = 96;
constexpr std::uint32_t kHeight = 64;

/// Scene-linear camera RGB with texture: a vertical step of two stops at the middle column, a
/// sine pattern of period 12 pixels, and a checker of +-4 % on every other pixel. Slightly warm.
auto MakeTexturePlane(std::uint32_t width, std::uint32_t height) -> HostImagePlane {
  HostImagePlane plane;
  plane.extent       = {width, height};
  plane.stride_bytes = width * 16U;
  plane.format       = HostPixelFormat::F32Rgba;
  auto  storage      = std::shared_ptr<std::byte>(new std::byte[plane.ByteCount()],
                                                  [](std::byte* pointer) { delete[] pointer; });
  auto* pixels       = reinterpret_cast<float*>(storage.get());
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const float step = x < width / 2 ? 0.09F : 0.36F;
      const float wave =
          1.0F + 0.25F * std::sin(6.2831853F * static_cast<float>(x + 2 * y) / 12.0F);
      const float checker = (x + y) % 2 == 0 ? 1.04F : 0.96F;
      const float level   = step * wave * checker;
      const auto  index   = (static_cast<std::size_t>(y) * width + x) * 4;
      pixels[index + 0]   = level * 1.1F;
      pixels[index + 1]   = level;
      pixels[index + 2]   = level * 0.85F;
      pixels[index + 3]   = 1.0F;
    }
  }
  plane.bytes = std::const_pointer_cast<const std::byte>(storage);
  return plane;
}

auto MakeInput(std::uint32_t width = kWidth, std::uint32_t height = kHeight) -> PreparedRawInput {
  return RawInputLoader::FromDirectRgb(MakeTexturePlane(width, height),
                                       gpu_dag_test::FullSensor(width, height));
}

auto GradeSharpen(PipelineDocument& document) -> GradeSharpenModel& {
  return multi_grade_test::GradeAdjustment<GradeSharpenModel>(
      document, document.PrimaryGrade()->Id(), type_ids::GradeSharpen());
}

auto Compile(const PipelineDocument& document, const PreparedRawInput& input) -> ExecutionPlan {
  return GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
}

/// An R8 mask: rows above a quarter of the height 0, rows below three quarters 1, and between them
/// a ramp along x.
auto MakeMaskBytes(std::uint32_t width, std::uint32_t height) -> std::vector<std::byte> {
  std::vector<std::byte> bytes(static_cast<std::size_t>(width) * height);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const auto ramp = static_cast<std::uint32_t>(255U * x / (width - 1));
      bytes[static_cast<std::size_t>(y) * width + x] =
          static_cast<std::byte>(y < height / 4 ? 0U : (y >= 3 * height / 4 ? 255U : ramp));
    }
  }
  return bytes;
}

struct GradeImages {
  std::vector<float>       input;
  std::vector<float>       output;
  VulkanPrimaryGradeResult result;
};

/// Develop, GeometryResample, CameraToAp1, then the Color Grades on @p device. With @p mask, the
/// mask output of the first Grade is that R8 image.
auto RenderGrades(VulkanRenderDevice& device, const PipelineDocument& document,
                  const PreparedRawInput& input, const std::vector<std::byte>* mask = nullptr,
                  CurveInputHistogramRecord* histogram = nullptr) -> GradeImages {
  const auto plan = Compile(document, input);
  device.BeginRender();
  GradeImages images;
  try {
    ExecuteVulkanDevelop(device, plan, input, document);
    ExecuteVulkanGeometryResample(device, plan);
    ExecuteVulkanCameraColor(device, plan, document);
    if (mask != nullptr) {
      const auto& extent = plan.geometry.render_extent;
      auto&       lease  = device.Workspace().AcquireImageForWrite(
          plan.FirstGrade()->mask_output, {extent.width, extent.height, TextureFormat::R8});
      device.Workspace().Device().UploadTexture2D(lease.Texture(), *mask, device.CommandContext());
    }
    images.result = ExecuteVulkanPrimaryGrade(device, plan, input, document, histogram);
    device.EndRender();
    device.WaitIdle();
  } catch (...) {
    device.CancelRender();
    throw;
  }
  images.input  = DownloadImage(device, plan.develop_output);
  images.output = DownloadScene(device, images.result.output_binding);
  device.PublishResults();
  return images;
}

auto MaxDifference(std::span<const float> a, std::span<const float> b) -> float {
  float largest = 0.0F;
  for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
    largest = std::max(largest, std::fabs(a[i] - b[i]));
  }
  return largest;
}

class VulkanGradeSharpenTest : public vulkan_workspace_test::VulkanWorkspaceFixture {};

TEST_F(VulkanGradeSharpenTest, GradeSharpenRunsFirstInItsGrade) {
  const auto input    = MakeInput();
  auto       document = multi_grade_test::MakeIdentityGradeDocument();
  multi_grade_test::GradeAdjustment<ExposureModel>(document, document.PrimaryGrade()->Id(),
                                                   type_ids::Exposure())
      .SetValue(0.5F);
  VulkanRenderDevice device;
  const auto         flat = RenderGrades(device, document, input);
  EXPECT_EQ(flat.result.detail_pass_count, 0U);
  EXPECT_EQ(flat.result.pointwise_dispatch_count, 1U);

  GradeSharpen(document).SetAmount(60.0F);
  GradeSharpen(document).SetRadius(2.0F);
  const auto sharpened = RenderGrades(device, document, input);
  EXPECT_EQ(sharpened.result.detail_pass_count, 1U);
  EXPECT_EQ(sharpened.result.pointwise_dispatch_count, 1U);
  ExpectFiniteImage("sharpened", sharpened.output, kWidth, kHeight);
  EXPECT_GT(MaxDifference(sharpened.output, flat.output), 1.0e-3F);
}

TEST_F(VulkanGradeSharpenTest, ZeroMixAndHiddenGradesRunNoDetailPass) {
  const auto input    = MakeInput();
  auto       document = multi_grade_test::MakeIdentityGradeDocument();
  GradeSharpen(document).SetAmount(60.0F);
  document.PrimaryGrade()->SetMix(0.0F);
  VulkanRenderDevice device;
  const auto         zero_mix = RenderGrades(device, document, input);
  EXPECT_EQ(zero_mix.result.detail_pass_count, 0U);
  EXPECT_EQ(zero_mix.result.pointwise_dispatch_count, 0U);
  EXPECT_EQ(MaxDifference(zero_mix.output, zero_mix.input), 0.0F);

  document.PrimaryGrade()->SetMix(1.0F);
  document.PrimaryGrade()->SetEnabled(false);
  const auto plan = Compile(document, input);
  EXPECT_EQ(plan.FirstGrade(), nullptr);
}

// A Grade with only Grade Sharpen: outside the mask the output is the Grade input; at partial
// coverage the change scales with the coverage, and the mix multiplies it once more.
TEST_F(VulkanGradeSharpenTest, MaskAndMixApplyTheChangeOnce) {
  const auto input    = MakeInput();
  auto       document = multi_grade_test::MakeIdentityGradeDocument();
  GradeSharpen(document).SetAmount(80.0F);
  GradeSharpen(document).SetRadius(2.0F);
  const auto         mask = MakeMaskBytes(kWidth, kHeight);
  VulkanRenderDevice device;
  const auto         full = RenderGrades(device, document, input);
  // A Mask in the document compiles the mask output; the test writes its R8 image.
  MaskModel          radial;
  radial.id     = MaskId{"mask.radial"};
  radial.source = RadialMaskSource{};
  (void)grade_mask_test::AddMask(*document.PrimaryGrade(), std::move(radial));
  document.MarkTopologyChanged();
  const auto masked = RenderGrades(device, document, input, &mask);
  document.PrimaryGrade()->SetMix(0.5F);
  const auto half_mix = RenderGrades(device, document, input, &mask);

  const auto at       = [](std::uint32_t x, std::uint32_t y, std::uint32_t c) {
    return (static_cast<std::size_t>(y) * kWidth + x) * 4 + c;
  };
  float uncovered = 0.0F;
  float covered   = 0.0F;
  for (std::uint32_t y = 0; y < kHeight; ++y) {
    for (std::uint32_t x = 0; x < kWidth; ++x) {
      for (std::uint32_t c = 0; c < 3; ++c) {
        if (y < kHeight / 4) {
          uncovered = std::max(uncovered,
                               std::fabs(masked.output[at(x, y, c)] - masked.input[at(x, y, c)]));
        } else if (y >= 3 * kHeight / 4) {
          covered =
              std::max(covered, std::fabs(masked.output[at(x, y, c)] - full.output[at(x, y, c)]));
        }
      }
    }
  }
  EXPECT_EQ(uncovered, 0.0F) << "the Grade changes pixels outside its mask";
  EXPECT_LT(covered, 1.0e-6F) << "full coverage differs from the unmasked Grade";

  // Partial coverage: the change is the coverage times the full change, and the mix halves it.
  double compared = 0.0;
  for (std::uint32_t y = kHeight / 4; y < 3 * kHeight / 4; ++y) {
    for (std::uint32_t x = 0; x < kWidth; ++x) {
      const float coverage = static_cast<float>(255U * x / (kWidth - 1)) / 255.0F;
      for (std::uint32_t c = 0; c < 3; ++c) {
        const float change = full.output[at(x, y, c)] - full.input[at(x, y, c)];
        EXPECT_NEAR(masked.output[at(x, y, c)] - masked.input[at(x, y, c)], coverage * change,
                    2.0e-6F)
            << x << "," << y;
        EXPECT_NEAR(half_mix.output[at(x, y, c)] - half_mix.input[at(x, y, c)],
                    0.5F * coverage * change, 2.0e-6F)
            << x << "," << y;
        compared += std::fabs(change);
      }
    }
  }
  EXPECT_GT(compared, 1.0e-2) << "Grade Sharpen does not change the partially covered rows";
}

// Without the Local Laplacian stage the curve input is the Grade Sharpen output before the mix.
TEST_F(VulkanGradeSharpenTest, CurveInputHistogramCountsTheSharpenedImage) {
  const auto input    = MakeInput(320, 240);
  auto       document = multi_grade_test::MakeIdentityGradeDocument();
  GradeSharpen(document).SetAmount(100.0F);
  GradeSharpen(document).SetRadius(3.0F);
  document.PrimaryGrade()->SetMix(0.6F);
  VulkanRenderDevice        device;
  CurveInputHistogramRecord record{document.PrimaryGrade()->Id()};
  const auto                images = RenderGrades(device, document, input, nullptr, &record);
  ASSERT_TRUE(record.recorded);
  const auto counts = ReadCurveInputHistogramCounts(device, record.grade_id);

  document.PrimaryGrade()->SetMix(1.0F);
  const auto unmixed = RenderGrades(device, document, input);
  struct Rgb {
    float r = 0.0F;
    float g = 0.0F;
    float b = 0.0F;
  };
  const auto pixels_of = [](const std::vector<float>& image) {
    std::vector<Rgb> pixels(image.size() / 4);
    for (std::size_t i = 0; i < pixels.size(); ++i) {
      pixels[i] = {image[i * 4], image[i * 4 + 1], image[i * 4 + 2]};
    }
    return pixels;
  };
  EXPECT_EQ(counts, curve_histogram_test::ReferenceCounts(pixels_of(unmixed.output), 320, 240));
  EXPECT_NE(counts, curve_histogram_test::ReferenceCounts(pixels_of(images.input), 320, 240));
}

/// One render through the Vulkan renderer: host display pixels and the geometry it returns.
struct HostRender {
  std::vector<float>     pixels;
  ResolvedRenderGeometry geometry;
};

auto RenderDisplay(VulkanRenderer& renderer, const PipelineDocument& document,
                   const std::shared_ptr<const PreparedRawInput>& input,
                   const RenderRequest&                           geometry) -> HostRender {
  PipelineApplyRequest request;
  request.role                = ExecutorRole::Batch;
  request.decode_res          = DecodeRes::FULL;
  request.geometry            = geometry;
  request.require_host_output = true;
  request.prepared_input      = input;
  const auto snapshot         = PipelineGraphSnapshot::Preview(
      document.Freeze(), 1, PipelineLineageId::Next(), transaction_chain_hash_t{});
  auto       rendered = renderer.RenderImage(*snapshot, nullptr, request);
  HostRender result;
  result.geometry = rendered.geometry;
  const auto& mat = rendered.pixels->GetCPUData();
  result.pixels.assign(reinterpret_cast<const float*>(mat.data),
                       reinterpret_cast<const float*>(mat.data) + mat.total() * 4);
  return result;
}

// A region render reads the pixels around its region that the neighborhood operations need, so it
// equals the same pixels of the full render, also at its borders and at an odd origin.
TEST_F(VulkanGradeSharpenTest, RegionRenderEqualsTheFullRenderAtItsBorders) {
  constexpr std::uint32_t kFullWidth  = 192;
  constexpr std::uint32_t kFullHeight = 128;
  const auto input = std::make_shared<const PreparedRawInput>(MakeInput(kFullWidth, kFullHeight));
  auto       document = multi_grade_test::MakeIdentityGradeDocument();
  GradeSharpen(document).SetAmount(80.0F);
  GradeSharpen(document).SetRadius(4.0F);
  auto* post =
      dynamic_cast<SharpenModel*>(document.Drt()->FindAdjustmentByType(type_ids::Sharpen()));
  ASSERT_NE(post, nullptr);
  post->SetAmount(50.0F);
  post->SetRadius(2.0F);

  VulkanRenderer renderer(ExecutorRole::Batch);
  const auto     full = RenderDisplay(renderer, document, input, RenderRequest{});
  ASSERT_EQ(full.pixels.size(), static_cast<std::size_t>(kFullWidth) * kFullHeight * 4);

  constexpr std::uint32_t kX = 61;
  constexpr std::uint32_t kY = 47;
  constexpr std::uint32_t kW = 50;
  constexpr std::uint32_t kH = 34;
  RenderRequest           region;
  region.view.visible_rect_in_edit_space =
      NormalizedRect{static_cast<float>(kX) / kFullWidth, static_cast<float>(kY) / kFullHeight,
                     static_cast<float>(kW) / kFullWidth, static_cast<float>(kH) / kFullHeight};
  region.view.viewport_extent = Extent2D{kW, kH};
  const auto part             = RenderDisplay(renderer, document, input, region);
  ASSERT_EQ(part.geometry.render_extent, (Extent2D{kW, kH}));
  ASSERT_EQ(part.pixels.size(), static_cast<std::size_t>(kW) * kH * 4);

  float border   = 0.0F;
  float interior = 0.0F;
  for (std::uint32_t y = 0; y < kH; ++y) {
    for (std::uint32_t x = 0; x < kW; ++x) {
      const bool at_border = x < 12 || y < 12 || x + 12 >= kW || y + 12 >= kH;
      for (std::uint32_t c = 0; c < 4; ++c) {
        const float a = part.pixels[(static_cast<std::size_t>(y) * kW + x) * 4 + c];
        const float b =
            full.pixels[(static_cast<std::size_t>(y + kY) * kFullWidth + x + kX) * 4 + c];
        (at_border ? border : interior) = std::max(at_border ? border : interior, std::fabs(a - b));
      }
    }
  }
  EXPECT_LT(interior, 1.0e-5F);
  EXPECT_LT(border, 1.0e-5F) << "the region render clamps its neighborhood at its border";
}

}  // namespace
}  // namespace alcedo
