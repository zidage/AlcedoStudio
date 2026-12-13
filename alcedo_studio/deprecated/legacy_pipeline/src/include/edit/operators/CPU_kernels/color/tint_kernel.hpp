//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include "edit/operators/op_base.hpp"

namespace alcedo {

struct TintOpKernel : PointOpTag {
  inline void operator()(Pixel& p, OperatorParams& params) const {
    if (!params.tint_enabled_) return;
    p.g_ += params.tint_offset_;
  }
};
}  // namespace alcedo