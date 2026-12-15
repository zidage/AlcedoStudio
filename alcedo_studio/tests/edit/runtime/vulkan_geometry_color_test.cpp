//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The geometry resample, the camera color, and the raster input passes of the Vulkan backend
// (#1036, phase VK7): against the host evaluation of the shared per-pixel code and OpenColorIO,
// the recording rules, and the failures before a command.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "../geometry/perspective_frame_test_support.hpp"
#include "../graph/test_camera_profile.hpp"
#include "../input/prepared_raw_test_support.hpp"
#include "aces2_ocio_reference.hpp"
#include "dng_profile_test_support.hpp"
#include "edit/geometry/render_geometry_resolver.hpp"
#include "edit/geometry/render_request.hpp"
#include "edit/geometry/types.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/image_geometry_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/history/pipeline_history_format.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/runtime/display_to_ap1_math.h"
#include "edit/runtime/drt/aces2_reference_runtime.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/pass_kind.hpp"
#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/vulkan/vulkan_develop_pass.hpp"
#include "edit/runtime/vulkan/vulkan_display_to_ap1_pass.hpp"
#include "edit/runtime/vulkan/vulkan_geometry_camera_pass.hpp"
#include "edit/runtime/vulkan/vulkan_pass_encoder.hpp"
#include "image/image.hpp"
#include "image/metadata_extractor.hpp"
#include "image/raster_color_description.hpp"
#include "json.hpp"
#include "raster_render_test_support.hpp"
#include "vulkan_pass_test_support.hpp"
#include "vulkan_workspace_test_support.hpp"

namespace alcedo {
namespace {

using namespace vulkan_pass_test;

/// The CI Sony ARW of the DCP test (VerifyDcpCameraProfile of dng_profile_test_support.hpp).
constexpr const char* kCiArw =
    "Tag @ryanbreitkreutz - Free files from @signatureeditscoDSC00830.ARW";

/// The `develop.image` of one render and its size.
struct DevelopImages {
  std::vector<float> develop;
  std::uint32_t      width  = 0;
  std::uint32_t      height = 0;
};

/// Develop, GeometryResample, then @p color (CameraToAp1 or DisplayToAp1) on a new Vulkan device.
template <class Color>
auto RenderDevelopImage(const ExecutionPlan& plan, const PreparedRawInput& input,
                        const PipelineDocument& document, Color color) -> DevelopImages {
  VulkanRenderDevice device;
  device.BeginRender();
  ExecuteVulkanDevelop(device, plan, input, document);
  ExecuteVulkanGeometryResample(device, plan);
  color(device, plan, input, document);
  device.EndRender();
  device.WaitIdle();
  DevelopImages images;
  images.develop = DownloadImage(device, plan.develop_output);
  if (const auto* lease = device.Workspace().Images().Find(plan.develop_output)) {
    images.width  = lease->Texture().Width();
    images.height = lease->Texture().Height();
  }
  return images;
}

void VulkanCamera(VulkanRenderDevice& device, const ExecutionPlan& plan, const PreparedRawInput&,
                  const PipelineDocument& document) {
  ExecuteVulkanCameraColor(device, plan, document);
}

auto RenderVulkanRaw(const ExecutionPlan& plan, const PreparedRawInput& input,
                     const PipelineDocument& document) -> DevelopImages {
  return RenderDevelopImage(plan, input, document, VulkanCamera);
}

auto RenderVulkanRaster(const ExecutionPlan& plan, const PreparedRawInput& input,
                        const PipelineDocument& document) -> DevelopImages {
  return RenderDevelopImage(plan, input, document, ExecuteVulkanDisplayToAp1);
}

/// The CI ARW at full size and its color metadata, decoded one time for the run.
struct CameraRawCase {
  std::shared_ptr<const PreparedRawInput> input;
  RawRuntimeColorContext                  color;
};

auto LoadCiArw() -> std::shared_ptr<const CameraRawCase> {
  static std::shared_ptr<const CameraRawCase> loaded;
  if (loaded) {
    return loaded;
  }
  const auto    path = std::filesystem::path(TEST_IMG_PATH) / "ci_rawfiles" / kCiArw;
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) {
    return nullptr;
  }
  std::vector<std::byte> bytes(static_cast<std::size_t>(file.tellg()));
  file.seekg(0);
  file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  Image image(1, path, ImageType::ARW);
  MetadataExtractor::ExtractEXIF_ToImage(path, image);
  if (!image.HasRawColorContext()) {
    return nullptr;
  }
  auto result = std::make_shared<CameraRawCase>();
  result->input =
      std::make_shared<const PreparedRawInput>(RawInputLoader::LoadEncoded(bytes, DecodeRes::FULL));
  result->color = image.GetRawColorContext();
  loaded        = result;
  return loaded;
}

/// The document of @p raw: its imported camera profile, the LMMSE demosaic, and no highlight
/// reconstruction.
auto MakeCameraDocument(const CameraRawCase& raw) -> PipelineDocument {
  auto document = CreateDefaultPipelineDocument();
  gpu_dag_test::ApplyImportedCameraProfile(document, raw.color);
  auto payload                   = document.Develop()->Params().Params();
  payload.demosaic_method        = "lmmse";
  payload.highlights_reconstruct = false;
  document.Develop()->Params().ReplaceParams(payload);
  return document;
}

/// The texel center (x + 0.5, y + 0.5) mapped by the 2 x 3 rows of @p m.
struct Point {
  float x = 0.0F;
  float y = 0.0F;
};

auto RenderToDecoded(const float* m, std::uint32_t x, std::uint32_t y) -> Point {
  const float cx = static_cast<float>(x) + 0.5F;
  const float cy = static_cast<float>(y) + 0.5F;
  return {m[0] * cx + m[1] * cy + m[2], m[3] * cx + m[4] * cy + m[5]};
}

/// The host form of the bilinear and bicubic samples of the geometry resample kernel.
struct HostImage {
  std::vector<float> values;
  int                width  = 0;
  int                height = 0;

  [[nodiscard]] auto Read(int x, int y, const float* border, int c) const -> float {
    if (x < 0 || y < 0 || x >= width || y >= height) {
      return border[c];
    }
    return values[(static_cast<std::size_t>(y) * width + x) * 4 + c];
  }

  [[nodiscard]] auto Bilinear(float sx, float sy, const float* border, int c) const -> float {
    const float px = sx - 0.5F;
    const float py = sy - 0.5F;
    const int   x0 = static_cast<int>(std::floor(px));
    const int   y0 = static_cast<int>(std::floor(py));
    const float fx = px - static_cast<float>(x0);
    const float fy = py - static_cast<float>(y0);
    return Read(x0, y0, border, c) * (1.0F - fx) * (1.0F - fy) +
           Read(x0 + 1, y0, border, c) * fx * (1.0F - fy) +
           Read(x0, y0 + 1, border, c) * (1.0F - fx) * fy +
           Read(x0 + 1, y0 + 1, border, c) * fx * fy;
  }

  static auto CubicWeight(float x) -> float {
    x = std::fabs(x);
    if (x < 1.0F) {
      return ((1.5F * x - 2.5F) * x) * x + 1.0F;
    }
    if (x < 2.0F) {
      return (((-0.5F * x + 2.5F) * x) - 4.0F) * x + 2.0F;
    }
    return 0.0F;
  }

  [[nodiscard]] auto Bicubic(float sx, float sy, const float* border, int c) const -> float {
    const float px   = sx - 0.5F;
    const float py   = sy - 0.5F;
    const int   x0   = static_cast<int>(std::floor(px));
    const int   y0   = static_cast<int>(std::floor(py));
    const float fx   = px - static_cast<float>(x0);
    const float fy   = py - static_cast<float>(y0);
    float       acc  = 0.0F;
    float       wsum = 0.0F;
    for (int j = -1; j <= 2; ++j) {
      const float wy = CubicWeight(static_cast<float>(j) - fy);
      for (int i = -1; i <= 2; ++i) {
        const float w = CubicWeight(static_cast<float>(i) - fx) * wy;
        acc += Read(x0 + i, y0 + j, border, c) * w;
        wsum += w;
      }
    }
    return wsum <= 1.0e-8F ? border[c] : acc / wsum;
  }
};

/// A position ramp in R and G and a texture of 17 levels in B: the bicubic weights see detail.
auto MakeGeometrySource(int width, int height) -> HostImage {
  HostImage image;
  image.width  = width;
  image.height = height;
  image.values.resize(static_cast<std::size_t>(width) * height * 4);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      float* p = &image.values[(static_cast<std::size_t>(y) * width + x) * 4];
      p[0]     = (static_cast<float>(x) + 0.5F) / static_cast<float>(width);
      p[1]     = (static_cast<float>(y) + 0.5F) / static_cast<float>(height);
      p[2]     = static_cast<float>((x * 7 + y * 13) % 17) / 16.0F;
      p[3]     = 1.0F;
    }
  }
  return image;
}

/// Develop of a 64 x 48 DirectRgb input, then the source values of @p source in
/// `develop.sensor_linear`, then GeometryResample on a new Vulkan device.
auto RenderGeometry(const ExecutionPlan& plan, const PreparedRawInput& input,
                    const PipelineDocument& document, const HostImage& source)
    -> std::vector<float> {
  VulkanRenderDevice device;
  device.BeginRender();
  ExecuteVulkanDevelop(device, plan, input, document);
  auto* sensor = device.Workspace().Images().Find(plan.sensor_linear_output);
  EXPECT_NE(sensor, nullptr);
  if (sensor == nullptr) {
    device.CancelRender();
    return {};
  }
  device.Workspace().Device().UploadTexture2D(sensor->Texture(),
                                              std::as_bytes(std::span<const float>(source.values)),
                                              device.CommandContext());
  ExecuteVulkanGeometryResample(device, plan);
  device.EndRender();
  device.WaitIdle();
  const auto* geometry = device.Workspace().Images().Find(plan.geometry_output);
  EXPECT_NE(geometry, nullptr);
  if (geometry == nullptr) {
    return {};
  }
  EXPECT_EQ(geometry->Texture().Width(), plan.geometry.render_extent.width);
  EXPECT_EQ(geometry->Texture().Height(), plan.geometry.render_extent.height);
  return DownloadImage(device, plan.geometry_output);
}

/// The DisplayToAp1 kernel of @p output_kind over interleaved RGB (rows of at most 1024 texels,
/// alpha 0.25); returns interleaved RGB and expects alpha unchanged.
auto RunDisplayToAp1(std::span<const float> packed, const std::vector<float>& rgb,
                     DisplayToAp1Output output_kind) -> std::vector<float> {
  const std::size_t  pixels = rgb.size() / 3;
  const auto         width  = static_cast<std::uint32_t>(std::min<std::size_t>(pixels, 1024));
  const auto         height = static_cast<std::uint32_t>((pixels + width - 1) / width);
  std::vector<float> host(static_cast<std::size_t>(width) * height * 4, 0.0F);
  for (std::size_t i = 0; i < pixels; ++i) {
    host[i * 4]     = rgb[i * 3];
    host[i * 4 + 1] = rgb[i * 3 + 1];
    host[i * 4 + 2] = rgb[i * 3 + 2];
    host[i * 4 + 3] = 0.25F;
  }
  VulkanRenderDevice device;
  auto&              backend     = device.Workspace().Device();
  auto&              context     = device.CommandContext();
  auto               source      = backend.CreateTexture2D(width, height, TextureFormat::Rgba32f);
  auto               destination = backend.CreateTexture2D(width, height, TextureFormat::Rgba32f);
  auto               parameters  = backend.CreateBuffer(packed.size_bytes());
  backend.UploadTexture2D(source, std::as_bytes(std::span<const float>(host)), context);
  backend.UploadBufferRange(parameters, 0, std::as_bytes(packed), context);
  EncodeVulkanDisplayToAp1(backend, context, source, destination, parameters, 0, packed.size(),
                           output_kind);
  backend.SynchronizeRecordedWork(context);
  backend.DownloadTexture2D(destination, std::as_writable_bytes(std::span<float>(host)), context);
  std::vector<float> out(rgb.size());
  for (std::size_t i = 0; i < pixels; ++i) {
    out[i * 3]     = host[i * 4];
    out[i * 3 + 1] = host[i * 4 + 1];
    out[i * 3 + 2] = host[i * 4 + 2];
    EXPECT_EQ(host[i * 4 + 3], 0.25F);
  }
  return out;
}

auto AsRgba(const std::vector<float>& values) -> std::vector<raster_render_test::Rgba> {
  std::vector<raster_render_test::Rgba> pixels(values.size() / 4);
  std::memcpy(pixels.data(), values.data(), pixels.size() * sizeof(raster_render_test::Rgba));
  return pixels;
}

class VulkanGeometryColorTest : public vulkan_workspace_test::VulkanWorkspaceFixture {};

/// The host sample against the Vulkan sample.
constexpr float kHostGeometryTolerance = 1.5e-4F;

TEST_F(VulkanGeometryColorTest, GeometryResampleEqualsTheHostSample) {
  ImageGeometryParams image;
  image.crop_rect        = NormalizedRect{0.25F, 0.25F, 0.50F, 0.50F};
  image.rotation_degrees = 15.0F;
  ViewRequest view;
  view.visible_rect_in_edit_space = NormalizedRect{0.10F, 0.10F, 0.80F, 0.80F};
  view.viewport_extent            = Extent2D{40, 30};
  const auto source_geometry      = MakeSourceGeometry({64, 48}, {64, 48});
  auto       geometry             = ResolveRenderGeometry(source_geometry, image, view, {}, {});
  ASSERT_NE(geometry.render_extent, geometry.decoded_extent);

  auto document = CreateDefaultPipelineDocument();
  gpu_dag_test::EnsureTestCameraProfile(document);
  const auto    input  = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(64, 48),
                                                       gpu_dag_test::FullSensor(64, 48));
  const auto    source = MakeGeometrySource(64, 48);
  RenderRequest request;
  request.view = view;
  for (const auto filter : {TextureFilter::Bilinear, TextureFilter::Bicubic}) {
    const bool bicubic = filter == TextureFilter::Bicubic;
    SCOPED_TRACE(bicubic ? "bicubic" : "bilinear");
    geometry.filter = filter;
    auto plan       = GraphCompiler::Compile(document, input.CompileSource(), request);
    plan.geometry   = geometry;
    plan.encode_geometry_resample = true;

    const auto vulkan   = RenderGeometry(plan, input, document, source);
    const auto render_w = geometry.render_extent.width;
    const auto render_h = geometry.render_extent.height;
    ASSERT_EQ(vulkan.size(), static_cast<std::size_t>(render_w) * render_h * 4);
    float largest = 0.0F;
    for (std::uint32_t y = 0; y < render_h; ++y) {
      for (std::uint32_t x = 0; x < render_w; ++x) {
        const auto  at  = RenderToDecoded(geometry.gpu_data.render_to_decoded, x, y);
        const auto* gpu = &vulkan[(static_cast<std::size_t>(y) * render_w + x) * 4];
        for (int c = 0; c < 4; ++c) {
          const float host = bicubic
                                 ? source.Bicubic(at.x, at.y, geometry.gpu_data.border_rgba, c)
                                 : source.Bilinear(at.x, at.y, geometry.gpu_data.border_rgba, c);
          largest          = std::max(largest, std::fabs(host - gpu[c]));
        }
      }
    }
    std::printf("geometry %s: host against Vulkan, largest %.3g\n",
                bicubic ? "bicubic" : "bilinear", static_cast<double>(largest));
    EXPECT_LT(largest, kHostGeometryTolerance);
  }
}

TEST_F(VulkanGeometryColorTest, EditingPreviewKeepsTheSourceAndProductRenderAppliesStraightening) {
  auto document = CreateDefaultPipelineDocument();
  gpu_dag_test::EnsureTestCameraProfile(document);
  document.Geometry().SetCropRect({0.25F, 0.25F, 0.50F, 0.50F});
  document.Geometry().SetRotationDegrees(90.0F);
  const auto input  = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(64, 48),
                                                    gpu_dag_test::FullSensor(64, 48));
  const auto source = MakeGeometrySource(64, 48);

  for (const auto use :
       {DocumentGeometryUse::GeometryEditingSource, DocumentGeometryUse::ApplyCropAndRotation}) {
    const bool  editing_crop = use == DocumentGeometryUse::GeometryEditingSource;
    const char* view         = editing_crop ? "Editing preview" : "Applied crop";
    SCOPED_TRACE(view);
    const auto    extent = editing_crop ? Extent2D{64, 48} : Extent2D{32, 24};
    RenderRequest request;
    request.document_geometry = use;
    const auto plan           = GraphCompiler::Compile(document, input.CompileSource(), request);
    ASSERT_EQ(plan.geometry.render_extent, extent);

    const auto pixels = RenderGeometry(plan, input, document, source);
    ASSERT_EQ(pixels.size(), static_cast<std::size_t>(extent.width) * extent.height * 4U);
    ExpectFinite(view, pixels);
    ExpectInRange(view, pixels, 0.0F, 1.0F);
    const auto row = static_cast<std::size_t>(extent.height / 2) * extent.width * 4U;
    EXPECT_EQ(plan.encode_geometry_resample, !editing_crop);
    if (editing_crop) {
      // The full source keeps its original ramp direction during crop input.
      EXPECT_GT(pixels[row + (extent.width - 1) * 4U] - pixels[row], 0.95F);
    } else {
      // The settled crop rotates the green ramp so it decreases across the row.
      EXPECT_GT(pixels[row + 1] - pixels[row + (extent.width - 1) * 4U + 1], 0.5F);
    }
  }
}

auto RenderEditedDocumentGeometry(const RenderRequest& request, Extent2D edit_extent,
                                  Extent2D render_extent) -> std::vector<float> {
  auto document = CreateDefaultPipelineDocument();
  gpu_dag_test::EnsureTestCameraProfile(document);
  document.Geometry().SetCropRect({0.25F, 0.25F, 0.50F, 0.50F});
  document.Geometry().SetRotationDegrees(30.0F);

  const auto input = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(64, 48),
                                                   gpu_dag_test::FullSensor(64, 48));
  const auto plan  = GraphCompiler::Compile(document, input.CompileSource(), request);
  EXPECT_FALSE(plan.geometry.projective.has_value());
  EXPECT_TRUE(plan.encode_geometry_resample);
  EXPECT_EQ(plan.geometry.edit_extent, edit_extent);
  EXPECT_EQ(plan.geometry.render_extent, render_extent);

  return RenderGeometry(plan, input, document, MakeGeometrySource(64, 48));
}

auto GeometryPixel(std::span<const float> pixels, std::size_t width, std::size_t x, std::size_t y)
    -> std::span<const float, 4> {
  return pixels.subspan((y * width + x) * 4).first<4>();
}

TEST_F(VulkanGeometryColorTest, PerspectiveResampleMapsPixelCentersInPreviewAndExport) {
  constexpr Extent2D extent{64, 48};
  const auto input = RawInputLoader::FromDirectRgb(
      gpu_dag_test::MakeF32RgbaPlane(extent.width, extent.height),
      gpu_dag_test::FullSensor(extent.width, extent.height));
  auto document = CreateDefaultPipelineDocument();
  gpu_dag_test::EnsureTestCameraProfile(document);
  const auto source = MakeGeometrySource(extent.width, extent.height);

  for (const auto quality : {RenderQuality::Preview, RenderQuality::Export}) {
    SCOPED_TRACE(static_cast<int>(quality));
    RenderRequest request;
    request.final_frame_geometry = gpu_dag_test::kTiltedFrame;
    request.resolution.quality = quality;
    const auto plan = GraphCompiler::Compile(document, input.CompileSource(), request);
    ASSERT_TRUE(plan.encode_geometry_resample);
    ASSERT_TRUE(plan.geometry.projective);
    ASSERT_EQ(plan.geometry.render_extent, extent);
    EXPECT_EQ(plan.geometry.filter,
              quality == RenderQuality::Export ? TextureFilter::Bicubic : TextureFilter::Bilinear);
    const auto pixels = RenderGeometry(plan, input, document, source);
    ASSERT_EQ(pixels.size(), static_cast<std::size_t>(extent.width) * extent.height * 4);
    ExpectFinite("projective geometry", pixels);

    unsigned interior = 0;
    unsigned border = 0;
    for (unsigned y = 0; y < extent.height; ++y) {
      for (unsigned x = 0; x < extent.width; ++x) {
        const auto p = gpu_dag_test::InverseTiltedPosition(extent, x + 0.5, y + 0.5);
        const auto pixel = GeometryPixel(pixels, extent.width, x, y);
        if (p.x < -2.0 || p.y < -2.0 || p.x > extent.width + 2.0 || p.y > extent.height + 2.0) {
          EXPECT_EQ(pixel[0], 0.0F);
          EXPECT_EQ(pixel[1], 0.0F);
          EXPECT_EQ(pixel[2], 0.0F);
          EXPECT_NEAR(pixel[3], 1.0F, 2.0e-4);
          ++border;
        } else if (p.x >= 2.0 && p.y >= 2.0 && p.x < extent.width - 2.0 &&
                   p.y < extent.height - 2.0) {
          // Both interpolation filters reproduce the interior of a linear ramp.
          EXPECT_NEAR(pixel[0], p.x / extent.width, 2.0e-4);
          EXPECT_NEAR(pixel[1], p.y / extent.height, 2.0e-4);
          EXPECT_NEAR(pixel[3], 1.0F, 2.0e-4);
          ++interior;
        }
      }
    }
    EXPECT_GT(interior, 0U);
    EXPECT_GT(border, 0U);
  }
}

TEST_F(VulkanGeometryColorTest, PerspectiveRoiSamplesTheSamePixelsAsTheCompleteFrame) {
  constexpr Extent2D extent{64, 48};
  constexpr Extent2D roi_extent{32, 24};
  const auto input = RawInputLoader::FromDirectRgb(
      gpu_dag_test::MakeF32RgbaPlane(extent.width, extent.height),
      gpu_dag_test::FullSensor(extent.width, extent.height));
  auto document = CreateDefaultPipelineDocument();
  gpu_dag_test::EnsureTestCameraProfile(document);
  const auto source = MakeGeometrySource(extent.width, extent.height);

  RenderRequest request;
  request.final_frame_geometry = gpu_dag_test::kTiltedFrame;
  const auto full_plan = GraphCompiler::Compile(document, input.CompileSource(), request);
  ASSERT_EQ(full_plan.geometry.render_extent, extent);
  const auto full = RenderGeometry(full_plan, input, document, source);
  ASSERT_EQ(full.size(), extent.width * extent.height * 4U);

  request.view.visible_rect_in_edit_space = {0.25F, 0.25F, 0.5F, 0.5F};
  const auto roi_plan = GraphCompiler::Compile(document, input.CompileSource(), request);
  ASSERT_EQ(roi_plan.geometry.render_extent, roi_extent);
  const auto roi = RenderGeometry(roi_plan, input, document, source);
  ASSERT_EQ(roi.size(), roi_extent.width * roi_extent.height * 4U);

  for (unsigned y = 0; y < roi_extent.height; ++y) {
    for (unsigned x = 0; x < roi_extent.width; ++x) {
      const auto actual = GeometryPixel(roi, roi_extent.width, x, y);
      const auto expected = GeometryPixel(full, extent.width, x + extent.width / 4,
                                          y + extent.height / 4);
      for (unsigned channel = 0; channel < 4; ++channel) {
        EXPECT_NEAR(actual[channel], expected[channel], 2.0e-4);
      }
    }
  }
}

TEST_F(VulkanGeometryColorTest, DocumentExportSamplesTheCroppedAndRotatedFrame) {
  constexpr Extent2D extent{32, 24};
  RenderRequest      request;
  request.resolution.quality = RenderQuality::Export;
  const auto pixels          = RenderEditedDocumentGeometry(request, extent, extent);
  ASSERT_EQ(pixels.size(), extent.width * extent.height * 4U);
  ExpectFinite("cropped export", pixels);

  for (std::size_t i = 0; i < pixels.size(); i += 4) {
    // The centered crop stays inside the source. Its position ramps stay away from the border.
    EXPECT_GT(pixels[i], 0.15F);
    EXPECT_LT(pixels[i], 0.85F);
    EXPECT_GT(pixels[i + 1], 0.10F);
    EXPECT_LT(pixels[i + 1], 0.90F);
    EXPECT_NEAR(pixels[i + 3], 1.0F, 1.0e-5F);
  }

  const auto left   = GeometryPixel(pixels, extent.width, 4, 12);
  const auto right  = GeometryPixel(pixels, extent.width, 27, 12);
  const auto top    = GeometryPixel(pixels, extent.width, 16, 3);
  const auto bottom = GeometryPixel(pixels, extent.width, 16, 20);
  EXPECT_GT(left[1], right[1]);
  EXPECT_LT(top[0], bottom[0]);
}

TEST_F(VulkanGeometryColorTest, EditingPreviewShowsTheTransformedSourceWithAnOpaqueBorder) {
  constexpr Extent2D extent{64, 48};
  const auto input = RawInputLoader::FromDirectRgb(
      gpu_dag_test::MakeF32RgbaPlane(extent.width, extent.height),
      gpu_dag_test::FullSensor(extent.width, extent.height));
  auto document = CreateDefaultPipelineDocument();
  gpu_dag_test::EnsureTestCameraProfile(document);
  RenderRequest request;
  request.document_geometry = DocumentGeometryUse::GeometryEditingSource;
  request.final_frame_geometry = gpu_dag_test::kTiltedFrame;
  request.final_frame_geometry->crop_rect = {0.25F, 0.25F, 0.5F, 0.5F};
  request.final_frame_geometry->rotation_degrees = 30.0F;
  const auto plan = GraphCompiler::Compile(document, input.CompileSource(), request);
  const auto [width, height] = plan.geometry.render_extent;
  ASSERT_TRUE(plan.geometry.projective);
  ASSERT_TRUE(plan.geometry.editing_crop_plane);
  ASSERT_EQ(plan.geometry.full_reference_extent, extent);
  const auto pixels = RenderGeometry(plan, input, document, MakeGeometrySource(64, 48));
  ASSERT_EQ(pixels.size(), static_cast<std::size_t>(width) * height * 4U);
  ExpectFinite("transformed editing preview", pixels);
  ExpectInRange("transformed editing preview", pixels, 0.0F, 1.0F + 1.0e-6F);

  // The transformed source outline fits the editing frame. The four bounding-box corners
  // are not all on the source; check the opaque border where every tap lies outside it.
  unsigned border = 0;
  for (const auto [x, y] :
       {std::pair{0U, 0U}, std::pair{width - 1, 0U}, std::pair{0U, height - 1},
        std::pair{width - 1, height - 1}}) {
    const auto source = plan.geometry.projective->render_to_decoded.Map({x + 0.5, y + 0.5});
    if (source.x < -2.0 || source.y < -2.0 ||
        source.x > extent.width + 2.0 || source.y > extent.height + 2.0) {
      const auto pixel = GeometryPixel(pixels, width, x, y);
      EXPECT_EQ(pixel[0], 0.0F);
      EXPECT_EQ(pixel[1], 0.0F);
      EXPECT_EQ(pixel[2], 0.0F);
      EXPECT_NEAR(pixel[3], 1.0F, 1.0e-6F);
      ++border;
    }
  }
  EXPECT_GT(border, 0U);
}

TEST_F(VulkanGeometryColorTest, ReferenceSourceAnalysisKeepsUnrotatedAxesAtResolutionCap) {
  constexpr Extent2D extent{32, 24};
  RenderRequest      request;
  request.document_geometry   = DocumentGeometryUse::ReferenceSource;
  request.resolution.max_edge = extent.width;
  const auto pixels           = RenderEditedDocumentGeometry(request, {64, 48}, extent);
  ASSERT_EQ(pixels.size(), extent.width * extent.height * 4U);
  ExpectInRange("reference source analysis", pixels, 0.0F, 1.0F + 1.0e-6F);

  const auto top_left    = GeometryPixel(pixels, extent.width, 0, 0);
  const auto top_right   = GeometryPixel(pixels, extent.width, extent.width - 1, 0);
  const auto bottom_left = GeometryPixel(pixels, extent.width, 0, extent.height - 1);
  EXPECT_NEAR(top_left[0], bottom_left[0], 1.0e-5F);
  EXPECT_NEAR(top_left[1], top_right[1], 1.0e-5F);
  EXPECT_LT(top_left[0], 0.1F);
  EXPECT_LT(top_left[1], 0.1F);
  EXPECT_GT(top_right[0], 0.9F);
  EXPECT_GT(bottom_left[1], 0.9F);
}

TEST_F(VulkanGeometryColorTest, GeometryWithoutResampleAliasesTheSensorImage) {
  auto document = CreateDefaultPipelineDocument();
  gpu_dag_test::EnsureTestCameraProfile(document);
  const auto input = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(64, 48),
                                                   gpu_dag_test::FullSensor(64, 48));
  const auto plan  = GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
  ASSERT_FALSE(plan.encode_geometry_resample);
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  device.BeginRender();
  ExecuteVulkanDevelop(device, plan, input, document);
  const auto textures = backend.TextureCreateCount();
  ExecuteVulkanGeometryResample(device, plan);
  EXPECT_EQ(backend.TextureCreateCount(), textures);
  const auto* sensor   = device.Workspace().Images().Find(plan.sensor_linear_output);
  const auto* geometry = device.Workspace().Images().Find(plan.geometry_output);
  ASSERT_NE(sensor, nullptr);
  ASSERT_NE(geometry, nullptr);
  EXPECT_EQ(geometry->Texture().ResourceId(), sensor->Texture().ResourceId());
  device.EndRender();
  device.WaitIdle();
  EXPECT_EQ(DownloadImage(device, plan.geometry_output),
            DownloadImage(device, plan.sensor_linear_output));
}

TEST_F(VulkanGeometryColorTest, EveryOrientationMovesEachSourcePixelExactly) {
  constexpr Extent2D source{5, 3};
  using Pixel = std::array<float, 4>;
  std::array<Pixel, 15> pixels{};
  for (std::size_t i = 0; i < pixels.size(); ++i) {
    const float label = static_cast<float>(i + 1);
    pixels[i]         = {label / 16.0F, label / 32.0F, label / 64.0F, 1.0F};
  }
  // The 1-based source pixel at each output pixel, row by row.
  struct Case {
    FrameOrientation         orientation;
    Extent2D                 extent;
    std::array<unsigned, 15> labels;
  };
  constexpr Case cases[] = {
      {FrameOrientation::Identity, {5, 3}, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}},
      {FrameOrientation::Rotate90Clockwise,
       {3, 5},
       {11, 6, 1, 12, 7, 2, 13, 8, 3, 14, 9, 4, 15, 10, 5}},
      {FrameOrientation::Rotate180, {5, 3}, {15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1}},
      {FrameOrientation::Rotate90Counterclockwise,
       {3, 5},
       {5, 10, 15, 4, 9, 14, 3, 8, 13, 2, 7, 12, 1, 6, 11}},
      {FrameOrientation::FlipHorizontal,
       {5, 3},
       {5, 4, 3, 2, 1, 10, 9, 8, 7, 6, 15, 14, 13, 12, 11}},
      {FrameOrientation::FlipVertical, {5, 3}, {11, 12, 13, 14, 15, 6, 7, 8, 9, 10, 1, 2, 3, 4, 5}},
      {FrameOrientation::Transpose, {3, 5}, {1, 6, 11, 2, 7, 12, 3, 8, 13, 4, 9, 14, 5, 10, 15}},
      {FrameOrientation::Transverse, {3, 5}, {15, 10, 5, 14, 9, 4, 13, 8, 3, 12, 7, 2, 11, 6, 1}},
  };
  const auto input =
      RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(source.width, source.height),
                                    gpu_dag_test::FullSensor(source.width, source.height));
  auto document = CreateDefaultPipelineDocument();
  gpu_dag_test::EnsureTestCameraProfile(document);

  VulkanRenderDevice device;
  auto               plan = GraphCompiler::Compile(document, input.CompileSource(), {});
  // Preview samples bilinear and export bicubic: both must hit the source pixel centers.
  for (const auto quality : {RenderQuality::Preview, RenderQuality::Export}) {
    for (const auto& c : cases) {
      SCOPED_TRACE(quality == RenderQuality::Export ? "export" : "preview");
      SCOPED_TRACE(static_cast<int>(c.orientation));
      plan.geometry                 = ResolveRenderGeometry(MakeSourceGeometry(source, source),
                                                            ImageGeometryParams{.orientation = c.orientation}, {},
                                                            ResolutionRequest{.quality = quality}, {});
      plan.encode_geometry_resample = !IsIdentityResample(plan.geometry);
      device.BeginRender();
      ExecuteVulkanDevelop(device, plan, input, document);
      auto* sensor = device.Workspace().Images().Find(plan.sensor_linear_output);
      ASSERT_NE(sensor, nullptr);
      device.Workspace().Device().UploadTexture2D(
          sensor->Texture(), std::as_bytes(std::span(pixels)), device.CommandContext());
      ExecuteVulkanGeometryResample(device, plan);
      device.EndRender();
      device.WaitIdle();

      const auto* output = device.Workspace().Images().Find(plan.geometry_output);
      ASSERT_NE(output, nullptr);
      EXPECT_EQ(output->Texture().Width(), c.extent.width);
      EXPECT_EQ(output->Texture().Height(), c.extent.height);
      const auto actual = DownloadImage(device, plan.geometry_output);
      ASSERT_EQ(actual.size(), pixels.size() * 4);
      for (std::size_t i = 0; i < pixels.size(); ++i) {
        const Pixel value{actual[i * 4], actual[i * 4 + 1], actual[i * 4 + 2], actual[i * 4 + 3]};
        EXPECT_EQ(value, pixels[c.labels[i] - 1]) << "output pixel " << i;
      }
    }
  }
}

TEST_F(VulkanGeometryColorTest, SavedThreeByTwoCropPreservesPreviewAndFramesExport) {
  constexpr auto kSavedPreset = "ratio_1_5_1_native_vistavision";
  for (const bool portrait : {false, true}) {
    SCOPED_TRACE(portrait ? "portrait" : "landscape");
    const Extent2D source_extent = portrait ? Extent2D{64, 72} : Extent2D{72, 64};
    const Extent2D export_extent = portrait ? Extent2D{48, 72} : Extent2D{72, 48};

    auto           saved         = CreateDefaultPipelineDocument().ToJson();
    saved["format_version"]      = kCropRotateDocumentFormatVersion;
    saved["geometry"]            = {
        {"crop_rect", portrait ? nlohmann::json::array({0.0625F, 0.0F, 0.75F, 1.0F})
                               : nlohmann::json::array({0.0F, 0.0625F, 1.0F, 0.75F})},
        {"aspect_preset", kSavedPreset},
        {"aspect_ratio", nlohmann::json::array({1.5F, 1.0F})},
    };
    auto document = PipelineDocument::FromJson(saved);
    gpu_dag_test::EnsureTestCameraProfile(document);
    ASSERT_EQ(document.Geometry().AspectPreset(), kSavedPreset);
    EXPECT_EQ(document.Geometry().AspectRatio(), (CropAspectRatio{1.5F, 1.0F}));

    const int  width  = static_cast<int>(source_extent.width);
    const int  height = static_cast<int>(source_extent.height);
    const auto input  = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(width, height),
                                                      gpu_dag_test::FullSensor(width, height));
    const auto source = MakeGeometrySource(width, height);

    RenderRequest preview_request;
    preview_request.document_geometry = DocumentGeometryUse::GeometryEditingSource;
    const auto preview = GraphCompiler::Compile(document, input.CompileSource(), preview_request);
    ASSERT_EQ(preview.geometry.render_extent, source_extent);
    EXPECT_FALSE(preview.encode_geometry_resample);
    const auto preview_pixels = RenderGeometry(preview, input, document, source);
    ASSERT_EQ(preview_pixels.size(), static_cast<std::size_t>(width) * height * 4);
    ExpectFinite("uncropped geometry preview", preview_pixels);
    ExpectInRange("uncropped geometry preview", preview_pixels, 0.0F, 1.0F);

    RenderRequest export_request;
    export_request.resolution.quality = RenderQuality::Export;
    const auto output = GraphCompiler::Compile(document, input.CompileSource(), export_request);
    ASSERT_EQ(output.geometry.render_extent, export_extent);
    ASSERT_TRUE(output.encode_geometry_resample);
    const auto export_pixels = RenderGeometry(output, input, document, source);
    ASSERT_EQ(export_pixels.size(), 72U * 48U * 4U);
    ExpectFinite("cropped export", export_pixels);
    ExpectInRange("cropped export", export_pixels, 0.0F, 1.0F);

    // Red increases along x and green along y. The crop moves both ends of one axis inward.
    const std::size_t cropped_axis = portrait ? 0 : 1;
    const std::size_t full_axis    = 1 - cropped_axis;
    const auto        preview_last = preview_pixels.size() - 4;
    const auto        export_last  = export_pixels.size() - 4;
    EXPECT_GT(export_pixels[cropped_axis], preview_pixels[cropped_axis]);
    EXPECT_LT(export_pixels[export_last + cropped_axis],
              preview_pixels[preview_last + cropped_axis]);
    EXPECT_NEAR(export_pixels[full_axis], preview_pixels[full_axis], 1.0e-5F);
    EXPECT_NEAR(export_pixels[export_last + full_axis], preview_pixels[preview_last + full_axis],
                1.0e-5F);
  }
}

TEST_F(VulkanGeometryColorTest, CameraColorWithADcpProfileMatchesTheScalarProfile) {
  const auto loaded = LoadCiArw();
  ASSERT_NE(loaded, nullptr) << "CI RAW fixture is missing or has no color metadata: " << kCiArw;
  auto       document = MakeCameraDocument(*loaded);
  // The synthetic DCP of the DCP test: two hue and saturation maps and a look table.
  const auto dcp_path = std::filesystem::temp_directory_path() / "alcedo_vk7_dcp_vulkan.dcp";
  gpu_dag_test::SyntheticDcpProfileFile().Write(dcp_path);
  const auto      dcp = ReadDcpCameraProfile(dcp_path);
  std::error_code removed;
  std::filesystem::remove(dcp_path, removed);
  ASSERT_TRUE(dcp && dcp->tables);
  DevelopCameraProfileFileUpdate update;
  update.profile = dcp;
  document.Develop()->Params().ApplyCameraProfileFileUpdate(std::move(update));
  const auto payload = document.Develop()->Params().Params();
  const auto plan =
      GraphCompiler::Compile(document, loaded->input->CompileSource(), RenderRequest{});

  VulkanRenderDevice device;
  device.BeginRender();
  ExecuteVulkanDevelop(device, plan, *loaded->input, document);
  ExecuteVulkanGeometryResample(device, plan);
  ExecuteVulkanCameraColor(device, plan, document);
  device.EndRender();
  device.WaitIdle();
  gpu_dag_test::ExpectCameraPassMatchesScalarProfile(device, plan, payload, "vulkan");
}

TEST_F(VulkanGeometryColorTest, RawDevelopImageRendersFiniteValues) {
  const auto loaded = LoadCiArw();
  ASSERT_NE(loaded, nullptr) << "CI RAW fixture is missing or has no color metadata: " << kCiArw;
  const auto document = MakeCameraDocument(*loaded);
  const auto plan =
      GraphCompiler::Compile(document, loaded->input->CompileSource(), RenderRequest{});
  ASSERT_TRUE(plan.Contains(GpuPassKind::CameraToAp1));
  const auto vulkan = RenderVulkanRaw(plan, *loaded->input, document);
  EXPECT_EQ(vulkan.width, plan.geometry.render_extent.width);
  EXPECT_EQ(vulkan.height, plan.geometry.render_extent.height);
  ExpectFiniteImage("ARW develop.image", vulkan.develop, vulkan.width, vulkan.height);
}

TEST_F(VulkanGeometryColorTest, RasterDevelopOutputMatchesTheHostEvaluationForEachRasterKind) {
  struct Case {
    const char*    name;
    RasterFileKind kind;
  };
  for (const auto& entry : {Case{"srgb_chunk.png", RasterFileKind::Png},
                            Case{"cicp_rec2020_pq_16bit.png", RasterFileKind::Png},
                            Case{"prophoto_icc_16bit.tif", RasterFileKind::Tiff},
                            Case{"lut_based_rgb_icc.tif", RasterFileKind::Tiff},
                            Case{"lut_icc_with_cicp_rec2020_pq_16bit.tif", RasterFileKind::Tiff},
                            Case{"chromaticities_p3_half.exr", RasterFileKind::OpenExr},
                            Case{"alcedo_export_rec2020_hlg.tif", RasterFileKind::Tiff},
                            Case{"alcedo_export_upstream_rec2020_v4.tif", RasterFileKind::Tiff}}) {
    SCOPED_TRACE(entry.name);
    const auto c    = raster_render_test::LoadCase(entry.name, entry.kind);
    const auto plan = GraphCompiler::Compile(c.document, c.input.CompileSource(), RenderRequest{});
    ASSERT_TRUE(plan.Contains(GpuPassKind::DisplayToAp1));
    ASSERT_FALSE(plan.Contains(GpuPassKind::CameraToAp1));
    const auto vulkan = RenderVulkanRaster(plan, c.input, c.document);
    raster_render_test::ExpectAcesccNear(
        AsRgba(vulkan.develop),
        raster_render_test::HostReferenceDevelopOutput(c.input, c.description), entry.name);
  }
}

TEST_F(VulkanGeometryColorTest, Aces2InverseMatchesOcioCpuProcessor) {
  for (const auto& c : aces2_ocio_reference::Aces2Cases()) {
    SCOPED_TRACE(c.name_);
    const auto runtime = ResolveAces2ReferenceRuntime(c.primaries_, c.peak_nits_);
    const auto grid    = aces2_ocio_reference::DisplayGrid(c.peak_nits_);
    aces2_ocio_reference::ExpectMatchesOcio(
        c, grid, RunDisplayToAp1(runtime->packed_, grid, DisplayToAp1Output::LinearAp0));
  }
}

TEST_F(VulkanGeometryColorTest, AcesccOutputMatchesHostEvaluationForBothBranches) {
  const auto display =
      ResolveAces2ReferenceRuntime(color::GamutPrimariesXy(color::ColorGamutId::P3D65), 100.0F);
  const auto scene = PackSceneLinearToAp1(color::GamutPrimariesXy(color::ColorGamutId::Ap0));
  std::vector<float> rgb;
  for (int i = 0; i < 64; ++i) {
    rgb.push_back(static_cast<float>(i % 4) / 3.0F);
    rgb.push_back(static_cast<float>((i / 4) % 4) / 3.0F);
    rgb.push_back(static_cast<float>(i / 16) / 3.0F);
  }
  for (const std::span<const float> packed :
       {std::span<const float>(display->packed_), std::span<const float>(scene)}) {
    const auto gpu = RunDisplayToAp1(packed, rgb, DisplayToAp1Output::AcesccAp1);
    // 2e-4 in ACEScc is 0.25 percent in linear light.
    for (std::size_t p = 0; p < rgb.size() / 3; ++p) {
      const auto host =
          D2aSourceToAcesccAp1(A2rMake3(rgb[p * 3], rgb[p * 3 + 1], rgb[p * 3 + 2]), packed.data());
      EXPECT_NEAR(gpu[p * 3], host.x, 2e-4F) << "pixel " << p;
      EXPECT_NEAR(gpu[p * 3 + 1], host.y, 2e-4F) << "pixel " << p;
      EXPECT_NEAR(gpu[p * 3 + 2], host.z, 2e-4F) << "pixel " << p;
    }
  }
}

TEST_F(VulkanGeometryColorTest, PassesRecordIntoTheOpenRecordingWithoutASubmission) {
  auto document = CreateDefaultPipelineDocument();
  gpu_dag_test::EnsureTestCameraProfile(document);
  const auto    input = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(64, 48),
                                                      gpu_dag_test::FullSensor(64, 48));
  RenderRequest request;
  request.resolution.render_scale = 0.5F;
  const auto plan = GraphCompiler::Compile(document, input.CompileSource(), request);
  ASSERT_TRUE(plan.encode_geometry_resample);
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  backend.ResetCounters();
  device.BeginRender();
  PassEncoder<VulkanBackend, GpuPassKind::UploadRgb>::Encode(device, plan, input, document);
  PassEncoder<VulkanBackend, GpuPassKind::GeometryResample>::Encode(device, plan, input, document);
  PassEncoder<VulkanBackend, GpuPassKind::CameraToAp1>::Encode(device, plan, input, document);
  EXPECT_EQ(backend.SubmitCount(), 0U);
  EXPECT_EQ(backend.WaitCount(), 0U);
  EXPECT_TRUE(device.CommandContext().IsRecording());
  device.EndRender();
  device.WaitIdle();
  EXPECT_EQ(backend.SubmitCount(), 1U);
  const auto pixels = DownloadImage(device, plan.develop_output);
  ASSERT_EQ(pixels.size(), static_cast<std::size_t>(plan.geometry.render_extent.width) *
                               plan.geometry.render_extent.height * 4U);
  EXPECT_TRUE(std::all_of(pixels.begin(), pixels.end(), [](float v) { return std::isfinite(v); }));
}

TEST_F(VulkanGeometryColorTest, InvalidRequestsFailBeforeACommand) {
  auto document = CreateDefaultPipelineDocument();
  gpu_dag_test::EnsureTestCameraProfile(document);
  const auto input  = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(64, 48),
                                                    gpu_dag_test::FullSensor(64, 48));
  const auto plan   = GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
  const auto raster = raster_render_test::LoadCase("srgb_chunk.png", RasterFileKind::Png);
  const auto raster_plan =
      GraphCompiler::Compile(raster.document, raster.input.CompileSource(), RenderRequest{});

  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  backend.ResetCounters();
  // Outside BeginRender.
  EXPECT_THROW(ExecuteVulkanGeometryResample(device, plan), std::runtime_error);
  EXPECT_THROW(ExecuteVulkanCameraColor(device, plan, document), std::runtime_error);
  EXPECT_THROW(ExecuteVulkanDisplayToAp1(device, raster_plan, raster.input, raster.document),
               std::runtime_error);

  device.BeginRender();
  // No develop.sensor_linear, no geometry.scene_source.
  EXPECT_THROW(ExecuteVulkanGeometryResample(device, plan), std::runtime_error);
  EXPECT_THROW(ExecuteVulkanCameraColor(device, plan, document), std::runtime_error);
  EXPECT_THROW(ExecuteVulkanDisplayToAp1(device, raster_plan, raster.input, raster.document),
               std::runtime_error);
  // A document without a raster input, and one without a Develop node.
  EXPECT_THROW(ExecuteVulkanDisplayToAp1(device, raster_plan, raster.input, document),
               std::runtime_error);
  EXPECT_THROW(ExecuteVulkanCameraColor(device, plan, PipelineDocument{}), std::runtime_error);
  // A raster plane that is not tightly packed.
  auto padded                = raster.input;
  padded.pixels.stride_bytes = padded.pixels.stride_bytes + 4;
  EXPECT_THROW(ExecuteVulkanDevelop(device, raster_plan, padded, raster.document),
               std::runtime_error);
  EXPECT_FALSE(device.CommandContext().IsRecording());
  EXPECT_EQ(backend.BufferCreateCount(), 0U);
  EXPECT_EQ(backend.TextureCreateCount(), 0U);
  device.CancelRender();
}

}  // namespace
}  // namespace alcedo
