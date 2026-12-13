//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

#include "edit/graph/graph_ids.hpp"

/**
 * @file
 * @brief Pipeline point sample: the mean of a 5 x 5 pixel square of one pipeline value at a point
 *        of the edit frame (EY1 of the eyedropper plan, issue #1457).
 *
 * An eyedropper reads the value that its adjustment reads. The color probe (#1388) reads the
 * display frame, after the display transform, so it cannot give these values. The three stages:
 *
 * - DevelopCameraRgb: `geometry:scene_source`, the linear camera RGB before the camera color
 *   matrix (the RAW white balance reads it).
 * - GradeInput: the input of a named Color Grade, in ACEScc AP1, before its first adjustment (the
 *   CAT02 white balance of that Color Grade reads it). It includes the output of each earlier
 *   Color Grade with its mask and mix.
 * - GradeHlsInput: the input of the HLS adjustment of a named Color Grade, in ACEScc AP1: the
 *   input after Basic Tone, Local Laplacian (its output before the mix), and Curve.
 *
 * The sample is presentation state of one render, like the curve input histogram: it is not part
 * of the document, the plan, or a result key, and it changes no photo pixel, cache entry, or
 * history entry. The grade pass (or, for DevelopCameraRgb, the plan executor) records the square
 * into the workspace value PipelinePointSampleSumsId. The renderer reads the sums after the render
 * and gives the mean, or the reason of a failure, to the sink of the request.
 */
namespace alcedo {

/// The pipeline value that a point sample reads.
enum class PipelineSampleStage : std::uint8_t {
  /// `geometry:scene_source`: linear camera RGB before the camera color matrix.
  DevelopCameraRgb,
  /// The input of a Color Grade (ACEScc AP1), before its CAT02 white balance.
  GradeInput,
  /// The input of the HLS adjustment of a Color Grade (ACEScc AP1).
  GradeHlsInput,
};

/// Text of @p stage for logs and failure reasons.
[[nodiscard]] constexpr auto PipelineSampleStageName(PipelineSampleStage stage)
    -> std::string_view {
  switch (stage) {
    case PipelineSampleStage::DevelopCameraRgb:
      return "camera RGB";
    case PipelineSampleStage::GradeInput:
      return "Color Grade input";
    case PipelineSampleStage::GradeHlsInput:
      return "HLS input";
  }
  return "unknown stage";
}

/// Whether @p stage reads a value of one Color Grade (it needs a grade id).
[[nodiscard]] constexpr auto PipelineSampleStageNamesGrade(PipelineSampleStage stage) -> bool {
  return stage != PipelineSampleStage::DevelopCameraRgb;
}

/// Pixels from the point pixel to the edge of the square: 2 gives 5 x 5 pixels.
inline constexpr std::uint32_t kPipelinePointSampleRadius = 2;
/// Pixels of a square that lies inside the image.
inline constexpr std::uint32_t kPipelinePointSampleSquareSize =
    (2 * kPipelinePointSampleRadius + 1) * (2 * kPipelinePointSampleRadius + 1);
/// Floats that the kernel writes: the sums of red, green, and blue, then the pixel count.
inline constexpr std::uint32_t    kPipelinePointSampleSumCount = 4;

/// Failure reason when the plan has no compiled Color Grade with the requested id.
inline constexpr std::string_view kPipelinePointSampleGradeNotInPlan =
    "the Color Grade is not in the execution plan";

/**
 * @brief Pixel of the point on an edge of @p length pixels: floor(position * length), limited to
 *        [0, length - 1]. A position that is not finite gives pixel 0.
 * @pre @p length > 0.
 */
[[nodiscard]] inline auto PipelinePointSamplePixel(float position, std::uint32_t length)
    -> std::uint32_t {
  if (!std::isfinite(position)) {
    return 0;
  }
  const double scaled = std::floor(static_cast<double>(std::clamp(position, 0.0F, 1.0F)) *
                                   static_cast<double>(length));
  return std::min(static_cast<std::uint32_t>(scaled), length - 1U);
}

/// Mean of the square of one render. The receiver compares the stage, the Color Grade, and the
/// point with its current state before it applies the result.
struct PipelinePointSample {
  PipelineSampleStage  stage = PipelineSampleStage::DevelopCameraRgb;
  /// The requested Color Grade; empty for DevelopCameraRgb.
  NodeId               grade_id;
  /// The requested point: UV over the edit frame, 0..1.
  float                u = 0.0F;
  float                v = 0.0F;
  /// Mean of the pixels of the square inside the image, in the encoding of the stage.
  std::array<float, 3> rgb{};
  /// Pixels of the square inside the image: kPipelinePointSampleSquareSize, or fewer at an edge.
  std::uint32_t        pixel_count = 0;
};

/// Why a render gave no sample for a request.
struct PipelinePointSampleFailure {
  PipelineSampleStage stage = PipelineSampleStage::DevelopCameraRgb;
  NodeId              grade_id;
  float               u = 0.0F;
  float               v = 0.0F;
  std::string         reason;
};

/**
 * @brief Receiver of the point sample of a render.
 *
 * The renderer calls one of the two functions once for each render that carries a request:
 * PublishPipelinePointSample after the photo frame of the render was presented, or
 * PublishPipelinePointSampleFailure when the plan has no value of the request or the render
 * failed. Called on the render thread; the implementation must not block and moves the result to
 * its own thread.
 */
class IPipelinePointSampleSink {
 public:
  virtual ~IPipelinePointSampleSink()                                                = default;
  virtual void PublishPipelinePointSample(PipelinePointSample sample)                = 0;
  virtual void PublishPipelinePointSampleFailure(PipelinePointSampleFailure failure) = 0;
};

/**
 * @brief The point that a render also samples, and its receiver.
 *
 * Presentation state of one render request, as CurveInputHistogramRequest is. Only an interactive
 * render of the whole edit frame carries it: the pixel of a point in a viewport region frame or a
 * Detail patch is not the pixel of the edit frame.
 */
struct PipelinePointSampleRequest {
  PipelineSampleStage                       stage = PipelineSampleStage::DevelopCameraRgb;
  /// The Color Grade of GradeInput and GradeHlsInput; empty for DevelopCameraRgb.
  NodeId                                    grade_id;
  /// UV over the edit frame, 0..1.
  float                                     u = 0.0F;
  float                                     v = 0.0F;
  std::shared_ptr<IPipelinePointSampleSink> sink;

  auto operator==(const PipelinePointSampleRequest&) const -> bool = default;
};

/**
 * @brief What one render did for a PipelinePointSampleRequest.
 *
 * Created by the renderer from the request. The plan executor (DevelopCameraRgb) or the grade pass
 * of @ref grade_id records the square into PipelinePointSampleSumsId and sets @ref recorded. Owner:
 * the render call; lifetime: one render.
 */
struct PipelinePointSampleRecord {
  PipelineSampleStage       stage = PipelineSampleStage::DevelopCameraRgb;
  NodeId                    grade_id;
  float                     u        = 0.0F;
  float                     v        = 0.0F;
  bool                      recorded = false;

  /// The record of @p request, not yet recorded.
  [[nodiscard]] static auto Of(const PipelinePointSampleRequest& request)
      -> PipelinePointSampleRecord {
    return {request.stage, request.grade_id, request.u, request.v, false};
  }
  /// Whether the grade pass of @p grade_id records this sample.
  [[nodiscard]] auto ReadsGrade(const NodeId& id) const -> bool {
    return PipelineSampleStageNamesGrade(stage) && grade_id == id;
  }
};

/// Workspace value that holds the device sums of the point sample of a render.
[[nodiscard]] inline auto PipelinePointSampleSumsId() -> GraphValueId {
  return GraphValueId{NodeId{"runtime.pipeline_point_sample"}, PortId{"sums"}};
}

/// Workspace value that holds the parameter offsets that the point sample kernel evaluates.
[[nodiscard]] inline auto PipelinePointSampleOrderId() -> GraphValueId {
  return GraphValueId{NodeId{"runtime.pipeline_point_sample"}, PortId{"order"}};
}

/**
 * @brief The sample of @p record from the device sums: the sums divided by the pixel count.
 *
 * Returns nullopt when the count is 0 (no pixel of the square lies inside the image).
 */
[[nodiscard]] inline auto PipelinePointSampleFromSums(
    const PipelinePointSampleRecord&                       record,
    const std::array<float, kPipelinePointSampleSumCount>& sums)
    -> std::optional<PipelinePointSample> {
  const auto count = static_cast<std::uint32_t>(sums[3]);
  if (count == 0U) {
    return std::nullopt;
  }
  PipelinePointSample sample;
  sample.stage       = record.stage;
  sample.grade_id    = record.grade_id;
  sample.u           = record.u;
  sample.v           = record.v;
  sample.pixel_count = count;
  for (std::size_t channel = 0; channel < sample.rgb.size(); ++channel) {
    sample.rgb[channel] = sums[channel] / static_cast<float>(count);
  }
  return sample;
}

/**
 * @brief Read the sums that the render recorded.
 *
 * @tparam Device Render device with Workspace() and CommandContext().
 * @pre The render that recorded them was submitted. The backend download waits for its work.
 * @throws std::runtime_error when the workspace has no sums, or from the backend download.
 */
template <class Device>
[[nodiscard]] auto ReadPipelinePointSampleSums(Device& device)
    -> std::array<float, kPipelinePointSampleSumCount> {
  auto&       workspace = device.Workspace();
  const auto* buffer    = workspace.Values().Find(PipelinePointSampleSumsId());
  if (buffer == nullptr) {
    throw std::runtime_error("Pipeline point sample: the render recorded no sums");
  }
  std::array<float, kPipelinePointSampleSumCount> sums{};
  workspace.Device().DownloadBufferRange(*buffer, 0, std::as_writable_bytes(std::span(sums)),
                                         device.CommandContext());
  return sums;
}

}  // namespace alcedo
