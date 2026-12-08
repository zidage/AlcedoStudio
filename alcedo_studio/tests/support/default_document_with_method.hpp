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
 * A test uses this document when it needs a method other than ALDRT, the default method: for
 * example @ref DrtMethod::Aces20 for the ACES 2.0 kernel.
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
