//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <memory>

#include "edit/pipeline/pipeline_accelerator.hpp"
#include "edit/pipeline/pipeline_executor.hpp"

namespace alcedo::test {

/// The backend of a test that renders a default document, or a document of before ALDRT that reads
/// as ALDRT: ALDRT renders on Vulkan only (aldrt_display_transform_plan.md, phase AL4).
inline constexpr AcceleratorBackendPreference kDefaultDocumentRenderBackend =
    AcceleratorBackendPreference::Vulkan;

/// A pipeline executor of @p role on @ref kDefaultDocumentRenderBackend.
[[nodiscard]] inline auto MakeDefaultDocumentRenderExecutor(ExecutorRole role)
    -> std::shared_ptr<PipelineExecutor> {
  auto executor = std::make_shared<PipelineExecutor>(role);
  executor->SetAcceleratorBackendPreference(kDefaultDocumentRenderBackend);
  return executor;
}

}  // namespace alcedo::test
