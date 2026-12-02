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

/// The demosaic methods of a render backend beyond Legacy and Neural Engine (#1282).
struct DevelopDemosaicSupport {
  /// The backend has the LMMSE Bayer demosaic. LMMSE is then the Bayer default of the backend.
  bool lmmse = false;
};

/// The demosaic support of @p Backend: a backend with `kHasLmmseDemosaic` has the LMMSE method.
template <class Backend>
[[nodiscard]] constexpr auto DevelopDemosaicSupportOf() -> DevelopDemosaicSupport {
  if constexpr (requires { requires Backend::kHasLmmseDemosaic; }) {
    return DevelopDemosaicSupport{.lmmse = true};
  } else {
    return DevelopDemosaicSupport{};
  }
}

/**
 * @brief Resolve the product demosaic method from Develop params, CFA, and backend support.
 *
 * Reduced-resolution inputs (downsample_passes != 0) always use Legacy.
 * Default is Neural Engine on X-Trans. On Bayer, Default is LMMSE on a backend with LMMSE
 * (Vulkan) and Legacy (RCD) on the other backends (#1282). LMMSE is a Bayer method: an X-Trans
 * CFA with it uses Legacy. A backend without LMMSE renders a saved `lmmse` with its Default.
 */
[[nodiscard]] inline auto ResolveDevelopDemosaicMethod(const DevelopPayload& params,
                                                       RawCfaKind cfa_kind,
                                                       std::uint32_t          downsample_passes,
                                                       DevelopDemosaicSupport support)
    -> RawDemosaicMethod {
  if (downsample_passes != 0) {
    return RawDemosaicMethod::Legacy;
  }
  auto parsed = RawDemosaicMethodFromString(params.demosaic_method);
  if (parsed == RawDemosaicMethod::Lmmse && cfa_kind == RawCfaKind::XTrans6x6) {
    return RawDemosaicMethod::Legacy;
  }
  if (parsed == RawDemosaicMethod::Lmmse && !support.lmmse) {
    parsed = RawDemosaicMethod::Default;
  }
  if (parsed != RawDemosaicMethod::Default) {
    return parsed;
  }
  if (cfa_kind == RawCfaKind::XTrans6x6) {
    return RawDemosaicMethod::NeuralEngine;
  }
  return support.lmmse ? RawDemosaicMethod::Lmmse : RawDemosaicMethod::Legacy;
}

[[nodiscard]] inline auto ResolveDevelopDemosaicMethod(const DevelopPayload&       params,
                                                       const DevelopCompileSource& source,
                                                       DevelopDemosaicSupport      support)
    -> RawDemosaicMethod {
  if (source.kind == DevelopInputKind::DirectRgb || source.kind == DevelopInputKind::Raster ||
      source.kind == DevelopInputKind::DenoisedRgb) {
    return RawDemosaicMethod::Legacy;
  }
  const auto cfa_kind = source.kind == DevelopInputKind::XTransCfa ? RawCfaKind::XTrans6x6
                                                                   : RawCfaKind::Bayer2x2;
  return ResolveDevelopDemosaicMethod(params, cfa_kind, source.downsample_passes, support);
}

}  // namespace alcedo
