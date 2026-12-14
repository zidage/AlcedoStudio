//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_VULKAN

#include "edit/runtime/pass_encoder.hpp"
#include "edit/runtime/vulkan/vulkan_dehaze_pass.hpp"
#include "edit/runtime/vulkan/vulkan_develop_pass.hpp"
#include "edit/runtime/vulkan/vulkan_diffusion_filter_pass.hpp"
#include "edit/runtime/vulkan/vulkan_display_to_ap1_pass.hpp"
#include "edit/runtime/vulkan/vulkan_drt_pass.hpp"
#include "edit/runtime/vulkan/vulkan_geometry_camera_pass.hpp"
#include "edit/runtime/vulkan/vulkan_mask_pass.hpp"
#include "edit/runtime/vulkan/vulkan_primary_grade_pass.hpp"

namespace alcedo {

// The pass encoders of the Vulkan backend (plan #1036). A kind without a specialization here
// fails in the primary template; the later phases add the other kinds.

template <>
struct PassEncoder<VulkanBackend, GpuPassKind::UploadRaw> {
  static void Encode(VulkanRenderDevice& device, const ExecutionPlan& plan,
                     const PreparedRawInput& input, const PipelineDocument& document) {
    ExecuteVulkanDevelop(device, plan, input, document);
  }
};

template <>
struct PassEncoder<VulkanBackend, GpuPassKind::UploadRgb> {
  static void Encode(VulkanRenderDevice& device, const ExecutionPlan& plan,
                     const PreparedRawInput& input, const PipelineDocument& document) {
    ExecuteVulkanDevelop(device, plan, input, document);
  }
};

template <>
struct PassEncoder<VulkanBackend, GpuPassKind::GeometryResample> {
  static void Encode(VulkanRenderDevice& device, const ExecutionPlan& plan, const PreparedRawInput&,
                     const PipelineDocument&) {
    ExecuteVulkanGeometryResample(device, plan);
  }
};

template <>
struct PassEncoder<VulkanBackend, GpuPassKind::CameraToAp1> {
  static void Encode(VulkanRenderDevice& device, const ExecutionPlan& plan, const PreparedRawInput&,
                     const PipelineDocument& document) {
    ExecuteVulkanCameraColor(device, plan, document);
  }
};

template <>
struct PassEncoder<VulkanBackend, GpuPassKind::DisplayToAp1> {
  static void Encode(VulkanRenderDevice& device, const ExecutionPlan& plan,
                     const PreparedRawInput& input, const PipelineDocument& document) {
    ExecuteVulkanDisplayToAp1(device, plan, input, document);
  }
};

template <>
struct PassEncoder<VulkanBackend, GpuPassKind::MaskEvaluate> {
  static void Encode(VulkanRenderDevice& device, const ExecutionPlan& plan, const PreparedRawInput&,
                     const PipelineDocument& document, const CompiledGradeNode& compiled_grade,
                     const CompiledMaskSource& source, const FrameSceneBinding& scene) {
    (void)ExecuteVulkanMask(device, plan, document, compiled_grade, source, scene);
  }
};

template <>
struct PassEncoder<VulkanBackend, GpuPassKind::MaskUnion> {
  static void Encode(VulkanRenderDevice& device, const ExecutionPlan& plan, const PreparedRawInput&,
                     const PipelineDocument& document, const CompiledGradeNode& compiled_grade) {
    (void)ExecuteVulkanMaskUnion(device, plan, document, compiled_grade);
  }
};

template <>
struct PassEncoder<VulkanBackend, GpuPassKind::PrimaryColorGrade> {
  static auto Encode(VulkanRenderDevice& device, const ExecutionPlan& plan,
                     const PreparedRawInput& prepared, const PipelineDocument& document,
                     const CompiledGradeNode& compiled_grade, const FrameSceneBinding& scene,
                     CurveInputHistogramRecord* histogram    = nullptr,
                     PipelinePointSampleRecord* point_sample = nullptr) -> FrameSceneBinding {
    return ExecuteVulkanPrimaryGrade(device, plan, prepared, document, compiled_grade, scene,
                                     histogram, point_sample)
        .output_binding;
  }
};

template <>
struct PassEncoder<VulkanBackend, GpuPassKind::Dehaze> {
  static auto BindAnalysis(VulkanRenderDevice& device, const ExecutionPlan& plan) -> bool {
    return BindVulkanDehazeAnalysis(device, plan);
  }
  static void RecordAnalysis(VulkanRenderDevice& device, const ExecutionPlan& plan,
                             const FrameSceneBinding& scene) {
    RecordVulkanDehazeAnalysis(device, plan, scene);
  }
  static auto Apply(VulkanRenderDevice& device, const ExecutionPlan& plan,
                    const FrameSceneBinding& scene) -> FrameSceneBinding {
    return ApplyVulkanDehazeAnalysis(device, plan, scene);
  }
};

template <>
struct PassEncoder<VulkanBackend, GpuPassKind::DiffusionFilter> {
  static auto Encode(VulkanRenderDevice& device, const ExecutionPlan& plan, const PreparedRawInput&,
                     const PipelineDocument& document, const FrameSceneBinding& scene)
      -> FrameSceneBinding {
    return ExecuteVulkanDiffusionFilter(device, plan, document, scene);
  }
};

template <>
struct PassEncoder<VulkanBackend, GpuPassKind::Drt> {
  static void Encode(VulkanRenderDevice& device, const ExecutionPlan& plan, const PreparedRawInput&,
                     const PipelineDocument& document, const FrameSceneBinding& scene) {
    (void)ExecuteVulkanDrt(device, plan, document, scene);
  }
};

}  // namespace alcedo

#endif  // HAVE_VULKAN
