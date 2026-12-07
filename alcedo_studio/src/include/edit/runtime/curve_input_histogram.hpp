//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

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
#include <vector>

#include "edit/graph/graph_ids.hpp"

/**
 * @file
 * @brief Histogram of the pixels at the input of the Curve adjustment of one Color Grade (TC3 of
 *        the Tone Curve editor plan, issue #888).
 *
 * The Curve adjustment runs per channel on the ACEScc values of the grade stage, after White
 * Balance, Exposure, Contrast, Whites, Blacks, Shadows, and Highlights (`ColorGradeCompileOrder`).
 * The histogram counts the red, green, and blue values at that point, on the axis of the curve:
 * 256 bins on [0, 1]. The scope histogram cannot give this: it reads the final display frame,
 * after the curve and the display transform.
 *
 * The grade pass of the requested Color Grade adds the bins on the device (`GradeExecutor`). When
 * the Local Laplacian stage (Shadows, Highlights) runs, it counts a sampled grid of that stage's
 * output before the mix. Otherwise it evaluates the Basic Tone adjustments (White Balance through
 * Blacks) on a sampled grid of the grade input. The renderer reads
 * the 768 counts after the render and gives them to the sink of the request. A render without a
 * request does no histogram work.
 *
 * The Vulkan and Metal kernels also write the curve input map: the red, green, and blue values of
 * each sample of the grid (color probe, #1388). The renderer reads it with the counts, so the
 * markers of the color probe on the curve read their points from the host copy, with no render.
 */
namespace alcedo {

/// Bins of each channel on the curve axis [0, 1].
inline constexpr std::uint32_t kCurveInputHistogramBins         = 256;
/// Red, green, and blue.
inline constexpr std::uint32_t kCurveInputHistogramChannelCount = 3;
/// Counts of one histogram: the red bins, then the green bins, then the blue bins.
inline constexpr std::uint32_t kCurveInputHistogramValueCount =
    kCurveInputHistogramBins * kCurveInputHistogramChannelCount;
/// Longest sampled edge. A larger grade input is sampled every N pixels in x and y, with the
/// smallest N that keeps both sampled edges at or below this length.
inline constexpr std::uint32_t kCurveInputHistogramSampleLongEdge = 1024;

/// Distance in pixels between two samples, in x and in y, for a grade input of this size.
[[nodiscard]] constexpr auto   CurveInputHistogramSampleStep(std::uint32_t width,
                                                             std::uint32_t height) -> std::uint32_t {
  const auto long_edge = std::max(width, height);
  if (long_edge <= kCurveInputHistogramSampleLongEdge) {
    return 1;
  }
  return (long_edge + kCurveInputHistogramSampleLongEdge - 1) / kCurveInputHistogramSampleLongEdge;
}

/// Sampled columns (or rows) of an edge of @p length pixels: the pixels 0, step, 2 * step, ...
[[nodiscard]] constexpr auto CurveInputHistogramSampledLength(std::uint32_t length,
                                                              std::uint32_t step) -> std::uint32_t {
  return (length + step - 1) / step;
}

/// Pixels that the histogram of a grade input of this size counts in each channel.
[[nodiscard]] constexpr auto CurveInputHistogramSampleCount(std::uint32_t width,
                                                            std::uint32_t height) -> std::uint64_t {
  const auto step = CurveInputHistogramSampleStep(width, height);
  return static_cast<std::uint64_t>(CurveInputHistogramSampledLength(width, step)) *
         CurveInputHistogramSampledLength(height, step);
}

/**
 * @brief Bin of one ACEScc value: floor(value * 256), limited to [0, 255].
 *
 * A value below 0 counts in bin 0 and a value at or above 1 in bin 255. A value that is not a
 * number counts in bin 0 (fmax returns its other operand). The CUDA, OpenCL, and Metal kernels use
 * the same operations, so they give the same bin for the same float value.
 */
[[nodiscard]] inline auto CurveInputHistogramBin(float value) -> std::uint32_t {
  const float scaled = std::fmin(std::fmax(value * 256.0f, 0.0f), 255.0f);
  return static_cast<std::uint32_t>(scaled);
}

/// Lowest and highest ACEScc value of the curve input map. A value outside is stored at the
/// nearer end; the curve axis [0, 1] lies well inside.
inline constexpr float         kCurveInputMapMinimum        = -0.5f;
inline constexpr float         kCurveInputMapMaximum        = 1.5f;
/// The largest code of a map value.
inline constexpr std::uint32_t kCurveInputMapMaxCode        = 65535;
/// Codes per ACEScc unit: 65535 / 2, exact in float.
inline constexpr float         kCurveInputMapCodeScale      = 32767.5f;
/// 32-bit words of one map sample: red | green << 16, then blue.
inline constexpr std::uint32_t kCurveInputMapWordsPerSample = 2;

/**
 * @brief 16-bit code of one ACEScc value in the curve input map:
 *        floor((value - kCurveInputMapMinimum) * kCurveInputMapCodeScale + 0.5), limited to
 *        [0, 65535].
 *
 * A value that is not a number gets code 0 (fmax returns its other operand). The Vulkan and Metal
 * kernels use the same operations. One code step is 3.1e-5 on the curve axis, far below one
 * histogram bin (1 / 256).
 */
[[nodiscard]] inline auto      CurveInputMapCode(float value) -> std::uint32_t {
  const float scaled =
      std::fmin(std::fmax((value - kCurveInputMapMinimum) * kCurveInputMapCodeScale, 0.0f),
                     static_cast<float>(kCurveInputMapMaxCode));
  return static_cast<std::uint32_t>(scaled + 0.5f);
}

/// The ACEScc value of a map code.
[[nodiscard]] inline auto CurveInputMapValue(std::uint32_t code) -> float {
  return kCurveInputMapMinimum + static_cast<float>(code) / kCurveInputMapCodeScale;
}

/// Size of the curve input map of a grade input: one sample per pixel of the sample grid.
struct CurveInputMapShape {
  /// The grade input that the grid samples.
  std::uint32_t source_width                                        = 0;
  std::uint32_t source_height                                       = 0;
  /// CurveInputHistogramSampleStep of the source.
  std::uint32_t step                                                = 1;
  /// Columns and rows of the grid.
  std::uint32_t width                                               = 0;
  std::uint32_t height                                              = 0;

  auto          operator==(const CurveInputMapShape&) const -> bool = default;
};

/// Shape of the curve input map of a grade input of @p width x @p height pixels.
[[nodiscard]] constexpr auto CurveInputMapShapeOf(std::uint32_t width, std::uint32_t height)
    -> CurveInputMapShape {
  const auto step = CurveInputHistogramSampleStep(width, height);
  return {width, height, step, CurveInputHistogramSampledLength(width, step),
          CurveInputHistogramSampledLength(height, step)};
}

/// Bytes of the device map of @p shape.
[[nodiscard]] constexpr auto CurveInputMapBytes(const CurveInputMapShape& shape) -> std::size_t {
  return static_cast<std::size_t>(shape.width) * shape.height * kCurveInputMapWordsPerSample *
         sizeof(std::uint32_t);
}

/**
 * @brief Host copy of the curve input map of one render (color probe, #1388).
 *
 * The values at the input of the Curve, on the curve axis, of each sample of the grid of
 * CurveInputHistogramSampleStep: the sample (column, row) is the grade input pixel
 * (column * step, row * step). The map covers the whole edit frame: image UV (0..1 over the
 * render reference) maps to the grade input in proportion.
 */
struct CurveInputMap {
  CurveInputMapShape         shape;
  /// kCurveInputMapWordsPerSample words per sample, row-major.
  std::vector<std::uint32_t> words;

  [[nodiscard]] auto         Valid() const -> bool {
    return shape.width > 0 && shape.height > 0 && shape.source_width > 0 &&
           shape.source_height > 0 && shape.step > 0 &&
           words.size() ==
               static_cast<std::size_t>(shape.width) * shape.height * kCurveInputMapWordsPerSample;
  }

  /// Red, green, and blue of the sample at @p column, @p row (inside the grid).
  [[nodiscard]] auto Sample(std::uint32_t column, std::uint32_t row) const -> std::array<float, 3> {
    const auto index =
        (static_cast<std::size_t>(row) * shape.width + column) * kCurveInputMapWordsPerSample;
    const auto first = words[index];
    return {CurveInputMapValue(first & 0xFFFFU), CurveInputMapValue(first >> 16U),
            CurveInputMapValue(words[index + 1] & 0xFFFFU)};
  }
};

/**
 * @brief The grid sample of image UV @p u, @p v: the grade input pixel of the point, then the
 *        nearest sample of the grid. Both coordinates are limited to [0, 1].
 * @pre @p map is Valid().
 */
[[nodiscard]] inline auto CurveInputMapCellOf(const CurveInputMap& map, float u, float v)
    -> std::array<std::uint32_t, 2> {
  const auto& shape = map.shape;
  const auto  cell  = [&shape](float position, std::uint32_t source,
                             std::uint32_t length) -> std::uint32_t {
    const float limited = std::clamp(position, 0.0f, 1.0f);
    const auto  pixel =
        std::min(static_cast<std::uint32_t>(limited * static_cast<float>(source)), source - 1U);
    return std::min((pixel + shape.step / 2U) / shape.step, length - 1U);
  };
  return {cell(u, shape.source_width, shape.width), cell(v, shape.source_height, shape.height)};
}

/**
 * @brief The curve input at image UV @p u, @p v: the mean of the 3 x 3 grid samples around the
 *        sample of the point (CurveInputMapCellOf), of those inside the grid.
 *
 * Returns nullopt when @p map is not Valid() or a coordinate is not finite.
 */
[[nodiscard]] inline auto SampleCurveInputMap(const CurveInputMap& map, float u, float v)
    -> std::optional<std::array<float, 3>> {
  if (!map.Valid() || !std::isfinite(u) || !std::isfinite(v)) {
    return std::nullopt;
  }
  const auto           center = CurveInputMapCellOf(map, u, v);
  std::array<float, 3> sum{};
  int                  count = 0;
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      const auto column = static_cast<std::int64_t>(center[0]) + dx;
      const auto row    = static_cast<std::int64_t>(center[1]) + dy;
      if (column < 0 || row < 0 || column >= map.shape.width || row >= map.shape.height) {
        continue;
      }
      const auto value =
          map.Sample(static_cast<std::uint32_t>(column), static_cast<std::uint32_t>(row));
      for (std::size_t channel = 0; channel < sum.size(); ++channel) {
        sum[channel] += value[channel];
      }
      ++count;
    }
  }
  for (auto& channel : sum) {
    channel /= static_cast<float>(count);
  }
  return sum;
}

/**
 * @brief Counts of one render for the curve input of one Color Grade.
 *
 * The identity fields are the frame metadata of the render, so the receiver can drop a result of
 * an image that it no longer shows.
 */
struct CurveInputHistogram {
  NodeId                               grade_id;
  std::uint64_t                        image_identity          = 0;
  std::uint64_t                        session_epoch           = 0;
  std::uint64_t                        presentation_request_id = 0;
  /// Pixels counted in each channel.
  std::uint64_t                        sample_count            = 0;
  /// kCurveInputHistogramValueCount counts (red, green, blue). Empty when the render did not
  /// evaluate the Color Grade: the plan does not have it.
  std::vector<std::uint32_t>           counts;
  /// The curve input map of the same samples; null when the backend writes no map (CUDA,
  /// OpenCL) or the render did not evaluate the Color Grade. Shared, so a copy of the result is
  /// cheap.
  std::shared_ptr<const CurveInputMap> input_map = nullptr;

  [[nodiscard]] auto                   Evaluated() const -> bool { return !counts.empty(); }
};

/**
 * @brief Receiver of the curve input histogram of each render that has a request.
 *
 * Called on the render thread after the photo frame of the render was presented. The
 * implementation must not block on the render thread; it moves the result to its own thread.
 */
class ICurveInputHistogramSink {
 public:
  virtual ~ICurveInputHistogramSink()                                    = default;
  virtual void PublishCurveInputHistogram(CurveInputHistogram histogram) = 0;
};

/**
 * @brief The Color Grade whose curve input an editor render also counts, and its receiver.
 *
 * Presentation state of one render request, as MaskCoverageProbe is. It is not part of the
 * document, the plan, or any result key, so it changes no photo pixel, cache entry, or history
 * entry. Only a render of the whole edit frame carries it: the histogram of a viewport region is
 * not the histogram of the image.
 */
struct CurveInputHistogramRequest {
  NodeId                                    grade_id;
  std::shared_ptr<ICurveInputHistogramSink> sink;

  auto operator==(const CurveInputHistogramRequest&) const -> bool = default;
};

/**
 * @brief What the grade pass of one render did for a CurveInputHistogramRequest.
 *
 * Created by the renderer with @ref grade_id set. The grade pass of that Color Grade records the
 * histogram into the workspace value CurveInputHistogramCountsId and sets @ref recorded. Owner:
 * the render call; lifetime: one render.
 */
struct CurveInputHistogramRecord {
  NodeId                            grade_id;
  bool                              recorded     = false;
  std::uint64_t                     sample_count = 0;
  /// Set when the grade pass also wrote the curve input map (CurveInputMapId).
  std::optional<CurveInputMapShape> map          = std::nullopt;
};

/// Workspace value that holds the device counts of Color Grade @p grade_id.
[[nodiscard]] inline auto CurveInputHistogramCountsId(const NodeId& grade_id) -> GraphValueId {
  return GraphValueId{grade_id, PortId{"runtime.curve_input_histogram"}};
}

/// Workspace value that holds the device curve input map of Color Grade @p grade_id.
[[nodiscard]] inline auto CurveInputMapId(const NodeId& grade_id) -> GraphValueId {
  return GraphValueId{grade_id, PortId{"runtime.curve_input_map"}};
}

/// Workspace value that holds the parameter offsets that the histogram kernel evaluates.
[[nodiscard]] inline auto CurveInputHistogramOrderId(const NodeId& grade_id) -> GraphValueId {
  return GraphValueId{grade_id, PortId{"runtime.curve_input_order"}};
}

/**
 * @brief Read the counts that the grade pass recorded for @p grade_id.
 *
 * @tparam Device Render device with Workspace() and CommandContext().
 * @pre The render that recorded them was submitted. The backend download waits for its work.
 * @throws std::runtime_error when the workspace has no counts for @p grade_id, or from the
 *         backend download.
 */
template <class Device>
[[nodiscard]] auto ReadCurveInputHistogramCounts(Device& device, const NodeId& grade_id)
    -> std::vector<std::uint32_t> {
  auto&       workspace = device.Workspace();
  const auto* buffer    = workspace.Values().Find(CurveInputHistogramCountsId(grade_id));
  if (buffer == nullptr) {
    throw std::runtime_error("Curve input histogram: the render recorded no counts");
  }
  std::vector<std::uint32_t> counts(kCurveInputHistogramValueCount, 0U);
  workspace.Device().DownloadBufferRange(*buffer, 0, std::as_writable_bytes(std::span(counts)),
                                         device.CommandContext());
  return counts;
}

/**
 * @brief Read the curve input map that the grade pass recorded for @p grade_id, of @p shape.
 *
 * @tparam Device Render device with Workspace() and CommandContext().
 * @pre The render that recorded it was submitted. The backend download waits for its work.
 * @throws std::runtime_error when the workspace has no map for @p grade_id, or from the backend
 *         download.
 */
template <class Device>
[[nodiscard]] auto ReadCurveInputMap(Device& device, const NodeId& grade_id,
                                     const CurveInputMapShape& shape)
    -> std::shared_ptr<const CurveInputMap> {
  auto&       workspace = device.Workspace();
  const auto* buffer    = workspace.Values().Find(CurveInputMapId(grade_id));
  if (buffer == nullptr) {
    throw std::runtime_error("Curve input map: the render recorded no map");
  }
  auto map   = std::make_shared<CurveInputMap>();
  map->shape = shape;
  map->words.assign(CurveInputMapBytes(shape) / sizeof(std::uint32_t), 0U);
  if (!map->words.empty()) {
    workspace.Device().DownloadBufferRange(
        *buffer, 0, std::as_writable_bytes(std::span(map->words)), device.CommandContext());
  }
  return map;
}

}  // namespace alcedo
