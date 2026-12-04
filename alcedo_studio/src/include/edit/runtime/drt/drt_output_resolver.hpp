//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "edit/graph/drt_node_model.hpp"
#include "edit/operators/utils/color_utils.hpp"
#include "io/image/export_color_profile_config.hpp"

namespace alcedo {

/**
 * @brief Resolves DRT node parameters into the display output transform used by all GPU
 * backends.
 *
 * The resolver reads only the supplied `DrtPayload`. It owns no state apart from the
 * process-wide ACES and OpenDRT precompute caches in `odt_cpu`, which are keyed by the resolved
 * inputs and guarded by their own locks. Backends call it when the DRT parameters are dirty or an
 * export overrides the encoding, not per frame.
 */
class DrtOutputResolver {
 public:
  /**
   * @brief Resolve @p payload into @p output.
   *
   * @param payload         DRT parameters read under the Model lock by the caller.
   * @param export_encoding Optional export encoding (space, EOTF, peak luminance) that replaces
   *                        the payload encoding fields. The live Model is not changed.
   * @param output          Receives the resolved transform. Unchanged on failure.
   * @param error           Receives the failure message. May be null.
   * Method Film Print with print material Negative Scan resolves as method ALDRT, because its
   * form ends in linear AP1 that ALDRT shows with the ALDRT values and the encoding of the
   * document. The other film print forms encode Rec. 709 SDR only.
   *
   * Method ALDRT resolves `aldrt_params_` (aldrt::ResolveRuntime) in the primaries of the
   * encoding space; the limiting space is not read.
   *
   * @return false when the method, a color space, or the EOTF is not a known enumerator, the
   *         peak luminance is not positive, OpenDRT does not support the encoding space and
   *         EOTF pair, or ALDRT cannot resolve the display (a headroom at or below its mid grey).
   *         No default transform is substituted.
   */
  [[nodiscard]] static auto Resolve(const DrtPayload&               payload,
                                    const ExportColorProfileConfig* export_encoding,
                                    ColorUtils::TO_OUTPUT_Params* output, std::string* error)
      -> bool;

  /**
   * @brief Resolve the parameters of @p drt for one DRT pass.
   *
   * Copies the payload through the Model API so the ACES and OpenDRT precompute does not run
   * under the Model lock.
   *
   * @param caller Prefix for the error message, for example `ExecuteCudaDrt`.
   * @throws std::runtime_error with the `Resolve` message when resolution fails.
   */
  [[nodiscard]] static auto ResolveNode(
      const DrtNodeModel& drt, const std::optional<ExportColorProfileConfig>& export_encoding,
      std::string_view caller) -> ColorUtils::TO_OUTPUT_Params;

  /**
   * @brief The EOTF of the display encoding of @p drt for one DRT pass: the export encoding when
   *        it is set, else the payload encoding. The value equals the `eotf_` of @ref ResolveNode.
   *
   * Reads one field and runs no precompute, so a Post operator can call it for each frame.
   *
   * @throws std::runtime_error that starts with @p caller when the payload EOTF is not a known
   *         enumerator.
   */
  /**
   * @brief The method of the display transform of @p drt: the `method_` of @ref ResolveNode.
   *
   * Reads the method and the film print selection through the Model lock and runs no precompute,
   * so a backend can check before any GPU start that it implements the method. Film Print with
   * Negative Scan gives the method that shows the scan.
   *
   * @throws std::runtime_error that starts with @p caller when the method is not a known
   *         enumerator.
   */
  [[nodiscard]] static auto ResolveNodeMethod(const DrtNodeModel& drt, std::string_view caller)
      -> ColorUtils::ODTMethod;

  [[nodiscard]] static auto ResolveNodeEotf(
      const DrtNodeModel& drt, const std::optional<ExportColorProfileConfig>& export_encoding,
      std::string_view caller) -> ColorUtils::EOTF;
};

}  // namespace alcedo
