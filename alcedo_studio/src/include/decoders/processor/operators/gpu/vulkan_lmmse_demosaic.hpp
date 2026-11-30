//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

#include <cstddef>
#include <cstdint>
#include <span>

#include "decoders/processor/raw_linearization_params.hpp"
#include "decoders/processor/raw_processor_pattern.hpp"
#include "edit/geometry/types.hpp"
#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "edit/runtime/vulkan/vulkan_buffer_view.hpp"

/**
 * @file
 * @brief The Vulkan encode functions of the LMMSE Bayer demosaic (Zhang and Wu, 2005; the design
 * is in docs/roadmap/alcedo_studio/edit/vulkan_lmmse_demosaic_design.md).
 *
 * The demosaic of a W x H CFA needs two data ranges and no plane of the photo size:
 * - the CFA code (@ref LmmseCfaCodeBytes): the uploaded U16 samples, coded in place;
 * - the difference words (@ref LmmseDifferenceBytes): one 32-bit word for each 2 x 2 cell.
 *
 * The order of the calls: @ref EncodeLmmseCfaCode, @ref EncodeLmmseDifference, then
 * @ref EncodeLmmsePackCropInverseOrient or @ref EncodeLmmsePlanes. The common rules of
 * vulkan_raw_encode.hpp apply: each function records into the open recording, does not submit,
 * checks each view before it records, and is not thread-safe. Each function throws
 * `std::invalid_argument` for a pattern that is not a Bayer pattern (red and blue at opposite
 * corners of the 2 x 2 cell) and for a width or a height below 2.
 */
namespace alcedo::vulkan::raw {

/// Bytes of the CFA code of a @p width x @p height CFA: the U16 samples, up to a 32-bit word.
[[nodiscard]] constexpr auto LmmseCfaCodeBytes(std::uint32_t width, std::uint32_t height)
    -> std::size_t {
  return (static_cast<std::size_t>(width) * height * sizeof(std::uint16_t) + 3) / 4 * 4;
}

/// Bytes of the difference words of a @p width x @p height CFA.
[[nodiscard]] constexpr auto LmmseDifferenceBytes(std::uint32_t width, std::uint32_t height)
    -> std::size_t {
  return static_cast<std::size_t>((width + 1) / 2) * ((height + 1) / 2) * sizeof(std::uint32_t);
}

/**
 * @brief The upper limit of a linear, white balanced sample of the CFA code.
 *
 * @param clamp_to_one True without highlight reconstruction: each sample is clamped to 1 (the rule
 *        of `EncodeCfaClamp01`). False keeps the samples above 1 that the white balance gives, and
 *        the limit is the largest relative white balance gain.
 */
[[nodiscard]] auto LmmseSampleLimit(const RawLinearizationParams& linearization, bool clamp_to_one)
    -> float;

/**
 * @brief Codes the uploaded U16 CFA samples in place: black, white, relative white balance (the
 * values of `EncodeToLinearRef`), the limit @p sample_limit, and the companding curve.
 *
 * @param cfa @ref LmmseCfaCodeBytes bytes (4-byte aligned) with the U16 samples; the code after.
 * @param parameters `kToLinearRefParameterBytes` bytes (16-byte aligned) that no other command of
 *        the recording reads; the function records the upload of its parameter record into them.
 * @param sample_limit @ref LmmseSampleLimit; the same value goes to the functions that read the
 *        code.
 */
void EncodeLmmseCfaCode(VulkanBackend& backend, VulkanCommandContext& command_context,
                        VulkanBufferView cfa, VulkanBufferView parameters, std::uint32_t width,
                        std::uint32_t height, const RawLinearizationParams& linearization,
                        const RawCfaPattern& pattern, float sample_limit);

/**
 * @brief Writes the difference words: at each red and blue site the fused horizontal and vertical
 * LMMSE estimate of green minus the color of the site. One dispatch.
 *
 * @param cfa_code The CFA code; read only.
 * @param difference @ref LmmseDifferenceBytes bytes (4-byte aligned).
 */
void EncodeLmmseDifference(VulkanBackend& backend, VulkanCommandContext& command_context,
                           VulkanBufferView cfa_code, VulkanBufferView difference,
                           const BayerPattern2x2& pattern, std::uint32_t width,
                           std::uint32_t height);

/**
 * @brief Writes the @p crop of the demosaic result into @p destination with the inverse white
 * balance of @p cam_mul and the orientation @p flip (the rule of
 * `EncodePackPlanesCropInverseOrient`). One dispatch; alpha is 1.
 *
 * @param destination RGBA32F of the oriented crop size.
 */
void EncodeLmmsePackCropInverseOrient(VulkanBackend& backend, VulkanCommandContext& command_context,
                                      VulkanBufferView cfa_code, VulkanBufferView difference,
                                      VulkanBackend::Texture2D& destination, RectI crop,
                                      const BayerPattern2x2& pattern, std::uint32_t width,
                                      std::uint32_t height, float sample_limit,
                                      std::span<const float, 4> cam_mul, int flip);

/**
 * @brief Writes the demosaic result as white balanced linear R, G, B planes of the CFA size, the
 * input of `EncodeHighlightReconstructPlanarAndPack`. One dispatch.
 *
 * @param r, g, b width * height float values each (4-byte aligned).
 */
void EncodeLmmsePlanes(VulkanBackend& backend, VulkanCommandContext& command_context,
                       VulkanBufferView cfa_code, VulkanBufferView difference, VulkanBufferView r,
                       VulkanBufferView g, VulkanBufferView b, const BayerPattern2x2& pattern,
                       std::uint32_t width, std::uint32_t height, float sample_limit);

}  // namespace alcedo::vulkan::raw

#endif  // HAVE_VULKAN
