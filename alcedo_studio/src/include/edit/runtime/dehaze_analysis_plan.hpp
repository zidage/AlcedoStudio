//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <string>

#include "edit/graph/graph_ids.hpp"
#include "edit/runtime/result_persistence.hpp"

namespace alcedo {

inline constexpr std::uint32_t kDehazeAnalysisLongEdge = 2048;

/// Whole-image transmission and its luminance guide on the reference grid.
[[nodiscard]] inline auto      DehazeTransmissionId(const NodeId& drt) -> GraphValueId {
  return {drt, PortId{std::string{kDehazeTransmissionPort}}};
}

/// Atmospheric RGB and neutral veil luminance for the same reference grid.
[[nodiscard]] inline auto DehazeAtmosphereId(const NodeId& drt) -> GraphValueId {
  return {drt, PortId{std::string{kDehazeAtmospherePort}}};
}

}  // namespace alcedo
