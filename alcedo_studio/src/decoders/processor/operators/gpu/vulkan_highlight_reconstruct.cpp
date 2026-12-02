//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#ifdef HAVE_VULKAN

#include "decoders/processor/operators/gpu/vulkan_highlight_reconstruct.hpp"

#include <vector>

#include "decoders/processor/operators/gpu/vulkan_raw_encode.hpp"
#include "decoders/processor/operators/highlight_censored_gaussian.hpp"
#include "edit/runtime/vulkan/vulkan_kernel_dispatch.hpp"
#include "vulkan/vulkan_highlight_censored_gaussian_kernels.hpp"

namespace alcedo::vulkan::raw {
namespace {

namespace hcg                     = highlight_censored_gaussian;
namespace kernels                 = highlight_gaussian_kernels;

constexpr std::size_t kFloatBytes = sizeof(float);
constexpr std::size_t kRgbaBytes  = 4 * sizeof(float);
constexpr std::size_t kCellBytes  = hcg::kMomentCount * kFloatBytes;

auto                  Groups(std::uint32_t width, std::uint32_t height) -> VulkanWorkgroupCount {
  return WorkgroupsCovering(width, height, kernels::kGroupSize, kernels::kGroupSize);
}

/// The source of one reconstruction: three planes, or one RGBA buffer in `r`.
struct SourceAddresses {
  VkDeviceAddress r      = 0;
  VkDeviceAddress g      = 0;
  VkDeviceAddress b      = 0;
  std::uint32_t   rgba   = 0;
  std::uint32_t   stride = 0;
};

/// Records the statistics, the two pyramids, and the reconstruction with the pack. @p pack holds
/// the checked crop and destination.
void RecordReconstruction(VulkanBackend& backend, VulkanCommandContext& command_context,
                          const SourceAddresses& source, VkDeviceAddress scratch,
                          VulkanBackend::Texture2D&                 destination,
                          const raw_pack_kernels::PackOrientParams& pack,
                          std::span<const float, 4>                 cam_mul) {
  const auto clip          = hcg::ClipLevels(cam_mul);
  const auto levels        = hcg::PyramidLevels(pack.src_width, pack.src_height);
  const auto pyramid_cells = hcg::PyramidCells(pack.src_width, pack.src_height);
  const auto moments_at    = [&](std::size_t level) {
    return scratch + levels[level].first_cell * kCellBytes;
  };
  const auto combined_at = [&](std::size_t level) {
    return scratch + (pyramid_cells + levels[level].first_cell) * kCellBytes;
  };

  kernels::StatisticsPushConstants statistics;
  statistics.r            = source.r;
  statistics.g            = source.g;
  statistics.b            = source.b;
  statistics.moments      = moments_at(0);
  statistics.clip_r       = clip[0];
  statistics.clip_g       = clip[1];
  statistics.clip_b       = clip[2];
  statistics.censor_start = hcg::kCensorStart;
  statistics.min_value    = hcg::kMinValue;
  statistics.crop_x       = pack.src_x;
  statistics.crop_y       = pack.src_y;
  statistics.width        = pack.src_width;
  statistics.height       = pack.src_height;
  statistics.stride       = source.stride;
  statistics.rgba         = source.rgba;
  RecordKernelDispatch(backend, command_context, kernels::StatisticsDescriptor(), {},
                       PushConstantBytes(statistics), Groups(levels[0].width, levels[0].height));

  for (std::size_t level = 0; level + 1 < levels.size(); ++level) {
    kernels::ReducePushConstants reduce;
    reduce.source        = moments_at(level);
    reduce.destination   = moments_at(level + 1);
    reduce.source_width  = levels[level].width;
    reduce.source_height = levels[level].height;
    reduce.width         = levels[level + 1].width;
    reduce.height        = levels[level + 1].height;
    RecordKernelDispatch(backend, command_context, kernels::ReduceDescriptor(), {},
                         PushConstantBytes(reduce), Groups(reduce.width, reduce.height));
  }

  for (std::size_t level = levels.size(); level-- > 0;) {
    kernels::CombinePushConstants combine;
    combine.moments  = moments_at(level);
    combine.combined = combined_at(level);
    combine.width    = levels[level].width;
    combine.height   = levels[level].height;
    if (level + 1 < levels.size()) {
      combine.coarser        = combined_at(level + 1);
      combine.coarser_width  = levels[level + 1].width;
      combine.coarser_height = levels[level + 1].height;
      combine.coarser_weight = hcg::kHighlightLevelWeight;
      combine.has_coarser    = 1;
    }
    RecordKernelDispatch(backend, command_context, kernels::CombineDescriptor(), {},
                         PushConstantBytes(combine), Groups(combine.width, combine.height));
  }

  kernels::ReconstructPushConstants reconstruct;
  reconstruct.r                     = source.r;
  reconstruct.g                     = source.g;
  reconstruct.b                     = source.b;
  reconstruct.combined              = combined_at(0);
  reconstruct.pack                  = pack;
  reconstruct.clip_r                = clip[0];
  reconstruct.clip_g                = clip[1];
  reconstruct.clip_b                = clip[2];
  reconstruct.censor_start          = hcg::kCensorStart;
  reconstruct.min_value             = hcg::kMinValue;
  reconstruct.prior_weight          = hcg::kPriorWeight;
  reconstruct.prior_variance        = hcg::kPriorVariance;
  reconstruct.variance_floor        = hcg::kVarianceFloor;
  reconstruct.chroma_keep           = hcg::kAllCensoredChromaKeep;
  reconstruct.rgba                  = source.rgba;
  const VulkanImageBinding images[] = {{kernels::kDestinationBinding, &destination}};
  RecordKernelDispatch(backend, command_context, kernels::ReconstructPackDescriptor(), images,
                       PushConstantBytes(reconstruct), Groups(pack.src_width, pack.src_height));
}

}  // namespace

auto HighlightScratchBytes(std::uint32_t width, std::uint32_t height) -> std::size_t {
  return hcg::ScratchFloats(width, height) * kFloatBytes;
}

void EncodeHighlightPlanesAndPack(VulkanBackend& backend, VulkanCommandContext& command_context,
                                  VulkanBufferView r, VulkanBufferView g, VulkanBufferView b,
                                  VulkanBackend::Texture2D& destination, VulkanBufferView scratch,
                                  std::span<const float, 4> cam_mul, RectI crop,
                                  std::uint32_t plane_width, std::uint32_t plane_height, int flip) {
  constexpr const char* kOperation = "vulkan::raw::EncodeHighlightPlanesAndPack";
  const std::size_t     plane_bytes =
      static_cast<std::size_t>(plane_width) * plane_height * kFloatBytes;
  SourceAddresses source;
  source.r      = RequireBufferRange(r, plane_bytes, kFloatBytes, kOperation, "R");
  source.g      = RequireBufferRange(g, plane_bytes, kFloatBytes, kOperation, "G");
  source.b      = RequireBufferRange(b, plane_bytes, kFloatBytes, kOperation, "B");
  source.stride = plane_width;
  raw_pack_kernels::PackOrientParams pack;
  MakeCropInverseOrientParams(destination, crop, plane_width, plane_height, cam_mul, flip, pack);
  const VkDeviceAddress scratch_address =
      RequireBufferRange(scratch, HighlightScratchBytes(pack.src_width, pack.src_height),
                         kFloatBytes, kOperation, "scratch");
  RecordReconstruction(backend, command_context, source, scratch_address, destination, pack,
                       cam_mul);
}

void EncodeHighlightRgbaAndPack(VulkanBackend& backend, VulkanCommandContext& command_context,
                                VulkanBufferView rgba, VulkanBackend::Texture2D& destination,
                                VulkanBufferView scratch, std::span<const float, 4> cam_mul,
                                RectI crop, std::uint32_t width, std::uint32_t height, int flip) {
  constexpr const char* kOperation = "vulkan::raw::EncodeHighlightRgbaAndPack";
  SourceAddresses       source;
  source.r      = RequireBufferRange(rgba, static_cast<std::size_t>(width) * height * kRgbaBytes,
                                     kRgbaBytes, kOperation, "RGBA source");
  source.rgba   = 1;
  source.stride = width;
  raw_pack_kernels::PackOrientParams pack;
  MakeCropInverseOrientParams(destination, crop, width, height, cam_mul, flip, pack);
  const VkDeviceAddress scratch_address =
      RequireBufferRange(scratch, HighlightScratchBytes(pack.src_width, pack.src_height),
                         kFloatBytes, kOperation, "scratch");
  RecordReconstruction(backend, command_context, source, scratch_address, destination, pack,
                       cam_mul);
}

}  // namespace alcedo::vulkan::raw

#endif  // HAVE_VULKAN
