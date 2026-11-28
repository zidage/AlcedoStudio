//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "edit/graph/drt_node_model.hpp"
#include "edit/runtime/execution_plan.hpp"
#include "edit/runtime/film/film_scene_tint.hpp"
#include "edit/runtime/frame_scene_binding.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"

namespace alcedo {

/**
 * @brief Record the film print display transform of @p drt: @p scene (linear AP1) to @p display
 *        (phase VK13): the Vulkan form of `RecordOpenClFilmPrint` for a print and a colour reversal
 *        film on the light table.
 *
 * Steps FP1 to FP6 of the Film Print DRT Plan with the kernel group `film_print`, in the order and
 * with the decisions of the OpenCL pass. The images between the steps are allocations in the
 * transient arena of the render, with 3 floats per pixel. The canonical Halation, Enlarger flare,
 * and loupe flare results are RGBA32F images: a full-edit render builds and publishes them, a
 * region of interest samples a published one (the rule of `DecideDiffusionScatter`). The tables of
 * the selection come from the LUT cache of the backend (`AcquireLut`, `AcquireKeyedBuffer`); the
 * fixed values of the render (`FilmKernelParams` and the blur kernels) are uploaded into one value
 * buffer of the DRT node. Every dispatch records into the open recording; the pass submits
 * nothing and does not wait.
 *
 * @param raw_white The white of the RAW decode for scene light As Shot, or none. See
 *        `FilmSceneRawWhite`.
 * @param grain_strength The stored value of the Film Grain slider. A grain of the negative is
 *        phase VK14 and fails.
 * @param pass_names When set, the name of each kernel group that this function records.
 * @param separate_narrow_spread True runs the narrow Gaussian of FP2 as its own two passes.
 * @throws std::runtime_error before any command for print material Negative Scan and an enabled
 *         grain of the negative (both phase VK14), for an output that the film print does not
 *         support, and for a missing resource or a blur beyond the tap limit; after the commands
 *         before it for an allocation or an upload failure. Nothing is published then.
 *         std::invalid_argument for a grain strength outside [0, 2].
 */
void RecordVulkanFilmPrint(VulkanRenderDevice& device, const ExecutionPlan& plan,
                           const DrtNodeModel& drt, std::optional<FilmRawWhite> raw_white,
                           const FrameSceneBinding& scene, const FrameSceneBinding& display,
                           std::uint32_t width, std::uint32_t height, float grain_strength,
                           std::vector<std::string>* pass_names             = nullptr,
                           bool                      separate_narrow_spread = false);

/**
 * @brief Throws the error of a film print that is not on Vulkan yet: print material Negative Scan
 *        and an enabled grain of the negative (phase VK14). Records nothing.
 * @param caller The prefix of the error text.
 */
void RequireVulkanFilmPrintPhase(const ExecutionPlan& plan, const DrtNodeModel& drt,
                                 float grain_strength, const char* caller);

}  // namespace alcedo

#endif  // HAVE_VULKAN
