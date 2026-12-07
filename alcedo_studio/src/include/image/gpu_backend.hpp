//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.
#pragma once

namespace alcedo {

/// The GPU backend of an image or a pipeline: Vulkan, the only GPU backend (#1408). `None` is an
/// image without a GPU copy or an executor without a backend.
enum class GpuBackendKind {
  None,
  Vulkan,
};

}  // namespace alcedo
