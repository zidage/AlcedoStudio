//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <memory>
#include <optional>
#include <stdexcept>

#include "edit/geometry/types.hpp"
#include "edit/graph/graph_ids.hpp"
#include "ui/edit_viewer/frame_sink.hpp"
#include "ui/edit_viewer/mask_coverage_sink.hpp"

namespace alcedo {

class ImageBuffer;

/**
 * @brief Native present and host download for one render backend.
 *
 * Specializations own GPU copies, signaling, and sink mapping: the photo frame (IFrameSink) and
 * the AI Mask coverage display (IMaskCoverageSink, SM8.5). The primary template fails explicitly
 * and does not substitute another backend.
 *
 * Each operation takes the region of the image to present or download: the requested render
 * inside a render that a region frame enlarged for its neighborhood operations
 * (ExecutionPlan::output_region, #1492). nullopt, or a region of the whole image, takes the whole
 * image.
 *
 * @tparam Backend Render backend.
 */
template <class Backend>
struct FramePresenter {
  template <class Device>
  static void Present(Device&, const GraphValueId&, IFrameSink&, const FrameCompletionSubmission&,
                      const ViewerDisplayConfig&, const std::optional<RectI>& = std::nullopt) {
    throw std::runtime_error("FramePresenter: present is not implemented for this backend");
  }

  template <class Device, class Target>
  static auto PresentMaskCoverage(Device&, const Target&, const MaskCoveragePresentation&,
                                  IMaskCoverageSink&, const std::optional<RectI>& = std::nullopt)
      -> MaskCoveragePublication {
    throw std::runtime_error(
        "FramePresenter: coverage presentation is not implemented for this backend");
  }

  template <class Device>
  static auto Download(Device&, const GraphValueId&, const std::optional<RectI>& = std::nullopt)
      -> std::shared_ptr<ImageBuffer> {
    throw std::runtime_error("FramePresenter: host download is not implemented for this backend");
  }
};

}  // namespace alcedo
