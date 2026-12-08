//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

#include <filesystem>

#include "edit/graph/pipeline_document.hpp"
#include "edit/input/prepared_raw_input.hpp"
#include "edit/runtime/execution_plan.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"

namespace alcedo {

/**
 * @brief Records SensorDevelop into `develop.sensor_linear`: the Vulkan form of
 * `ExecuteOpenClDevelop` (plan #1036, phases VK6 and VK7).
 *
 * The branches and their order are the OpenCL ones: a CFA input (a Bayer CFA with the LMMSE
 * method: upload, the CFA code, the difference words, then the pack, or the R, G, B planes, the
 * highlight reconstruction, and the pack; an X-Trans CFA: upload, `ToLinearRef`, `CfaClamp01`
 * without highlight reconstruction, the X-Trans interpolation, then the pack, or the highlight
 * reconstruction and the pack; with the Neural Engine method the DemosaicNet tiles into the aligned
 * RGBA canvas, then the optional highlight reconstruction of the canvas and the crop and
 * orientation of the neural output crop, phase VK16), a raster input (upload at native depth,
 * `LinearizeRaster`, crop and orientation, phase VK7), a `DebayeredRgb` or `DirectRgb` input
 * (upload, `LinearizeRgb`, optional highlight reconstruction, crop and orientation), then the DNG
 * `WarpRectilinear` from `develop.sensor_unwarped`, then the lens calibration when the plan has
 * `GpuPassKind::Lens`.
 *
 * Records into the open recording of the device; does not submit or wait. The scratch buffers and
 * textures belong to the call and are released at its end; each one stays alive until the batch
 * that uses it completes. Output: RGBA32F, camera scene-linear for a RAW input, linear light in the
 * source primaries for a raster input.
 *
 * @throws std::runtime_error Before a command is recorded when BeginRender has not run, the
 *         document has no Develop node, the CFA is empty or not tightly packed, the RGB input is
 *         not tightly packed RGBA32F, the raster input is not tightly packed or does not match the
 *         raster description of the document, or the Neural Engine method has no aligned
 *         lattice, no valid output crop, or no model ("Neural Engine unavailable: ..."). No other
 *         backend and no other method runs (decision B8).
 * @throws std::runtime_error or std::invalid_argument From an allocation or an encode function.
 */
void ExecuteVulkanDevelop(VulkanRenderDevice& device, const ExecutionPlan& plan,
                          const PreparedRawInput& input, const PipelineDocument& document);

/// Test hook: the DemosaicNet model folder of the Neural Engine method; empty restores the
/// product resolution (`VulkanDemosaicNetModels::ResolveModelDir`).
void SetVulkanDevelopNeuralModelDirForTesting(std::filesystem::path model_dir);

}  // namespace alcedo

#endif  // HAVE_VULKAN
