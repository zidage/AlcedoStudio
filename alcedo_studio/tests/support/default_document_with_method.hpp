//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <utility>

#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"

namespace alcedo::test {

/**
 * The default RAW document with the display transform @p method and the other default DRT values.
 *
 * ALDRT, the default method, renders on Vulkan only (aldrt_display_transform_plan.md, phase AL4).
 * A test that renders on OpenCL, CUDA, or Metal uses this document: with @ref DrtMethod::Aces20
 * when it checks a stage in front of the display transform (Develop, Color Grade, masks, LUTs,
 * caches, geometry), and with @ref DrtMethod::OpenDrt when it checks the OpenDRT kernel or the
 * OpenDRT rendering of before (phase AL5 archives those tests with the OpenDRT code).
 */
[[nodiscard]] inline auto CreateDefaultPipelineDocumentWithMethod(DrtMethod method)
    -> PipelineDocument {
  auto document  = CreateDefaultPipelineDocument();
  auto payload   = document.Drt()->Params().Params();
  payload.method = method;
  document.Drt()->Params().ReplaceParams(std::move(payload));
  return document;
}

}  // namespace alcedo::test
