//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "cuda/prng.hpp"

namespace alcedo::cuda {

auto PrngSelfCheckValue(std::uint64_t seed) -> std::uint64_t {
  return CounterHash(seed, 0ULL, 0ULL);
}

}  // namespace alcedo::cuda
