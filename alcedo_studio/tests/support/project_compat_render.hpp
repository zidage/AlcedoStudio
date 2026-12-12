//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// Render committed history from the compatibility fixtures through the Vulkan batch executor.

#pragma once

#include <gtest/gtest.h>

#include <memory>
#include <mutex>
#include <opencv2/core/mat.hpp>

#include "app/image_pool_service.hpp"
#include "app/pipeline_service.hpp"
#include "edit/pipeline/pipeline_executor.hpp"
#include "edit/runtime/pipeline_apply_request.hpp"
#include "image/image.hpp"
#include "image/image_buffer.hpp"
#include "io/image/image_loader.hpp"
#include "support/default_document_render_backend.hpp"

namespace alcedo::test {

inline constexpr int kCompatibilityRenderMaxEdge = 512;

/// Render the committed history of @p element_id and return the display pixels in host memory.
inline auto RenderCommittedElement(PipelineMgmtService& pipelines, ImagePoolService& pool,
                                   sl_element_id_t element_id, image_id_t image_id) -> cv::Mat {
  auto image = pool.Read<std::shared_ptr<Image>>(
      image_id, [](const std::shared_ptr<Image>& img) { return img; });
  if (image == nullptr) {
    ADD_FAILURE() << "Image " << image_id << " is not in the pool";
    return {};
  }
  const auto snapshot = pipelines.AcquireCommittedSnapshot(element_id);
  if (snapshot == nullptr) {
    ADD_FAILURE() << "Element " << element_id << " has no committed snapshot";
    return {};
  }
  PipelineApplyRequest request;
  request.geometry.resolution.max_edge = kCompatibilityRenderMaxEdge;
  request.geometry.resolution.quality  = RenderQuality::Export;
  request.decode_res                   = DecodeRes::QUARTER;
  request.role                         = ExecutorRole::Batch;
  request.require_host_output          = true;

  auto bytes                           = ByteBufferLoader::LoadFromImage(image);
  if (bytes == nullptr) {
    ADD_FAILURE() << "Source bytes of image " << image_id << " cannot be read";
    return {};
  }
  auto                         input    = std::make_shared<ImageBuffer>(std::move(*bytes));
  auto                         executor = MakeDefaultDocumentRenderExecutor(ExecutorRole::Batch);
  std::shared_ptr<ImageBuffer> result;
  {
    std::unique_lock<std::mutex> render_lock(executor->GetRenderLock());
    result = executor->Apply(*snapshot, input, request);
  }
  if (result == nullptr || !result->cpu_data_valid_) {
    ADD_FAILURE() << "The render of element " << element_id << " returned no host pixels";
    return {};
  }
  return result->GetCPUData();
}

}  // namespace alcedo::test
