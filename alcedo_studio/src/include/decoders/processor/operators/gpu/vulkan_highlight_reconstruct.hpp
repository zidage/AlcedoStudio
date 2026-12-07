//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

#include <cstddef>
#include <cstdint>
#include <span>

#include "edit/geometry/types.hpp"
#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "edit/runtime/vulkan/vulkan_buffer_view.hpp"

/**
 * @file
 * @brief The Vulkan highlight reconstruction of the Develop pass: the local censored Gaussian
 * estimate of #1275 (include/decoders/processor/operators/highlight_censored_gaussian.hpp), on
 * the crop of R, G, B planes or of an RGBA buffer, with the pack into the image of the graph.
 *
 * Each function records into the open recording of @p command_context and does not submit or
 * wait; the caller keeps each buffer alive until the batch is complete (the `VulkanBackend`
 * lifetime rule). Every view, the crop, and the destination are checked before anything is
 * recorded; a failed check throws `std::invalid_argument` with the function and the values and
 * records nothing. The source is read only; the scratch is written before it is read, so its
 * content before the call does not matter. Not thread-safe: the command context belongs to one
 * render thread.
 */
namespace alcedo::vulkan::raw {

/// Bytes of the scratch of one reconstruction of a crop of @p width x @p height: the moment
/// pyramid and the combined pyramid (12 float values for each 4 x 4 texel cell of each level).
[[nodiscard]] auto HighlightScratchBytes(std::uint32_t width, std::uint32_t height) -> std::size_t;

/**
 * @brief Reconstructs the clipped highlights of the @p crop of R, G, B planes and packs the result
 * into @p destination with the inverse white balance and the orientation @p flip (the rule of
 * `EncodePackPlanesCropInverseOrient`).
 *
 * The clip level of each channel comes from @p cam_mul (`highlight_censored_gaussian::ClipLevels`).
 * The statistics and the reconstruction cover the crop only. Records 2 * levels + 1 dispatches,
 * where levels is the count of pyramid levels of the crop.
 *
 * @param r, g, b plane_width * plane_height float values each (4-byte aligned).
 * @param scratch @ref HighlightScratchBytes of the crop (4-byte aligned).
 * @param destination RGBA32F of the oriented crop size; alpha 1.
 */
void EncodeHighlightPlanesAndPack(VulkanBackend& backend, VulkanCommandContext& command_context,
                                  VulkanBufferView r, VulkanBufferView g, VulkanBufferView b,
                                  VulkanBackend::Texture2D& destination, VulkanBufferView scratch,
                                  std::span<const float, 4> cam_mul, RectI crop,
                                  std::uint32_t plane_width, std::uint32_t plane_height, int flip);

/**
 * @brief The form of @ref EncodeHighlightPlanesAndPack for an RGBA buffer of width * height
 * texels (16-byte aligned). Alpha is copied from the source.
 */
void EncodeHighlightRgbaAndPack(VulkanBackend& backend, VulkanCommandContext& command_context,
                                VulkanBufferView rgba, VulkanBackend::Texture2D& destination,
                                VulkanBufferView scratch, std::span<const float, 4> cam_mul,
                                RectI crop, std::uint32_t width, std::uint32_t height, int flip);

}  // namespace alcedo::vulkan::raw

#endif  // HAVE_VULKAN
