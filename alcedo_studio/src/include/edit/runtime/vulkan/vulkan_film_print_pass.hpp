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
 *        (phases VK13 and VK14): the Vulkan form of `RecordOpenClFilmPrint` for a print, a colour
 *        reversal film on the light table, and print material Negative Scan, each with or without
 *        the grain of the negative.
 *
 * Steps FP1 to FP6 of the Film Print DRT Plan with the kernel groups `film_print` and
 * `film_print_scan`, in the order and with the decisions of the OpenCL pass. The images between the
 * steps are allocations in the transient arena of the render, with 3 floats per pixel. The
 * canonical Halation, Enlarger flare, and loupe flare results are RGBA32F images: a full-edit
 * render builds and publishes them, a region of interest samples a published one (the rule of
 * `DecideDiffusionScatter`). The tables of the selection come from the LUT cache of the backend
 * (`AcquireLut`, `AcquireKeyedBuffer`); the fixed values of the render (`FilmKernelParams` and the
 * blur kernels) are uploaded into one value buffer of the DRT node. Every dispatch records into the
 * open recording. Negative Scan with auto colour builds or samples the canonical prescan
 * (`FilmScanPrescanResultId`) and reads it on the host: the one submission and wait of the pass, as
 * the blocking read of the OpenCL pass; the terms of the scan and the OpenDRT block that shows its
 * linear AP1 are a second value buffer. The grain of the negative (decision U4) runs in the FP6
 * kernel with the steps of film_grain.slangh, and its fixed values are the value buffer
 * `runtime.film_grain_negative`.
 *
 * @param raw_white The white of the RAW decode for scene light As Shot, or none. See
 *        `FilmSceneRawWhite`.
 * @param grain_strength The stored value of the Film Grain slider (0 when Film Grain is
 *        disabled): the strength of the grain of the negative.
 * @param pass_names When set, the name of each kernel group that this function records.
 * @param separate_narrow_spread True runs the narrow Gaussian of FP2 as its own two passes.
 * @throws std::runtime_error before any command for an output that the film print does not
 *         support, a missing resource, a blur beyond the tap limit, scan terms with a black at or
 *         above the grey, or a device with too little shared memory for the grain; after the
 *         commands before it for an allocation, an upload, or a prescan read failure. Nothing is
 *         published then. std::invalid_argument for a grain strength outside [0, 2].
 */
void RecordVulkanFilmPrint(VulkanRenderDevice& device, const ExecutionPlan& plan,
                           const DrtNodeModel& drt, std::optional<FilmRawWhite> raw_white,
                           const FrameSceneBinding& scene, const FrameSceneBinding& display,
                           std::uint32_t width, std::uint32_t height, float grain_strength,
                           std::vector<std::string>* pass_names             = nullptr,
                           bool                      separate_narrow_spread = false);

}  // namespace alcedo

#endif  // HAVE_VULKAN
