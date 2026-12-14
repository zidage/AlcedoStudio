//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once
#include "edit/operators/op_base.hpp"

namespace alcedo {
struct BlackOpKernel : PointOpTag {
  inline void operator()(Pixel& p, OperatorParams& params) const {
    if (params.black_enabled_) {
      p.r_ = p.r_ * params.slope_ + params.black_point_;
      p.g_ = p.g_ * params.slope_ + params.black_point_;
      p.b_ = p.b_ * params.slope_ + params.black_point_;
    }
  }
};
}  // namespace alcedo