//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

#include <cstddef>
#include <cstdint>
#include <span>

#include "edit/geometry/resolved_render_geometry.hpp"
#include "edit/graph/graph_ids.hpp"
#include "edit/runtime/drt_post_film_grain.hpp"
#include "edit/runtime/film_grain_plan.hpp"
#include "edit/runtime/vulkan/vulkan_kernel_dispatch.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"
#include "edit/runtime/vulkan/vulkan_scene_view.hpp"

namespace alcedo {

/// Shared memory of one workgroup of a Vulkan grain kernel: the tile of film_grain_tile.h (28672
/// bytes) and the copied parameter words (1004 bytes). A device with less fails before a command.
inline constexpr std::size_t kVulkanFilmGrainSharedBytes = 28672 + 1004;

/**
 * @brief Record the DRT/Post Film Grain of ACES 2.0 and OpenDRT (phase VK14): @p src to @p dst,
 *        both display images of @p width x @p height (an RGBA32F storage image or a scene-work
 *        buffer): the Vulkan form of `RecordOpenClFilmGrainPost`.
 *
 * One dispatch of `film_grain_post_rgba32f`: each 16 x 16 workgroup makes the noise of the
 * reference pixels of its tile with a halo of the largest blur radius in shared memory, then the
 * horizontal blur, the vertical blur, the mix, and the apply step of film_grain_post.h. The fixed
 * values (`FilmGrainFieldParams`, `FilmGrainPostParams`) are uploaded into one value buffer of the
 * workspace (`runtime.film_grain_post`) in the open recording. Records into the open recording;
 * does not submit or wait. A disabled plan (strength 0) is a caller error: the DRT/Post schedule
 * does not run it.
 *
 * @throws std::invalid_argument for a disabled plan, a plan that is not a Post plan, a size that
 *         is not the render size, the same storage as source and destination, or a blur radius
 *         above 24; std::runtime_error for a device with less shared memory than
 *         @ref kVulkanFilmGrainSharedBytes, a render that has not begun, or an upload failure.
 */
void RecordVulkanFilmGrainPost(VulkanRenderDevice& device, const FilmGrainPlan& plan,
                               const ResolvedRenderGeometry& geometry,
                               FilmGrainDisplayEncoding encoding, const VulkanSceneView& src,
                               const VulkanSceneView& dst, std::uint32_t width,
                               std::uint32_t height);

/**
 * @brief The fixed values of the grain in the negative of one render, uploaded, and the workgroup
 *        count of a kernel with the steps of film_grain.slangh (16 x 32 pixels per workgroup).
 */
struct VulkanFilmGrainNegative {
  VkDeviceAddress      data = 0;  ///< FilmGrainFieldParams, then FilmGrainNegativeParams
  VulkanWorkgroupCount groups;
};

/**
 * @brief Upload the field and the apply values of the grain in the negative of @p plan for a
 *        render of @p width x @p height into the value buffer `runtime.film_grain_negative` of
 *        @p owner, in the open recording: the Vulkan form of `UploadOpenClFilmGrainNegative`.
 *
 * @param reversal_dye_max The `dye_max` of a colour reversal film, or an empty span for a
 *        negative (`MakeFilmGrainNegativeParams`).
 * @throws std::invalid_argument that starts with @p caller for a disabled plan, a plan that is not
 *         a Negative plan, an empty render, a blur radius outside 0 to 24, or dye_max values that
 *         do not match the film; std::runtime_error for a device with less shared memory than
 *         @ref kVulkanFilmGrainSharedBytes or an upload failure.
 */
[[nodiscard]] auto UploadVulkanFilmGrainNegative(
    VulkanRenderDevice& device, const FilmGrainPlan& plan, const ResolvedRenderGeometry& geometry,
    std::span<const double> reversal_dye_max, const NodeId& owner, std::uint32_t width,
    std::uint32_t height, const char* caller) -> VulkanFilmGrainNegative;

/**
 * @brief Record the grain in the negative of the film print alone: add the grain of @p plan to
 *        the dye amounts of @p width x @p height pixels at @p amounts, in place (the Vulkan form of
 *        `RecordOpenClFilmGrainNegative`, for the backend tests of each stock).
 *
 * @p amounts holds three packed floats per pixel, row by row (a device address). Records into the
 * open recording; does not submit or wait.
 *
 * @throws std::invalid_argument as @ref UploadVulkanFilmGrainNegative, and for a null address;
 *         std::runtime_error as @ref UploadVulkanFilmGrainNegative.
 */
void RecordVulkanFilmGrainNegative(VulkanRenderDevice& device, const FilmGrainPlan& plan,
                                   const ResolvedRenderGeometry& geometry,
                                   std::span<const double>       reversal_dye_max,
                                   VkDeviceAddress amounts, std::uint32_t width,
                                   std::uint32_t height);

}  // namespace alcedo

#endif  // HAVE_VULKAN
