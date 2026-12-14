//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#ifdef HAVE_VULKAN

#include "edit/runtime/vulkan/vulkan_dehaze_pass.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <stdexcept>

#include "edit/runtime/dehaze_analysis_plan.hpp"
#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/texture_pool.hpp"
#include "edit/runtime/vulkan/vulkan_command_context.hpp"
#include "edit/runtime/vulkan/vulkan_diffusion_filter_pass.hpp"
#include "edit/runtime/vulkan/vulkan_kernel_dispatch.hpp"
#include "edit/runtime/vulkan/vulkan_scene_view.hpp"
#include "vulkan/vulkan_dehaze_kernels.hpp"

namespace alcedo {
namespace {

namespace kernels = vulkan::dehaze_kernels;
using kernels::Kernel;
using Texture = VulkanBackend::Texture2D;
static_assert(kDehazeAnalysisLongEdge <= kernels::kMaxAnalysisEdge);

/// Filter radius in analysis pixels. The two radii account for the reference pixel spacing.
auto RadiusInAnalysisPixels(float reference_radius, float pixel_span) -> std::uint32_t {
  if (!std::isfinite(pixel_span) || pixel_span <= 0.0F) {
    throw std::invalid_argument("Vulkan Dehaze: invalid render-to-reference scale");
  }
  return static_cast<std::uint32_t>(
      std::clamp(std::ceil(reference_radius / pixel_span), 1.0F, 16.0F));
}

/// Pack the affine and dimensions shared by the analysis and reconstruction kernels.
auto SamplingGrid(const Matrix3x3& transform, Extent2D extent) -> kernels::SamplingGrid {
  kernels::SamplingGrid grid{};
  std::copy_n(&transform.m[0], 6, grid.transform);
  grid.width  = extent.width;
  grid.height = extent.height;
  return grid;
}

/// Check the active frame and map a 0.4% reference radius to the analysis image axes.
auto AnalysisConstants(const VulkanSceneView& source, const ResolvedRenderGeometry& geometry,
                       const Texture* coverage) -> kernels::SceneConstants {
  if (geometry.full_reference_extent.Empty() ||
      geometry.render_extent != Extent2D{source.width, source.height} || source.width == 0 ||
      source.height == 0 || (std::max)(source.width, source.height) > kernels::kMaxAnalysisEdge) {
    throw std::invalid_argument("Vulkan Dehaze: invalid analysis extent");
  }
  if (coverage != nullptr &&
      (coverage->Empty() || coverage->Format() != TextureFormat::R8 ||
       coverage->Width() != source.width || coverage->Height() != source.height)) {
    throw std::invalid_argument("Vulkan Dehaze: coverage must be R8 at the analysis extent");
  }

  const auto reference_edge =
      (std::max)(geometry.full_reference_extent.width, geometry.full_reference_extent.height);
  const float reference_radius = 0.004F * static_cast<float>(reference_edge);
  const auto& transform        = geometry.render_to_reference.m;
  return {source.buffer,
          source.width,
          source.height,
          RadiusInAnalysisPixels(reference_radius, std::hypot(transform[0], transform[3])),
          RadiusInAnalysisPixels(reference_radius, std::hypot(transform[1], transform[4])),
          coverage != nullptr ? 1U : 0U,
          0U,
          SamplingGrid(geometry.render_to_decoded, geometry.decoded_extent)};
}

/// Record one kernel on the device's frame command context.
template <class Constants>
void Dispatch(VulkanRenderDevice& device, Kernel kernel,
              std::initializer_list<VulkanImageBinding> images, const Constants& constants,
              VulkanWorkgroupCount groups) {
  static const auto descriptors = kernels::AllDescriptors();
  RecordKernelDispatch(device.Workspace().Device(), device.CommandContext(),
                       descriptors[static_cast<std::size_t>(kernel)],
                       std::span<const VulkanImageBinding>(images.begin(), images.size()),
                       PushConstantBytes(constants), groups);
}

/// Compute square patch minima in two passes. Normalized minima respect luminance edges.
void BuildPatchMinima(VulkanRenderDevice& device, const kernels::SceneConstants& constants,
                      VulkanWorkgroupCount groups, const Texture& scene, const Texture& coverage,
                      const Texture& atmosphere, const Texture& rows, const Texture& minima) {
  Dispatch(device, Kernel::MinimumX,
           {{kernels::kScene, &scene},
            {kernels::kCoverage, &coverage},
            {kernels::kScalarOutput, &rows},
            {kernels::kAtmosphere, &atmosphere}},
           constants, groups);
  Dispatch(device, Kernel::MinimumY,
           {{kernels::kScene, &scene},
            {kernels::kCoverage, &coverage},
            {kernels::kScalarInput, &rows},
            {kernels::kScalarOutput, &minima},
            {kernels::kAtmosphere, &atmosphere}},
           constants, groups);
}

/// Reduce dark-channel and luminance histograms to a single threshold texel.
void FindAtmosphericThresholds(VulkanRenderDevice& device, const kernels::SceneConstants& constants,
                               VulkanWorkgroupCount tiles, const Texture& scene,
                               const Texture& coverage, const Texture& minima,
                               const Texture& thresholds) {
  auto&      pool = device.Workspace().Textures();
  const auto histograms =
      pool.Acquire({tiles.x * kernels::kPackedBins, tiles.y, TextureFormat::Rgba32f});
  const auto rows = pool.Acquire({kernels::kPackedBins, tiles.y, TextureFormat::Rgba32f});

  Dispatch(device, Kernel::TileHistograms,
           {{kernels::kScene, &scene},
            {kernels::kCoverage, &coverage},
            {kernels::kScalarInput, &minima},
            {kernels::kReductionOutput, &histograms.Texture()}},
           constants, tiles);
  Dispatch(device, Kernel::HistogramRows,
           {{kernels::kReductionInput, &histograms.Texture()},
            {kernels::kReductionOutput, &rows.Texture()}},
           kernels::ReductionConstants{tiles.x, tiles.y}, {1, tiles.y, 1});
  Dispatch(device, Kernel::HistogramThresholds,
           {{kernels::kReductionInput, &rows.Texture()}, {kernels::kReductionOutput, &thresholds}},
           kernels::ReductionConstants{tiles.x, tiles.y}, {1, 1, 1});
}

/// Compute atmospheric RGB and the neutral haze luminance in one output texel.
void EstimateAtmosphere(VulkanRenderDevice& device, const kernels::SceneConstants& constants,
                        VulkanWorkgroupCount tiles, const Texture& scene, const Texture& coverage,
                        const Texture& minima, const Texture& atmosphere) {
  auto&      pool       = device.Workspace().Textures();
  const auto thresholds = pool.Acquire({1, 1, TextureFormat::Rgba32f});
  FindAtmosphericThresholds(device, constants, tiles, scene, coverage, minima,
                            thresholds.Texture());

  const auto candidates = pool.Acquire({tiles.x, tiles.y, TextureFormat::Rgba32f});
  const auto rows       = pool.Acquire({tiles.y, 1, TextureFormat::Rgba32f});
  Dispatch(device, Kernel::AirlightTiles,
           {{kernels::kScene, &scene},
            {kernels::kCoverage, &coverage},
            {kernels::kScalarInput, &minima},
            {kernels::kReductionOutput, &candidates.Texture()},
            {kernels::kAtmosphere, &thresholds.Texture()}},
           constants, tiles);
  Dispatch(device, Kernel::ReduceAirlight,
           {{kernels::kReductionInput, &candidates.Texture()},
            {kernels::kReductionOutput, &rows.Texture()},
            {kernels::kAtmosphere, &thresholds.Texture()}},
           kernels::ReductionConstants{tiles.x, tiles.y}, {1, tiles.y, 1});
  Dispatch(device, Kernel::ReduceAirlight,
           {{kernels::kReductionInput, &rows.Texture()},
            {kernels::kReductionOutput, &atmosphere},
            {kernels::kAtmosphere, &thresholds.Texture()}},
           kernels::ReductionConstants{tiles.y, 1, 1}, {1, 1, 1});
}

/// Estimate transmission with atmosphere-normalized minima and a luminance-guided filter.
void BuildTransmission(VulkanRenderDevice& device, kernels::SceneConstants constants,
                       VulkanWorkgroupCount groups, const Texture& scene, const Texture& coverage,
                       const Texture& atmosphere, const Texture& transmission) {
  auto&      workspace = device.Workspace();
  auto&      pool      = workspace.Textures();
  const auto rows      = pool.Acquire({constants.width, constants.height, TextureFormat::R32f});
  const auto minima    = pool.Acquire({constants.width, constants.height, TextureFormat::R32f});

  BuildPatchMinima(device, constants, groups, scene, coverage,
                   workspace.Device().DummyStorageImage(TextureFormat::Rgba32f), rows.Texture(),
                   minima.Texture());
  EstimateAtmosphere(device, constants, groups, scene, coverage, minima.Texture(), atmosphere);

  constants.normalize = 1;
  BuildPatchMinima(device, constants, groups, scene, coverage, atmosphere, rows.Texture(),
                   minima.Texture());
  constants.radius_x = std::clamp((constants.radius_x + 1U) / 2U, 1U, 4U);
  constants.radius_y = std::clamp((constants.radius_y + 1U) / 2U, 1U, 4U);
  Dispatch(device, Kernel::RefineTransmission,
           {{kernels::kScene, &scene},
            {kernels::kCoverage, &coverage},
            {kernels::kScalarInput, &minima.Texture()},
            {kernels::kReductionOutput, &transmission},
            {kernels::kAtmosphere, &atmosphere}},
           constants, groups);
}

/// Borrow the R8 coverage or a dummy descriptor when only alpha and geometry are used.
auto CoverageImage(VulkanRenderDevice& device, const Texture* coverage) -> const Texture& {
  return coverage != nullptr ? *coverage
                             : device.Workspace().Device().DummyStorageImage(TextureFormat::R8);
}

/// Record the analysis kernels from a linear scene into caller-owned output textures.
void EstimateDehaze(VulkanRenderDevice& device, const VulkanSceneView& source,
                    const kernels::SceneConstants& constants, const Texture* coverage,
                    const Texture& transmission, const Texture& atmosphere) {
  auto&      backend = device.Workspace().Device();
  const auto groups =
      WorkgroupsCovering(source.width, source.height, kernels::kGroupSize, kernels::kGroupSize);
  BuildTransmission(device, constants, groups, *VulkanSceneImageBinding(backend, source),
                    CoverageImage(device, coverage), atmosphere, transmission);
}

/// Apply the analysis to an output-sized linear scene on the open recording.
auto ApplyDehaze(VulkanRenderDevice& device, const FrameSceneBinding& scene,
                 const ResolvedRenderGeometry& geometry, const Matrix3x3& render_to_analysis,
                 float strength, const Texture* coverage, const Texture& transmission,
                 const Texture& atmosphere) -> FrameSceneBinding {
  const auto source      = VulkanBindScene(device, scene);
  const auto destination = FrameSceneBinding::WorkImage(DestinationWorkMember(scene));
  const auto output      = VulkanBindScene(device, destination);
  if (output.width != source.width || output.height != source.height ||
      geometry.render_extent != Extent2D{source.width, source.height}) {
    throw std::invalid_argument("Vulkan Dehaze: scene-work extent does not match the input");
  }

  auto&      backend = device.Workspace().Device();
  const auto groups =
      WorkgroupsCovering(source.width, source.height, kernels::kGroupSize, kernels::kGroupSize);
  Dispatch(device, Kernel::Apply,
           {{kernels::kScene, VulkanSceneImageBinding(backend, source)},
            {kernels::kCoverage, &CoverageImage(device, coverage)},
            {kernels::kReductionInput, &transmission},
            {kernels::kAtmosphere, &atmosphere}},
           kernels::ApplyConstants{
               source.buffer, output.buffer, source.width, source.height,
               coverage != nullptr ? 1U : 0U, strength / 100.0F,
               SamplingGrid(render_to_analysis, {transmission.Width(), transmission.Height()}),
               SamplingGrid(geometry.render_to_decoded, geometry.decoded_extent)},
           groups);
  return destination;
}

/// Analysis reads require a write from this recording or a bound published result.
auto RequireAnalysisTexture(VulkanRenderDevice& device, const GraphValueId& id) -> const Texture& {
  const auto* result = device.Workspace().Images().Find(id);
  if (result == nullptr || result->Empty()) {
    throw std::runtime_error("Vulkan Dehaze: missing whole-image analysis");
  }
  return result->Texture();
}

}  // namespace

auto BindVulkanDehazeAnalysis(VulkanRenderDevice& device, const ExecutionPlan& plan) -> bool {
  auto&       workspace = device.Workspace();
  const auto  extent    = plan.dehaze.value().analysis_geometry.render_extent;
  const auto& validity  = workspace.ResultInvalidation();
  const auto  completed = workspace.Device().CompletedSubmission();
  const auto  bind      = [&](const GraphValueId& id, ImageExtent size) {
    const auto representation = validity.MakeImageRepresentation(id, size, TextureFormat::Rgba32f);
    return workspace.Images().BindValidResult(id, validity.RequiredRevision(id), representation,
                                              completed) != nullptr;
  };
  const bool transmission =
      bind(DehazeTransmissionId(plan.drt.node_id), {extent.width, extent.height});
  const bool atmosphere = bind(DehazeAtmosphereId(plan.drt.node_id), {1, 1});
  return transmission && atmosphere;
}

void RecordVulkanDehazeAnalysis(VulkanRenderDevice& device, const ExecutionPlan& plan,
                                const FrameSceneBinding& acescc) {
  auto&       commands      = device.CommandContext();
  auto&       workspace     = device.Workspace();
  const bool  timed         = commands.BeginPreviewPass(workspace.Device());
  const auto& geometry      = plan.dehaze.value().analysis_geometry;
  const auto  scene         = DecodeVulkanSceneToLinear(device, acescc);
  const auto  source        = VulkanBindScene(device, scene);
  const auto  constants     = AnalysisConstants(source, geometry, nullptr);
  const auto  map_id        = DehazeTransmissionId(plan.drt.node_id);
  const auto  atmosphere_id = DehazeAtmosphereId(plan.drt.node_id);
  const auto& transmission =
      workspace.AcquireImageForWrite(map_id, {source.width, source.height, TextureFormat::Rgba32f})
          .Texture();
  const auto& atmosphere =
      workspace.AcquireImageForWrite(atmosphere_id, {1, 1, TextureFormat::Rgba32f}).Texture();
  EstimateDehaze(device, source, constants, nullptr, transmission, atmosphere);
  if (timed) {
    commands.EndPreviewPass();
  }

  const auto& validity = workspace.ResultInvalidation();
  const auto  record   = [&](const GraphValueId& id, ImageExtent size) {
    const auto representation = validity.MakeImageRepresentation(id, size, TextureFormat::Rgba32f);
    workspace.Images().RecordUnpublished(id, validity.RequiredRevision(id), representation,
                                         device.CommandContext().SubmissionId());
  };
  record(map_id, {source.width, source.height});
  record(atmosphere_id, {1, 1});
}

auto ApplyVulkanDehazeAnalysis(VulkanRenderDevice& device, const ExecutionPlan& plan,
                               const FrameSceneBinding& acescc) -> FrameSceneBinding {
  const auto& settings   = plan.dehaze.value();
  const auto& map        = RequireAnalysisTexture(device, DehazeTransmissionId(plan.drt.node_id));
  const auto& atmosphere = RequireAnalysisTexture(device, DehazeAtmosphereId(plan.drt.node_id));
  auto&       commands   = device.CommandContext();
  const bool  timed      = commands.BeginPreviewPass(device.Workspace().Device());
  const auto  linear     = DecodeVulkanSceneToLinear(device, acescc);
  const auto  output     = ApplyDehaze(
      device, linear, plan.geometry,
      settings.analysis_geometry.reference_to_render * plan.geometry.render_to_reference,
      settings.strength, nullptr, map, atmosphere);
  if (timed) {
    commands.EndPreviewPass();
  }
  return output;
}

auto ExecuteVulkanDehaze(VulkanRenderDevice& device, const FrameSceneBinding& scene,
                         const ResolvedRenderGeometry& geometry, float strength,
                         const VulkanBackend::Texture2D* coverage) -> FrameSceneBinding {
  if (!std::isfinite(strength) || strength < -100.0F || strength > 100.0F) {
    throw std::invalid_argument("Vulkan Dehaze: strength must be finite and in [-100, 100]");
  }
  if (strength == 0.0F) {
    return scene;
  }
  auto& workspace = device.Workspace();
  if (!workspace.IsRendering()) {
    throw std::runtime_error("Vulkan Dehaze: BeginRender has not been called");
  }
  const auto source     = VulkanBindScene(device, scene);
  const auto constants  = AnalysisConstants(source, geometry, coverage);
  const auto atmosphere = workspace.Textures().Acquire({1, 1, TextureFormat::Rgba32f});
  const auto transmission =
      workspace.Textures().Acquire({source.width, source.height, TextureFormat::Rgba32f});
  EstimateDehaze(device, source, constants, coverage, transmission.Texture(), atmosphere.Texture());
  return ApplyDehaze(device, scene, geometry, Matrix3x3::Identity(), strength, coverage,
                     transmission.Texture(), atmosphere.Texture());
}

}  // namespace alcedo

#endif  // HAVE_VULKAN
