//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <stdexcept>
#include <string>
#include <string_view>

namespace alcedo {

// Product-facing demosaic selection; ResolveDevelopDemosaicMethod (develop_demosaic.hpp) gives the
// method of a CFA. "Lmmse" is the directional LMMSE demosaic of a Bayer CFA (Zhang and Wu, 2005),
// the Bayer method. "Legacy" is the X-Trans interpolation; a Bayer CFA with the stored value
// "legacy" (or "classical") renders with LMMSE. "Default" resolves from the CFA at render time.
enum class RawDemosaicMethod {
  Default,
  Legacy,
  NeuralEngine,
  Lmmse,
};

inline auto RawDemosaicMethodToString(const RawDemosaicMethod method) -> std::string_view {
  switch (method) {
    case RawDemosaicMethod::Default:
      return "default";
    case RawDemosaicMethod::Legacy:
      return "legacy";
    case RawDemosaicMethod::NeuralEngine:
      return "neural_engine";
    case RawDemosaicMethod::Lmmse:
      return "lmmse";
  }
  return "default";
}

inline auto RawDemosaicMethodFromString(const std::string_view value) -> RawDemosaicMethod {
  if (value == "default") {
    return RawDemosaicMethod::Default;
  }
  if (value == "legacy" || value == "classical") {
    return RawDemosaicMethod::Legacy;
  }
  if (value == "neural_engine" || value == "demosaicnet") {
    return RawDemosaicMethod::NeuralEngine;
  }
  if (value == "lmmse") {
    return RawDemosaicMethod::Lmmse;
  }
  throw std::runtime_error("Unknown RAW demosaic method " + std::string(value));
}

}  // namespace alcedo
