//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_VULKAN

#include "edit/geometry/resolved_render_geometry.hpp"
#include "edit/runtime/execution_plan.hpp"
#include "edit/runtime/frame_scene_binding.hpp"
#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"

namespace alcedo {

/// Bind both current published results for the fixed-size analysis, or report a cache miss.
[[nodiscard]] auto BindVulkanDehazeAnalysis(VulkanRenderDevice& device, const ExecutionPlan& plan)
    -> bool;

/// Decode the canonical scene and record both analysis results on the open render.
/// The executor publishes them only when the complete output succeeds.
void               RecordVulkanDehazeAnalysis(VulkanRenderDevice& device, const ExecutionPlan& plan,
                                              const FrameSceneBinding& acescc);

/// Decode the request's scene and reconstruct it using the bound whole-image analysis.
/// The returned work binding contains linear AP1 at the request extent.
[[nodiscard]] auto ApplyVulkanDehazeAnalysis(VulkanRenderDevice& device, const ExecutionPlan& plan,
                                             const FrameSceneBinding& acescc) -> FrameSceneBinding;

/**
 * @brief Estimate and apply Dehaze to one linear AP1 analysis frame.
 *
 * Zero strength returns the input binding without recording commands or allocating resources.
 * Otherwise the pass writes the free scene-work member. The input, optional R8 coverage, and
 * scene-work extent must match @p geometry.render_extent. The analysis long edge is at most
 * 2048 pixels. Omit @p coverage for an image with no geometry padding. Alpha and coverage
 * exclude invalid pixels from the estimator and reconstruction.
 *
 * @param device Device with an open render and scene-work storage for an active adjustment.
 * @param scene Input scene binding with linear AP1 RGB and alpha.
 * @param geometry Reference geometry used to calculate the filter radius.
 * @param strength Finite amount in [-100, 100]. Positive removes haze. Negative adds haze.
 * @param coverage Optional image borrowed for the current render.
 * @return The frame-local input binding at zero, or the frame-local adjusted binding.
 * @throws std::invalid_argument If the amount or active input geometry is invalid.
 * @throws std::runtime_error If the render or scene storage is missing, or a Vulkan error occurs.
 *
 * Call on the render executor. The pass does not submit, wait, or publish. The caller cancels
 * the render if a command fails. The texture pool owns intermediate storage.
 */
[[nodiscard]] auto ExecuteVulkanDehaze(VulkanRenderDevice& device, const FrameSceneBinding& scene,
                                       const ResolvedRenderGeometry& geometry, float strength,
                                       const VulkanBackend::Texture2D* coverage = nullptr)
    -> FrameSceneBinding;

}  // namespace alcedo

#endif  // HAVE_VULKAN
