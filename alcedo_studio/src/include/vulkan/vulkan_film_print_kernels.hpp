//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group `film_print` (src/edit/runtime/vulkan/shader/film_print.slang): the kernels of
// the OpenCL program opencl_dag_film_print (film_print.cl with the point stages of
// film_print_math.h) that a print and a colour reversal film on the light table dispatch (phase
// VK13), and FP6 with the grain of the negative (phase VK14). The Negative Scan kernels are the
// group `film_print_scan`.

#pragma once

#include <volk.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vulkan/vulkan_compute_pipeline_cache.hpp"

namespace alcedo::vulkan::film_print_kernels {

inline constexpr std::string_view kExposure             = "film_print_exposure";
inline constexpr std::string_view kFirstAmounts         = "film_print_first_amounts";
inline constexpr std::string_view kHalationFirstAmounts = "film_print_halation_first_amounts";
inline constexpr std::string_view kReducedFirstAmounts  = "film_print_reduced_first_amounts";
inline constexpr std::string_view kStepHalfSize         = "film_print_step_half_size";
inline constexpr std::string_view kStepToReduced        = "film_print_step_to_reduced";
inline constexpr std::string_view kStepVertical         = "film_print_step_vertical";
inline constexpr std::string_view kBlurHorizontal       = "film_print_blur_horizontal";
inline constexpr std::string_view kBlurVertical         = "film_print_blur_vertical";
inline constexpr std::string_view kBlurVerticalToImage  = "film_print_blur_vertical_to_image";
inline constexpr std::string_view kSpreadVertical       = "film_print_spread_vertical";
inline constexpr std::string_view kBoxReduce            = "film_print_box_reduce";
inline constexpr std::string_view kAmountsReduce        = "film_print_amounts_reduce";
inline constexpr std::string_view kCanvasReduce         = "film_print_canvas_reduce";
inline constexpr std::string_view kDisplay              = "film_print_display";
inline constexpr std::string_view kDisplayGrain         = "film_print_display_grain";

/// Workgroup 16 x 16 x 1 of every kernel (the OpenCL local size).
inline constexpr uint32_t         kGroupSize            = 16;
/// The RGBA32F storage image of a cached scene; a dummy when the scene is a buffer.
inline constexpr uint32_t         kSceneBinding         = 0;
/// The RGBA32F storage image of the display output; a dummy when the output is a buffer.
inline constexpr uint32_t         kDestinationBinding   = 1;
/// The RGBA32F canonical result that a kernel reads: the Halation canvas, or the flare canvas.
inline constexpr uint32_t         kCanvasBinding        = 2;
/// The RGBA32F canonical result that `film_print_blur_vertical_to_image` writes.
inline constexpr uint32_t         kResultBinding        = 3;
/// Rows of the tile of a workgroup of `film_print_display_grain` (16 columns).
inline constexpr uint32_t         kGrainTileRows        = 32;

// The push constant structs (scalar layout) of film_print.slang. A device address of 0 selects
// the image binding of a scene or display.

struct ExposurePushConstants {
  VkDeviceAddress source = 0;  ///< RGBA32F row-major, or 0: the scene image binding
  VkDeviceAddress q      = 0;
  VkDeviceAddress values = 0;
  VkDeviceAddress params = 0;
  uint32_t        width  = 0;
  uint32_t        height = 0;
};
static_assert(sizeof(ExposurePushConstants) == 40);

struct FirstAmountsPushConstants {
  VkDeviceAddress q              = 0;
  VkDeviceAddress a              = 0;
  VkDeviceAddress values         = 0;
  VkDeviceAddress params         = 0;
  uint32_t        width          = 0;
  uint32_t        height         = 0;
  int32_t         inhibitor_blur = 0;
  int32_t         reserved       = 0;
};
static_assert(sizeof(FirstAmountsPushConstants) == 48);

/// `film_print_halation_first_amounts` (flag: inhibitor blur) and
/// `film_print_reduced_first_amounts` (flag: has canvas; @ref a is the reduced image).
struct HalationPushConstants {
  VkDeviceAddress q                   = 0;
  VkDeviceAddress a                   = 0;
  VkDeviceAddress values              = 0;
  VkDeviceAddress params              = 0;
  float           render_to_canvas[6] = {};  ///< The first two rows of the 3 x 3 matrix
  float           strength[3]         = {};
  int32_t         canvas_width        = 1;
  int32_t         canvas_height       = 1;
  int32_t         width               = 0;
  int32_t         height              = 0;
  int32_t         columns             = 0;
  int32_t         rows                = 0;
  int32_t         flag                = 0;
};
static_assert(sizeof(HalationPushConstants) == 96);

/// `film_print_step_half_size` (@ref output: the amounts) and `film_print_step_to_reduced`
/// (@ref output: the reduced step).
struct StepPushConstants {
  VkDeviceAddress log_q     = 0;
  VkDeviceAddress output    = 0;
  VkDeviceAddress inhibitor = 0;
  VkDeviceAddress values    = 0;
  VkDeviceAddress params    = 0;
  int32_t         width     = 0;
  int32_t         height    = 0;
  int32_t         columns   = 0;
  int32_t         rows      = 0;
};
static_assert(sizeof(StepPushConstants) == 56);

struct StepVerticalPushConstants {
  VkDeviceAddress middle  = 0;
  VkDeviceAddress log_q   = 0;
  VkDeviceAddress amounts = 0;
  VkDeviceAddress blur    = 0;
  VkDeviceAddress values  = 0;
  VkDeviceAddress params  = 0;
  int32_t         width   = 0;
  int32_t         height  = 0;
};
static_assert(sizeof(StepVerticalPushConstants) == 56);

/// The three blur kernels; `film_print_blur_vertical_to_image` writes the result binding.
struct BlurPushConstants {
  VkDeviceAddress source      = 0;
  VkDeviceAddress destination = 0;
  VkDeviceAddress blur        = 0;  ///< A FilmBlurKernel
  int32_t         width       = 0;
  int32_t         height      = 0;
  float           weight      = 1.0F;
  int32_t         accumulate  = 0;
};
static_assert(sizeof(BlurPushConstants) == 40);

struct SpreadVerticalPushConstants {
  VkDeviceAddress middle        = 0;
  VkDeviceAddress exposure      = 0;
  VkDeviceAddress destination   = 0;
  VkDeviceAddress wide          = 0;  ///< A FilmBlurKernel
  VkDeviceAddress narrow        = 0;  ///< A FilmNarrowKernel
  int32_t         width         = 0;
  int32_t         height        = 0;
  float           wide_weight   = 0.0F;
  float           narrow_weight = 0.0F;
};
static_assert(sizeof(SpreadVerticalPushConstants) == 56);

/// `film_print_box_reduce` (cells that cover the image exactly) and `film_print_amounts_reduce`
/// (the half-size cells).
struct ReducePushConstants {
  VkDeviceAddress source      = 0;
  VkDeviceAddress destination = 0;
  int32_t         src_width   = 0;
  int32_t         src_height  = 0;
  int32_t         columns     = 0;
  int32_t         rows        = 0;
};
static_assert(sizeof(ReducePushConstants) == 32);

struct CanvasReducePushConstants {
  VkDeviceAddress source              = 0;
  VkDeviceAddress destination         = 0;
  VkDeviceAddress print               = 0;  ///< Read only for the display light mode
  VkDeviceAddress params              = 0;  ///< Read only for the display light mode
  float           canvas_to_render[6] = {};
  int32_t         width               = 0;
  int32_t         height              = 0;
  int32_t         dst_width           = 0;
  int32_t         dst_height          = 0;
  int32_t         samples             = 1;
  int32_t         mode                = 0;  ///< ALCEDO_VK_FP_CANVAS_*
};
static_assert(sizeof(CanvasReducePushConstants) == 80);

struct DisplayPushConstants {
  VkDeviceAddress amounts            = 0;
  VkDeviceAddress scene              = 0;  ///< RGBA32F row-major, or 0: the scene image (alpha)
  VkDeviceAddress destination        = 0;  ///< RGBA32F row-major, or 0: the destination image
  VkDeviceAddress print              = 0;
  VkDeviceAddress params             = 0;
  VkDeviceAddress soft               = 0;  ///< The blurred amounts, or 0: none
  float           render_to_flare[6] = {};
  float           flare_strength     = 0.0F;
  int32_t         width              = 0;
  int32_t         height             = 0;
  int32_t         has_flare          = 0;  ///< The canvas binding holds the flare canvas
  int32_t         flare_width        = 1;
  int32_t         flare_height       = 1;
  int32_t         soft_columns       = 0;
  int32_t         soft_rows          = 0;
  int32_t         soft_half_size     = 0;
};
static_assert(sizeof(DisplayPushConstants) == 112);

/// `film_print_display_grain`: the push constants of `film_print_display` and the grain.
struct DisplayGrainPushConstants {
  DisplayPushConstants display;
  VkDeviceAddress      grain = 0;  ///< FilmGrainFieldParams, then FilmGrainNegativeParams
};
static_assert(sizeof(DisplayGrainPushConstants) == 120);

template <class PushConstants>
[[nodiscard]] inline auto Descriptor(std::string_view                 kernel,
                                     std::vector<VulkanKernelBinding> bindings = {})
    -> VulkanKernelDescriptor {
  return {std::string(kernel), std::move(bindings), sizeof(PushConstants), {}};
}

inline auto ImageBinding(uint32_t binding) -> VulkanKernelBinding {
  return {binding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
}

// clang-format off
[[nodiscard]] inline auto ExposureDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<ExposurePushConstants>(kExposure, {ImageBinding(kSceneBinding)});
}
[[nodiscard]] inline auto FirstAmountsDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<FirstAmountsPushConstants>(kFirstAmounts);
}
[[nodiscard]] inline auto HalationFirstAmountsDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<HalationPushConstants>(kHalationFirstAmounts, {ImageBinding(kCanvasBinding)});
}
[[nodiscard]] inline auto ReducedFirstAmountsDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<HalationPushConstants>(kReducedFirstAmounts, {ImageBinding(kCanvasBinding)});
}
[[nodiscard]] inline auto StepHalfSizeDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<StepPushConstants>(kStepHalfSize);
}
[[nodiscard]] inline auto StepToReducedDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<StepPushConstants>(kStepToReduced);
}
[[nodiscard]] inline auto StepVerticalDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<StepVerticalPushConstants>(kStepVertical);
}
[[nodiscard]] inline auto BlurHorizontalDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<BlurPushConstants>(kBlurHorizontal);
}
[[nodiscard]] inline auto BlurVerticalDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<BlurPushConstants>(kBlurVertical);
}
[[nodiscard]] inline auto BlurVerticalToImageDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<BlurPushConstants>(kBlurVerticalToImage, {ImageBinding(kResultBinding)});
}
[[nodiscard]] inline auto SpreadVerticalDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<SpreadVerticalPushConstants>(kSpreadVertical);
}
[[nodiscard]] inline auto BoxReduceDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<ReducePushConstants>(kBoxReduce);
}
[[nodiscard]] inline auto AmountsReduceDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<ReducePushConstants>(kAmountsReduce);
}
[[nodiscard]] inline auto CanvasReduceDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<CanvasReducePushConstants>(kCanvasReduce);
}
[[nodiscard]] inline auto DisplayDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<DisplayPushConstants>(kDisplay, {ImageBinding(kSceneBinding),
                                                     ImageBinding(kDestinationBinding),
                                                     ImageBinding(kCanvasBinding)});
}
[[nodiscard]] inline auto DisplayGrainDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<DisplayGrainPushConstants>(kDisplayGrain, {ImageBinding(kSceneBinding),
                                                               ImageBinding(kDestinationBinding),
                                                               ImageBinding(kCanvasBinding)});
}
// clang-format on

/// The descriptors of the 16 kernels of the group, for the kernel catalog.
[[nodiscard]] inline auto AllDescriptors() -> std::array<VulkanKernelDescriptor, 16> {
  return {ExposureDescriptor(),
          FirstAmountsDescriptor(),
          HalationFirstAmountsDescriptor(),
          ReducedFirstAmountsDescriptor(),
          StepHalfSizeDescriptor(),
          StepToReducedDescriptor(),
          StepVerticalDescriptor(),
          BlurHorizontalDescriptor(),
          BlurVerticalDescriptor(),
          BlurVerticalToImageDescriptor(),
          SpreadVerticalDescriptor(),
          BoxReduceDescriptor(),
          AmountsReduceDescriptor(),
          CanvasReduceDescriptor(),
          DisplayDescriptor(),
          DisplayGrainDescriptor()};
}

}  // namespace alcedo::vulkan::film_print_kernels
