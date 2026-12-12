//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_VULKAN

#include <cstdint>

#include "edit/graph/graph_ids.hpp"
#include "edit/runtime/adjustment_runtime.hpp"
#include "edit/runtime/frame_scene_binding.hpp"
#include "edit/runtime/neighbor_executor.hpp"
#include "edit/runtime/texture_pool.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"

namespace alcedo {

/**
 * @brief Checks that @p params is a behavior of the separable neighborhood kernels: Halation.
 * Sharpen (VulkanNeighborOps::ExecuteSharpen, #1492), Clarity (VulkanNeighborOps::ExecuteClarity,
 * #1493), and Film Grain (the DRT finish, phase VK14) have kernels of their own.
 * @throws std::invalid_argument "<caller>: ..." for Sharpen, Clarity, Film Grain, or another
 *         behavior.
 */
void RequireVulkanNeighborhoodKernelBehavior(const GradeNeighborParams& params, const char* caller);

/**
 * @brief The node value that holds the packed @ref GradeNeighborParams of @p work: one buffer for
 * each owner and command index, so a stable render creates no buffer.
 */
[[nodiscard]] auto VulkanNeighborParamsValueId(const NeighborWork& work) -> GraphValueId;

/**
 * @brief The Vulkan operations of the shared `NeighborExecutor` (phase VK9): the form of the
 * neighborhood operations of `OpenClGradeOps` and `OpenClDrtOps`.
 *
 * `VulkanGradeOps` has them for a Grade neighborhood stage; the DRT finish (phase VK12) has them
 * for Clarity, Sharpen, and Halation.
 *
 * - `AcquireHorizontalScratch`: an RGBA32F image of the texture pool of the workspace.
 * - `DispatchHorizontal`: uploads `work.params` into the node value of
 *   @ref VulkanNeighborParamsValueId, then records `primary_grade_neighbor_blur_h_scene_rgba32f`
 *   from @p src into the scratch image.
 * - `DispatchVerticalApply`: records `primary_grade_neighbor_apply_v_scene_rgba32f`: the vertical
 *   blur of the scratch image, the adjustment on @p src, and, when @p mix is not 1 or @p mask_id is
 *   set, the mix with @p original times the R8 mask. @p dst is a scene-work member or an RGBA32F
 *   image (the display output of the DRT finish); it may be @p src.
 *
 * Each dispatch records into the open recording and submits nothing.
 *
 * @throws std::invalid_argument For Film Grain, a vertical radius above
 *         `primary_grade_neighbor_kernels::kMaxRadius`, or more Gaussian taps than the radius
 *         gives, before a command.
 * @throws std::runtime_error For scene images of different sizes, a scratch image that is not
 *         RGBA32F of the size, a missing or wrong mask, and a vertical dispatch without the
 *         horizontal one; the caller cancels the render.
 */
struct VulkanNeighborOps {
  using Device            = VulkanRenderDevice;
  using Backend           = VulkanBackend;
  using HorizontalScratch = ResourceLease<VulkanBackend>;
  using LutBinding        = VulkanLutBinding;

  static auto AcquireHorizontalScratch(VulkanRenderDevice& device, std::uint32_t width,
                                       std::uint32_t height) -> HorizontalScratch;

  static void DispatchHorizontal(VulkanRenderDevice& device, const FrameSceneBinding& src,
                                 HorizontalScratch& scratch, const NeighborWork& work,
                                 std::uint32_t width, std::uint32_t height);

  static void DispatchVerticalApply(VulkanRenderDevice& device, const FrameSceneBinding& src,
                                    HorizontalScratch& scratch, const FrameSceneBinding& dst,
                                    const FrameSceneBinding& original, const LutBinding& lut,
                                    const NeighborWork& work, float mix,
                                    const GraphValueId* mask_id, std::uint32_t width,
                                    std::uint32_t height);

  /**
   * @brief Records Sharpen (#1492): `sharpen_blur_h` from @p src into a transient buffer of
   *        `sharpen_kernels::kRowBytes` for each pixel, then `sharpen_apply` into @p dst, with the
   *        mix with @p original times the R8 mask when @p mix is not 1 or @p mask_id is set.
   *
   * The apply kernel reads only its own pixel of @p src, so @p dst may be @p src. The parameter
   * record is the node value of @ref VulkanNeighborParamsValueId. Records into the open recording
   * and submits nothing.
   *
   * @throws std::invalid_argument For a behavior other than Sharpen, a support above
   *         kSharpenMaxSupport, or a sigma that is not positive and finite, before a command.
   * @throws std::runtime_error For scene images of different sizes, a missing or wrong mask, and
   *         a failed transient allocation.
   */
  static void ExecuteSharpen(VulkanRenderDevice& device, const FrameSceneBinding& src,
                             const FrameSceneBinding& dst, const FrameSceneBinding& original,
                             const NeighborWork& work, float mix, const GraphValueId* mask_id,
                             std::uint32_t width, std::uint32_t height);

  /**
   * @brief Records Clarity (#1493), the fast local Laplacian filter of ClarityPyramidPlan, into
   *        @p dst, with the mix with @p original times the R8 mask when @p mix is not 1 or
   *        @p mask_id is set.
   *
   * `clarity_signal` writes the detail signal of @p src into a plane, `local_tone_pyr_down` builds
   * its Gaussian pyramid, and `clarity_range` finds the range of its band level. Each pass of
   * four reference values (RGBA32F planes) runs `clarity_remap_down`, which remaps the signal
   * once and filters it to level 2 in shared memory, `clarity_down` up to level band + 2, and
   * `clarity_accumulate`, which adds the Laplacians to both band levels. A pass whose reference
   * values no texel of the band reads does nothing, which leaves the result the same.
   * `local_tone_collapse` and `clarity_expand` bring the correction to level 1, and
   * `clarity_apply` reads only its own pixel of @p src, so @p dst may be @p src.
   *
   * The planes come from the transient arena: about 8 bytes for each pixel (12 when the band is
   * level 1, 16 at level 0). They are free when the call returns: a SessionPacked arena rewinds,
   * and an ExactRelease arena waits for the recorded work and frees their slabs. Records into the
   * open recording.
   *
   * @throws std::invalid_argument For a behavior other than Clarity or a scale that is not
   *         positive and finite, before a command.
   * @throws std::runtime_error For scene images of different sizes, a missing or wrong mask, and
   *         a failed transient allocation.
   */
  static void ExecuteClarity(VulkanRenderDevice& device, const FrameSceneBinding& src,
                             const FrameSceneBinding& dst, const FrameSceneBinding& original,
                             const NeighborWork& work, float mix, const GraphValueId* mask_id,
                             std::uint32_t width, std::uint32_t height);
};

}  // namespace alcedo

#endif  // HAVE_VULKAN
