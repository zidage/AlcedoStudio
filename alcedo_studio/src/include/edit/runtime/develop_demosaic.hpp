//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <cstdint>

#include "decoders/processor/raw_demosaic_method.hpp"
#include "decoders/processor/raw_processor_pattern.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/runtime/develop_compile_source.hpp"

namespace alcedo {

/**
 * @brief Resolve the demosaic method of a CFA from the Develop params and the CFA (#1282, #1442).
 *
 * Bayer: LMMSE, the one Bayer method beside Neural Engine. The stored values `default`,
 * `legacy`, `classical`, and `lmmse` resolve to LMMSE; `neural_engine` resolves to Neural Engine
 * at full resolution. A reduced-resolution input (downsample_passes != 0) uses LMMSE for each
 * value. The stored value is not changed.
 *
 * X-Trans: Default is Neural Engine. `legacy` (and `lmmse`, a Bayer method) is the X-Trans
 * interpolation of the method Legacy. A reduced-resolution input uses Legacy for each value.
 */
[[nodiscard]] inline auto ResolveDevelopDemosaicMethod(const DevelopPayload& params,
                                                       RawCfaKind            cfa_kind,
                                                       std::uint32_t         downsample_passes)
    -> RawDemosaicMethod {
  const auto stored = RawDemosaicMethodFromString(params.demosaic_method);
  if (cfa_kind == RawCfaKind::XTrans6x6) {
    if (downsample_passes != 0 || stored == RawDemosaicMethod::Lmmse) {
      return RawDemosaicMethod::Legacy;
    }
    return stored == RawDemosaicMethod::Default ? RawDemosaicMethod::NeuralEngine : stored;
  }
  if (downsample_passes == 0 && stored == RawDemosaicMethod::NeuralEngine) {
    return RawDemosaicMethod::NeuralEngine;
  }
  return RawDemosaicMethod::Lmmse;
}

/// The method of @p source: the CFA rule above, or Legacy for an RGB input, which has no demosaic.
[[nodiscard]] inline auto ResolveDevelopDemosaicMethod(const DevelopPayload&       params,
                                                       const DevelopCompileSource& source)
    -> RawDemosaicMethod {
  if (source.kind == DevelopInputKind::DirectRgb || source.kind == DevelopInputKind::Raster ||
      source.kind == DevelopInputKind::DenoisedRgb) {
    return RawDemosaicMethod::Legacy;
  }
  const auto cfa_kind = source.kind == DevelopInputKind::XTransCfa ? RawCfaKind::XTrans6x6
                                                                   : RawCfaKind::Bayer2x2;
  return ResolveDevelopDemosaicMethod(params, cfa_kind, source.downsample_passes);
}

}  // namespace alcedo
