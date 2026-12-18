//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include "edit/runtime/adjustment_runtime.hpp"

namespace altraw {

using CudaAdjustmentBehavior = AdjustmentBehavior;

[[nodiscard]] inline auto TryResolveCudaAdjustmentBehavior(const OperatorTypeId& type)
    -> std::optional<CudaAdjustmentBehavior> {
  return TryResolveAdjustmentBehavior(type);
}

[[nodiscard]] inline auto ResolveCudaAdjustmentBehavior(const OperatorTypeId& type)
    -> CudaAdjustmentBehavior {
  return ResolveAdjustmentBehavior(type);
}

[[nodiscard]] inline auto IsCudaLocalToneBehavior(CudaAdjustmentBehavior behavior) -> bool {
  return IsLocalToneBehavior(behavior);
}

}  // namespace altraw
