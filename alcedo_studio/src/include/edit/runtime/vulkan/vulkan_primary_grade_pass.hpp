//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_VULKAN

#include <cstdint>
#include <span>

#include "edit/graph/pipeline_document.hpp"
#include "edit/input/prepared_raw_input.hpp"
#include "edit/runtime/curve_input_histogram.hpp"
#include "edit/runtime/execution_plan.hpp"
#include "edit/runtime/frame_scene_binding.hpp"
#include "edit/runtime/pipeline_point_sample.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"

namespace alcedo {

/// The outcome of one Color Grade on Vulkan: the fields of `OpenClPrimaryGradeResult`.
struct VulkanPrimaryGradeResult {
  GraphValueId      output{NodeId{""}, PortId{"image"}};
  FrameSceneBinding output_binding{};
  std::uint32_t     pointwise_dispatch_count               = 0;
  std::uint32_t     detail_pass_count                      = 0;
  std::uint32_t     local_tone_pass_count                  = 0;
  std::uint32_t     local_tone_transient_bytes             = 0;
  std::uint32_t     command_upload_bytes                   = 0;
  std::uint64_t     lut_resource_id                        = 0;
  std::uint64_t     local_tone_reference_resource_id       = 0;
  bool              local_tone_rebuilt_reference           = false;
  bool              local_tone_sampled_canonical_reference = false;
};

/**
 * @brief `GpuPassKind::PrimaryColorGrade` on the Vulkan backend (phase VK8): the form of
 * `ExecuteOpenClPrimaryGrade`, through the shared `GradeExecutor`.
 *
 * Encodes one compiled Color Grade from @p scene: the point stages of its schedule (White
 * Balance, Exposure, Contrast, Whites, Blacks, Curve, HLS, Saturation, Vibrance, the color wheels,
 * and the LMT LUT) into a scene-work member, then the mix with @p scene and the Grade mask. The
 * fused command offsets are a node value (`runtime.order`) that is uploaded when their topology
 * changes. The LUT comes from the LUT cache of the backend by content key
 * (`VulkanBackend::AcquireLut`); a Grade without a LUT binds the dummy LUT. A disabled or zero-mix
 * Grade aliases @p scene. Parameters are in the parameter arena.
 *
 * Records into the open recording; does not submit or wait.
 *
 * @param histogram When not null, the Grade also records the histogram of its curve input.
 * @param point_sample When not null and it names this Grade, the Grade also records the point
 *        sample of its input or of its HLS input (GradeExecutor::Execute).
 * The Local Laplacian stage (Shadows, Highlights) runs `ExecuteVulkanLocalTone` (phase VK10).
 * A neighborhood stage runs `VulkanNeighborOps` (phase VK9); a Color Grade holds no neighborhood
 * adjustment (#1226).
 *
 * @throws std::runtime_error "ExecuteVulkanPrimaryGrade: ..." outside `BeginRender` or for a
 *         missing Grade, before a command is recorded; for a compiled mask output that is not in
 *         the workspace; "ExecuteVulkanLocalTone: ..." for a failure of the Local Laplacian stage.
 *         The caller cancels the render after a failure.
 */
[[nodiscard]] auto ExecuteVulkanPrimaryGrade(
    VulkanRenderDevice& device, const ExecutionPlan& plan, const PreparedRawInput& prepared,
    const PipelineDocument& document, const CompiledGradeNode& compiled_grade,
    const FrameSceneBinding& scene, CurveInputHistogramRecord* histogram = nullptr,
    PipelinePointSampleRecord* point_sample = nullptr) -> VulkanPrimaryGradeResult;

/**
 * @brief Encodes every compiled Color Grade in backbone order, from `develop.image`.
 *
 * @param histogram When not null, the Grade with its `grade_id` records its curve input histogram.
 * @param point_sample When not null, the Grade with its `grade_id` records the point sample.
 * @return The last Grade result. @throws std::runtime_error When the plan has no Color Grade.
 */
[[nodiscard]] auto ExecuteVulkanPrimaryGrade(VulkanRenderDevice& device, const ExecutionPlan& plan,
                                             const PreparedRawInput&    prepared,
                                             const PipelineDocument&    document,
                                             CurveInputHistogramRecord* histogram    = nullptr,
                                             PipelinePointSampleRecord* point_sample = nullptr)
    -> VulkanPrimaryGradeResult;

/**
 * @brief Record the pipeline point sample of @p record from the image @p source (issue #1457).
 *
 * Uploads @p offsets, then `primary_grade_point_sample` applies the adjustments of those parameter
 * slots to each pixel of the square of kPipelinePointSampleRadius around the pixel of the point
 * (PipelinePointSamplePixel of `record.u`, `record.v` on the size of @p source), and writes the
 * sums of red, green, and blue and the count of the pixels inside the image into the workspace
 * value PipelinePointSampleSumsId. With no offset it sums the stored values. Sets
 * `record.recorded`. The parameters of the offsets must be uploaded. Records into the open
 * recording; changes no image and no result.
 *
 * @throws std::runtime_error outside `BeginRender`, for a missing or empty @p source, or when a
 *         buffer store fails.
 */
void RecordPipelinePointSample(VulkanRenderDevice& device, const FrameSceneBinding& source,
                               std::span<const std::uint32_t> offsets,
                               PipelinePointSampleRecord&     record);

}  // namespace alcedo

#endif  // HAVE_VULKAN
