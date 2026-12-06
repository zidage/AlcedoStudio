//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "edit/scope/scope_analyzer.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

#include "color/color_encoding_catalog.hpp"

#ifdef HAVE_CUDA
#include <cuda_runtime_api.h>

#include "edit/scope/detail/scope_cuda_shared.cuh"
#endif

#ifdef HAVE_METAL
#include "edit/scope/detail/scope_metal_shared.hpp"
#endif

#ifdef HAVE_OPENCL
#include "edit/scope/detail/scope_opencl_shared.hpp"
#include "opencl/opencl_context.hpp"
#endif

#ifdef HAVE_VULKAN
#include <span>

#include "edit/scope/detail/scope_vulkan_shared.hpp"
#endif

namespace alcedo {
namespace {

class NullScopeAnalyzer final : public IScopeAnalyzer {
 public:
  void SubmitFrame(const FinalDisplayFrameView&, const ScopeRequest&) override {}

  auto GetLatestOutput() -> ScopeOutputSet override { return {}; }

  void ResizeResources(const ScopeRequest&) override {}

  void ReleaseResources() override {}
};

class CompositeScopeAnalyzer final : public IScopeAnalyzer {
 public:
  explicit CompositeScopeAnalyzer(std::vector<std::shared_ptr<IScopeAnalyzer>> analyzers)
      : analyzers_(std::move(analyzers)) {}

  void SubmitFrame(const FinalDisplayFrameView& frame, const ScopeRequest& request) override {
    for (const auto& analyzer : analyzers_) {
      if (analyzer) {
        analyzer->SubmitFrame(frame, request);
      }
    }
  }

  auto GetLatestOutput() -> ScopeOutputSet override {
    ScopeOutputSet latest;
    for (const auto& analyzer : analyzers_) {
      if (!analyzer) {
        continue;
      }
      ScopeOutputSet output = analyzer->GetLatestOutput();
      if (output.generation > latest.generation) {
        latest = std::move(output);
      }
    }
    return latest;
  }

  void ResizeResources(const ScopeRequest& request) override {
    for (const auto& analyzer : analyzers_) {
      if (analyzer) {
        analyzer->ResizeResources(request);
      }
    }
  }

  void ReleaseResources() override {
    for (const auto& analyzer : analyzers_) {
      if (analyzer) {
        analyzer->ReleaseResources();
      }
    }
  }
  auto StageFrame(const FinalDisplayFrameView& frame, const ScopeRequest& request)
      -> FinalDisplayFrameView override {
    FinalDisplayFrameView staged = frame;
    for (const auto& analyzer : analyzers_) {
      if (analyzer) {
        staged = analyzer->StageFrame(staged, request);
      }
    }
    return staged;
  }

  /// A type that any analyzer computes; a frame of a backend without it adds no plot.
  [[nodiscard]] auto SupportedScopeMask() const -> uint32_t override {
    uint32_t mask = 0U;
    for (const auto& analyzer : analyzers_) {
      if (analyzer) {
        mask |= analyzer->SupportedScopeMask();
      }
    }
    return mask;
  }

  /// Whether any analyzer reads probe values (#1388).
  [[nodiscard]] auto SupportsProbeSampling() const -> bool override {
    return std::any_of(analyzers_.begin(), analyzers_.end(), [](const auto& analyzer) {
      return analyzer && analyzer->SupportsProbeSampling();
    });
  }

  /// The values of the analyzer that staged @p frame: each analyzer reads only frames of its own
  /// backend and returns nothing for the others.
  auto SampleProbes(const FinalDisplayFrameView& frame, const std::vector<ScopeProbePixel>& pixels)
      -> std::vector<ScopeProbeValue> override {
    for (const auto& analyzer : analyzers_) {
      if (!analyzer || !analyzer->SupportsProbeSampling()) {
        continue;
      }
      std::vector<ScopeProbeValue> values = analyzer->SampleProbes(frame, pixels);
      if (!values.empty()) {
        return values;
      }
    }
    return {};
  }

  /// The host copy of the analyzer that staged @p frame.
  auto ReadProbeImage(const FinalDisplayFrameView& frame)
      -> std::shared_ptr<const ScopeProbeImage> override {
    for (const auto& analyzer : analyzers_) {
      if (!analyzer || !analyzer->SupportsProbeSampling()) {
        continue;
      }
      auto image = analyzer->ReadProbeImage(frame);
      if (image) {
        return image;
      }
    }
    return nullptr;
  }

  void ReleaseProbeImages() override {
    for (const auto& analyzer : analyzers_) {
      if (analyzer) {
        analyzer->ReleaseProbeImages();
      }
    }
  }

 private:
  std::vector<std::shared_ptr<IScopeAnalyzer>> analyzers_;
};

constexpr float kHistogramClipWarningRatio = 0.02f;

auto            HistogramTailBins(int bins) -> int {
  if (bins <= 0) {
    return 0;
  }
  return std::clamp(bins / 64, 1, 4);
}

auto AverageTailRatio(const std::vector<uint32_t>& counts, int bins, int tail_bins,
                      bool highlight_tail) -> float {
  if (bins <= 0 || tail_bins <= 0 || counts.size() < static_cast<size_t>(bins * 3)) {
    return 0.0f;
  }

  float max_ratio = 0.0f;
  for (int channel = 0; channel < 3; ++channel) {
    const size_t channel_offset = static_cast<size_t>(channel) * static_cast<size_t>(bins);
    uint64_t     total_count    = 0U;
    uint64_t     tail_count     = 0U;
    for (int bin = 0; bin < bins; ++bin) {
      const uint32_t count = counts[channel_offset + static_cast<size_t>(bin)];
      total_count += static_cast<uint64_t>(count);
      const bool in_tail = highlight_tail ? (bin >= bins - tail_bins) : (bin < tail_bins);
      if (in_tail) {
        tail_count += static_cast<uint64_t>(count);
      }
    }
    if (total_count > 0U) {
      max_ratio =
          std::max(max_ratio, static_cast<float>(tail_count) / static_cast<float>(total_count));
    }
  }

  return max_ratio;
}

auto NormalizeWaveformToUnitRange(const std::vector<float>& rgba, int width, int height)
    -> ScopeWaveformRenderData {
  ScopeWaveformRenderData data;
  if (width <= 0 || height <= 0 ||
      rgba.size() < static_cast<size_t>(width) * static_cast<size_t>(height) * 4U) {
    return data;
  }

  float        max_value   = 0.0f;
  const size_t pixel_count = static_cast<size_t>(width) * static_cast<size_t>(height);
  for (size_t pixel = 0; pixel < pixel_count; ++pixel) {
    const size_t index = pixel * 4U;
    max_value          = std::max({max_value, rgba[index], rgba[index + 1U], rgba[index + 2U]});
  }
  if (max_value <= std::numeric_limits<float>::epsilon()) {
    max_value = 1.0f;
  }

  data.width  = width;
  data.height = height;
  data.rgba.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4U, 0.0f);
  for (size_t i = 0; i < data.rgba.size(); ++i) {
    data.rgba[i] = std::clamp(rgba[i] / max_value, 0.0f, 1.0f);
  }
  data.valid = true;
  return data;
}

auto NormalizeWaveformCountsToUnitRange(const std::vector<uint32_t>& rgba, int width, int height)
    -> ScopeWaveformRenderData {
  if (width <= 0 || height <= 0 ||
      rgba.size() < static_cast<size_t>(width) * static_cast<size_t>(height) * 4U) {
    return {};
  }

  std::vector<float> waveform(rgba.size(), 0.0f);
  for (size_t i = 0; i < rgba.size(); ++i) {
    waveform[i] = static_cast<float>(rgba[i]);
  }
  return NormalizeWaveformToUnitRange(waveform, width, height);
}

/// Bytes of the packed RGBA8 Overview of @p output; 0 without a size.
[[maybe_unused]] auto OverviewBytes(const ScopeOutputSet& output) -> size_t {
  if (output.overview_width <= 0 || output.overview_height <= 0) {
    return 0U;
  }
  return static_cast<size_t>(output.overview_width) * static_cast<size_t>(output.overview_height) *
         4U;
}

#ifdef HAVE_METAL
/// The packed uint4 cells of a waveform or parade count image of @p width x @p height cells,
/// read from the rows of @p resource.
auto ReadMetalCountRows(const scope::metal_detail::MetalLinearImageResource& resource, int width,
                        int height) -> std::vector<uint32_t> {
  std::vector<uint32_t> rgba(static_cast<size_t>(width) * static_cast<size_t>(height) * 4U, 0U);
  const size_t          row_bytes = static_cast<size_t>(width) * sizeof(uint32_t) * 4U;
  const auto*           src_bytes = static_cast<const std::byte*>(resource.buffer->contents());
  for (int y = 0; y < height; ++y) {
    std::memcpy(rgba.data() + static_cast<size_t>(y) * static_cast<size_t>(width) * 4U,
                src_bytes + static_cast<size_t>(y) * resource.row_bytes, row_bytes);
  }
  return rgba;
}
#endif

#ifdef HAVE_VULKAN
/// The normalized density of a waveform or parade count image of @p width x @p height uint4
/// cells. The analyzer writes packed rows (row_bytes = width * 16); other rows read nothing.
auto ReadVulkanCounts(const SharedGpuImageHandle& image, int width, int height)
    -> ScopeWaveformRenderData {
  if (width <= 0 || height <= 0) {
    return {};
  }
  const auto* resource =
      static_cast<const scope::vulkan_detail::VulkanReadbackResource*>(image.resource.get());
  std::vector<uint32_t> rgba(static_cast<size_t>(width) * static_cast<size_t>(height) * 4U, 0U);
  if (resource == nullptr ||
      resource->row_bytes != static_cast<size_t>(width) * 4U * sizeof(uint32_t) ||
      !resource->Read(std::as_writable_bytes(std::span(rgba)))) {
    return {};
  }
  return NormalizeWaveformCountsToUnitRange(rgba, width, height);
}
#endif

/// The luma weights the Vectorscope of @p output used.
[[maybe_unused]] auto VectorscopeLumaOf(const ScopeOutputSet& output) -> ScopeVectorscopeLuma {
  return {output.vectorscope_luma_red, output.vectorscope_luma_blue};
}

/// Cells of the Vectorscope of @p output; 0 without a size.
[[maybe_unused]] auto VectorscopeCells(const ScopeOutputSet& output) -> size_t {
  if (output.vectorscope_size <= 0) {
    return 0U;
  }
  return static_cast<size_t>(output.vectorscope_size) *
         static_cast<size_t>(output.vectorscope_size);
}

[[maybe_unused]] auto MakeOverview(std::vector<uint8_t> rgba, const ScopeOutputSet& output)
    -> ScopeOverviewRenderData {
  ScopeOverviewRenderData data;
  data.width  = output.overview_width;
  data.height = output.overview_height;
  data.rgba   = std::move(rgba);
  data.valid  = true;
  return data;
}

}  // namespace

#ifdef HAVE_CUDA
auto CreateCudaScopeAnalyzer() -> std::shared_ptr<IScopeAnalyzer>;
#endif

#ifndef HAVE_METAL
auto CreateMetalScopeAnalyzer() -> std::shared_ptr<IScopeAnalyzer> {
  return std::make_shared<NullScopeAnalyzer>();
}
#endif

#ifndef HAVE_OPENCL
auto CreateOpenClScopeAnalyzer() -> std::shared_ptr<IScopeAnalyzer> {
  return std::make_shared<NullScopeAnalyzer>();
}
#endif

#ifndef HAVE_VULKAN
auto CreateVulkanScopeAnalyzer() -> std::shared_ptr<IScopeAnalyzer> {
  return std::make_shared<NullScopeAnalyzer>();
}
#endif

auto CreateDefaultScopeAnalyzer() -> std::shared_ptr<IScopeAnalyzer> {
  std::vector<std::shared_ptr<IScopeAnalyzer>> analyzers;
#ifdef HAVE_CUDA
  analyzers.push_back(CreateCudaScopeAnalyzer());
#endif
#ifdef HAVE_OPENCL
  analyzers.push_back(CreateOpenClScopeAnalyzer());
#endif
#ifdef HAVE_METAL
  analyzers.push_back(CreateMetalScopeAnalyzer());
#endif
#ifdef HAVE_VULKAN
  analyzers.push_back(CreateVulkanScopeAnalyzer());
#endif
  if (analyzers.empty()) {
    return std::make_shared<NullScopeAnalyzer>();
  }
  if (analyzers.size() == 1U) {
    return analyzers.front();
  }
  return std::make_shared<CompositeScopeAnalyzer>(std::move(analyzers));
}

auto BuildScopeHistogramRenderData(const std::vector<uint32_t>& counts, int bins)
    -> ScopeHistogramRenderData {
  ScopeHistogramRenderData data;
  if (bins <= 0 || counts.size() < static_cast<size_t>(bins) * 3U) {
    return data;
  }

  data.bins                         = bins;
  data.clip_tail_bins               = HistogramTailBins(bins);
  data.shadow_clip_ratio            = AverageTailRatio(counts, bins, data.clip_tail_bins, false);
  data.highlight_clip_ratio         = AverageTailRatio(counts, bins, data.clip_tail_bins, true);
  data.shadow_clip_warning          = data.shadow_clip_ratio >= kHistogramClipWarningRatio;
  data.highlight_clip_warning       = data.highlight_clip_ratio >= kHistogramClipWarningRatio;

  const size_t          value_count = static_cast<size_t>(bins) * 3U;
  std::vector<uint32_t> populated;
  populated.reserve(value_count);
  for (int channel = 0; channel < 3; ++channel) {
    const size_t channel_offset = static_cast<size_t>(channel) * static_cast<size_t>(bins);
    for (int bin = 0; bin < bins; ++bin) {
      const bool skip_shadow    = data.shadow_clip_warning && bin < data.clip_tail_bins;
      const bool skip_highlight = data.highlight_clip_warning && bin >= bins - data.clip_tail_bins;
      const uint32_t count      = counts[channel_offset + static_cast<size_t>(bin)];
      if (!skip_shadow && !skip_highlight && count > 0U) {
        populated.push_back(count);
      }
    }
  }
  if (populated.empty()) {
    // Only the clipped tails hold pixels: they set the scale themselves.
    for (size_t i = 0; i < value_count; ++i) {
      if (counts[i] > 0U) {
        populated.push_back(counts[i]);
      }
    }
  }

  float reference = 1.0f;
  if (!populated.empty()) {
    const auto max_count        = *std::max_element(populated.begin(), populated.end());
    const auto percentile_index = static_cast<size_t>(kHistogramPeakReferencePercentile *
                                                      static_cast<float>(populated.size() - 1U));
    std::nth_element(populated.begin(),
                     populated.begin() + static_cast<std::ptrdiff_t>(percentile_index),
                     populated.end());
    const float percentile_count = static_cast<float>(populated[percentile_index]);
    reference                    = std::max(1.0f, std::min(static_cast<float>(max_count),
                                                           kHistogramPeakReferenceLimit * percentile_count));
  }

  data.rgb.resize(value_count, 0.0f);
  data.peak_cut.resize(value_count, 0U);
  for (size_t i = 0; i < value_count; ++i) {
    const float ratio = static_cast<float>(counts[i]) / reference;
    data.rgb[i]       = std::sqrt(std::min(ratio, 1.0f));
    data.peak_cut[i]  = ratio > 1.0f ? 1U : 0U;
  }
  data.valid = true;
  return data;
}

auto ComputeScopeOverviewSize(int width, int height, int long_edge) -> ScopeOverviewSize {
  if (width <= 0 || height <= 0 || long_edge <= 0) {
    return {};
  }
  const int frame_long = std::max(width, height);
  const int out_long   = std::min(long_edge, frame_long);
  const int out_short =
      std::max(1, static_cast<int>(std::lround(static_cast<double>(std::min(width, height)) *
                                               out_long / static_cast<double>(frame_long))));
  return width >= height ? ScopeOverviewSize{out_long, out_short}
                         : ScopeOverviewSize{out_short, out_long};
}

auto ScopeProbePixelOfImageUv(float u, float v, int frame_width, int frame_height,
                              const FrameRoiRect& source_roi) -> std::optional<ScopeProbePixel> {
  if (frame_width <= 0 || frame_height <= 0 || source_roi.width <= 0.0f ||
      source_roi.height <= 0.0f) {
    return std::nullopt;
  }
  const float frame_u = (u - source_roi.x) / source_roi.width;
  const float frame_v = (v - source_roi.y) / source_roi.height;
  if (!(frame_u >= 0.0f && frame_u <= 1.0f && frame_v >= 0.0f && frame_v <= 1.0f)) {
    return std::nullopt;
  }
  return ScopeProbePixel{
      std::min(static_cast<int>(frame_u * static_cast<float>(frame_width)), frame_width - 1),
      std::min(static_cast<int>(frame_v * static_cast<float>(frame_height)), frame_height - 1)};
}

auto ScopeProbeImage::Sample(const ScopeProbePixel& pixel) const -> ScopeProbeValue {
  if (codes == nullptr || width <= 0 || height <= 0) {
    return {};
  }
  constexpr float kScale = 1.0f / 65535.0f;
  std::uint32_t   red    = 0U;
  std::uint32_t   green  = 0U;
  std::uint32_t   blue   = 0U;
  std::uint32_t   count  = 0U;
  for (int y = std::max(pixel.y - 1, 0); y <= std::min(pixel.y + 1, height - 1); ++y) {
    for (int x = std::max(pixel.x - 1, 0); x <= std::min(pixel.x + 1, width - 1); ++x) {
      const std::uint16_t* texel =
          codes + (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                   static_cast<std::size_t>(x)) *
                      4U;
      red += texel[0];
      green += texel[1];
      blue += texel[2];
      ++count;
    }
  }
  if (count == 0U) {
    return {};
  }
  const float scale = kScale / static_cast<float>(count);
  return {static_cast<float>(red) * scale, static_cast<float>(green) * scale,
          static_cast<float>(blue) * scale};
}

auto ScopeBinOf(float value, int bins) -> int {
  if (bins <= 0) {
    return 0;
  }
  const float position = std::clamp(value, 0.0f, 1.0f);
  return std::min(static_cast<int>(position * static_cast<float>(bins - 1) + 0.5f), bins - 1);
}

auto ScopeParadeChannelColumns(int parade_width) -> int {
  const int width = parade_width > 0 ? parade_width : ScopeRequest{}.parade_width;
  return std::max(1, width / 3);
}

auto ComputeScopeVectorscopeLuma(ColorUtils::ColorSpace space) -> ScopeVectorscopeLuma {
  const auto  matrix = color::RgbToXyzMatrix(ColorUtils::ColorSpaceToGamutId(space));
  // Row-major: the Y row is the second row.
  const auto  red    = static_cast<float>(matrix[3]);
  const auto  blue   = static_cast<float>(matrix[5]);
  if (!(red > 0.0f) || !(blue > 0.0f) || !(red + blue < 1.0f)) {
    return {};
  }
  return {red, blue};
}

auto ScopeVectorscopeChroma(float red, float green, float blue, const ScopeVectorscopeLuma& luma)
    -> std::array<float, 2> {
  const float r = std::clamp(red, 0.0f, 1.0f);
  const float g = std::clamp(green, 0.0f, 1.0f);
  const float b = std::clamp(blue, 0.0f, 1.0f);
  const float y = luma.red * r + (1.0f - luma.red - luma.blue) * g + luma.blue * b;
  return {(b - y) / (2.0f * (1.0f - luma.blue)), (r - y) / (2.0f * (1.0f - luma.red))};
}

auto ScopeVectorscopeCell(float cb, float cr, int size) -> std::array<int, 2> {
  if (size <= 0) {
    return {0, 0};
  }
  return {ScopeBinOf(cb + 0.5f, size), size - 1 - ScopeBinOf(cr + 0.5f, size)};
}

auto BuildScopeVectorscopeRenderData(const std::vector<uint32_t>& counts, int size,
                                     const ScopeVectorscopeLuma& luma)
    -> ScopeVectorscopeRenderData {
  ScopeVectorscopeRenderData data;
  const size_t               cells = static_cast<size_t>(std::max(size, 0)) * std::max(size, 0);
  if (size <= 0 || counts.size() < cells) {
    return data;
  }
  const uint32_t peak = *std::max_element(counts.begin(), counts.begin() + cells);
  data.size           = size;
  data.luma           = luma;
  data.density.resize(cells, 0.0f);
  if (peak > 0U) {
    const double scale = 1.0 / std::log1p(static_cast<double>(peak));
    for (size_t i = 0; i < cells; ++i) {
      if (counts[i] > 0U) {
        data.density[i] = static_cast<float>(std::log1p(static_cast<double>(counts[i])) * scale);
      }
    }
  }
  data.valid = true;
  return data;
}

auto ReadScopeRenderSnapshot(const ScopeOutputSet& output) -> ScopeRenderSnapshot {
  ScopeRenderSnapshot snapshot;
  snapshot.generation         = output.generation;
  snapshot.image_identity     = output.image_identity;
  snapshot.session_epoch      = output.session_epoch;
  snapshot.display_generation = output.display_generation;

#ifdef HAVE_CUDA
  if (output.histogram_valid && output.histogram_buffer &&
      output.histogram_buffer.backend == GpuBackend::Cuda) {
    const auto* resource = static_cast<const scope::cuda_detail::CudaDeviceBufferResource*>(
        output.histogram_buffer.resource.get());
    if (resource && resource->device_ptr && output.histogram_bins > 0) {
      std::vector<uint32_t> counts(static_cast<size_t>(output.histogram_bins) * 3U, 0U);
      const size_t          expected_bytes = counts.size() * sizeof(uint32_t);
      if (resource->size_bytes >= expected_bytes &&
          cudaMemcpy(counts.data(), resource->device_ptr, expected_bytes, cudaMemcpyDeviceToHost) ==
              cudaSuccess) {
        snapshot.histogram = BuildScopeHistogramRenderData(counts, output.histogram_bins);
      }
    }
  }

  if (output.waveform_valid && output.waveform_image &&
      output.waveform_image.backend == GpuBackend::Cuda) {
    const auto* resource = static_cast<const scope::cuda_detail::CudaLinearImageResource*>(
        output.waveform_image.resource.get());
    if (resource && resource->device_ptr && output.waveform_width > 0 &&
        output.waveform_height > 0) {
      std::vector<float> rgba(static_cast<size_t>(output.waveform_width) *
                                  static_cast<size_t>(output.waveform_height) * 4U,
                              0.0f);
      const size_t row_bytes = static_cast<size_t>(output.waveform_width) * sizeof(float) * 4U;
      const auto   copy_status =
          cudaMemcpy2D(rgba.data(), row_bytes, resource->device_ptr, resource->row_bytes, row_bytes,
                       static_cast<size_t>(output.waveform_height), cudaMemcpyDeviceToHost);
      if (copy_status == cudaSuccess) {
        snapshot.waveform =
            NormalizeWaveformToUnitRange(rgba, output.waveform_width, output.waveform_height);
      }
    }
  }
#endif

#ifdef HAVE_OPENCL
  if (output.histogram_valid && output.histogram_buffer &&
      output.histogram_buffer.backend == GpuBackend::OpenCL) {
    const auto* resource = static_cast<const scope::opencl_detail::OpenClBufferResource*>(
        output.histogram_buffer.resource.get());
    if (resource && resource->buffer && output.histogram_bins > 0 &&
        OpenClContext::Instance().IsInitialized()) {
      std::vector<uint32_t> counts(static_cast<size_t>(output.histogram_bins) * 3U, 0U);
      const size_t          expected_bytes = counts.size() * sizeof(uint32_t);
      if (resource->size_bytes >= expected_bytes &&
          clEnqueueReadBuffer(OpenClContext::Instance().ScopeQueue(), resource->buffer, CL_TRUE, 0,
                              expected_bytes, counts.data(), 0, nullptr, nullptr) == CL_SUCCESS) {
        snapshot.histogram = BuildScopeHistogramRenderData(counts, output.histogram_bins);
      }
    }
  }

  if (output.waveform_valid && output.waveform_image &&
      output.waveform_image.backend == GpuBackend::OpenCL) {
    const auto* resource = static_cast<const scope::opencl_detail::OpenClLinearImageResource*>(
        output.waveform_image.resource.get());
    if (resource && resource->buffer && output.waveform_width > 0 && output.waveform_height > 0 &&
        OpenClContext::Instance().IsInitialized()) {
      std::vector<uint32_t> rgba(static_cast<size_t>(output.waveform_width) *
                                     static_cast<size_t>(output.waveform_height) * 4U,
                                 0U);
      const size_t row_bytes = static_cast<size_t>(output.waveform_width) * sizeof(uint32_t) * 4U;
      if (resource->row_bytes == row_bytes) {
        if (clEnqueueReadBuffer(OpenClContext::Instance().ScopeQueue(), resource->buffer, CL_TRUE,
                                0, rgba.size() * sizeof(uint32_t), rgba.data(), 0, nullptr,
                                nullptr) == CL_SUCCESS) {
          snapshot.waveform = NormalizeWaveformCountsToUnitRange(rgba, output.waveform_width,
                                                                 output.waveform_height);
        }
      } else if (resource->row_bytes >= row_bytes) {
        bool read_ok = true;
        for (int y = 0; y < output.waveform_height; ++y) {
          const cl_int err =
              clEnqueueReadBuffer(OpenClContext::Instance().ScopeQueue(), resource->buffer, CL_TRUE,
                                  static_cast<size_t>(y) * resource->row_bytes, row_bytes,
                                  rgba.data() + static_cast<size_t>(y) *
                                                    static_cast<size_t>(output.waveform_width) * 4U,
                                  0, nullptr, nullptr);
          if (err != CL_SUCCESS) {
            read_ok = false;
            break;
          }
        }
        if (read_ok) {
          snapshot.waveform = NormalizeWaveformCountsToUnitRange(rgba, output.waveform_width,
                                                                 output.waveform_height);
        }
      }
    }
  }
#endif

#ifdef HAVE_METAL
  if (output.histogram_valid && output.histogram_buffer &&
      output.histogram_buffer.backend == GpuBackend::Metal) {
    const auto* resource = static_cast<const scope::metal_detail::MetalBufferResource*>(
        output.histogram_buffer.resource.get());
    if (resource && resource->buffer && output.histogram_bins > 0) {
      std::vector<uint32_t> counts(static_cast<size_t>(output.histogram_bins) * 3U, 0U);
      const size_t          expected_bytes = counts.size() * sizeof(uint32_t);
      if (resource->size_bytes >= expected_bytes) {
        std::memcpy(counts.data(), resource->buffer->contents(), expected_bytes);
        snapshot.histogram = BuildScopeHistogramRenderData(counts, output.histogram_bins);
      }
    }
  }

  if (output.waveform_valid && output.waveform_image &&
      output.waveform_image.backend == GpuBackend::Metal) {
    const auto* resource = static_cast<const scope::metal_detail::MetalLinearImageResource*>(
        output.waveform_image.resource.get());
    if (resource && resource->buffer && output.waveform_width > 0 && output.waveform_height > 0 &&
        resource->storage == scope::metal_detail::MetalLinearImageStorage::UInt32RGBA) {
      snapshot.waveform = NormalizeWaveformCountsToUnitRange(
          ReadMetalCountRows(*resource, output.waveform_width, output.waveform_height),
          output.waveform_width, output.waveform_height);
    }
  }

  if (output.parade_valid && output.parade_image &&
      output.parade_image.backend == GpuBackend::Metal) {
    const auto* resource = static_cast<const scope::metal_detail::MetalLinearImageResource*>(
        output.parade_image.resource.get());
    if (resource && resource->buffer && output.parade_width > 0 && output.parade_height > 0 &&
        resource->storage == scope::metal_detail::MetalLinearImageStorage::UInt32RGBA) {
      snapshot.parade = NormalizeWaveformCountsToUnitRange(
          ReadMetalCountRows(*resource, output.parade_width, output.parade_height),
          output.parade_width, output.parade_height);
    }
  }

  if (output.vectorscope_valid && output.vectorscope_image &&
      output.vectorscope_image.backend == GpuBackend::Metal) {
    const auto* resource = static_cast<const scope::metal_detail::MetalBufferResource*>(
        output.vectorscope_image.resource.get());
    const size_t cells = VectorscopeCells(output);
    if (resource && resource->buffer && cells > 0U &&
        resource->size_bytes >= cells * sizeof(uint32_t)) {
      std::vector<uint32_t> counts(cells, 0U);
      std::memcpy(counts.data(), resource->buffer->contents(), cells * sizeof(uint32_t));
      snapshot.vectorscope = BuildScopeVectorscopeRenderData(counts, output.vectorscope_size,
                                                             VectorscopeLumaOf(output));
    }
  }

  if (output.overview_valid && output.overview_image &&
      output.overview_image.backend == GpuBackend::Metal) {
    const auto* resource = static_cast<const scope::metal_detail::MetalBufferResource*>(
        output.overview_image.resource.get());
    const size_t bytes = OverviewBytes(output);
    if (resource && resource->buffer && bytes > 0U && resource->size_bytes >= bytes) {
      std::vector<uint8_t> rgba(bytes);
      std::memcpy(rgba.data(), resource->buffer->contents(), bytes);
      snapshot.overview = MakeOverview(std::move(rgba), output);
    }
  }
#endif

#ifdef HAVE_VULKAN
  if (output.histogram_valid && output.histogram_buffer &&
      output.histogram_buffer.backend == GpuBackend::Vulkan && output.histogram_bins > 0) {
    const auto* resource = static_cast<const scope::vulkan_detail::VulkanReadbackResource*>(
        output.histogram_buffer.resource.get());
    std::vector<uint32_t> counts(static_cast<size_t>(output.histogram_bins) * 3U, 0U);
    if (resource != nullptr && resource->Read(std::as_writable_bytes(std::span(counts)))) {
      snapshot.histogram = BuildScopeHistogramRenderData(counts, output.histogram_bins);
    }
  }
  if (output.waveform_valid && output.waveform_image &&
      output.waveform_image.backend == GpuBackend::Vulkan) {
    snapshot.waveform =
        ReadVulkanCounts(output.waveform_image, output.waveform_width, output.waveform_height);
  }
  if (output.parade_valid && output.parade_image &&
      output.parade_image.backend == GpuBackend::Vulkan) {
    snapshot.parade =
        ReadVulkanCounts(output.parade_image, output.parade_width, output.parade_height);
  }
  if (output.vectorscope_valid && output.vectorscope_image &&
      output.vectorscope_image.backend == GpuBackend::Vulkan) {
    const auto* resource = static_cast<const scope::vulkan_detail::VulkanReadbackResource*>(
        output.vectorscope_image.resource.get());
    std::vector<uint32_t> counts(VectorscopeCells(output), 0U);
    if (resource != nullptr && !counts.empty() &&
        resource->Read(std::as_writable_bytes(std::span(counts)))) {
      snapshot.vectorscope = BuildScopeVectorscopeRenderData(counts, output.vectorscope_size,
                                                             VectorscopeLumaOf(output));
    }
  }
  if (output.overview_valid && output.overview_image &&
      output.overview_image.backend == GpuBackend::Vulkan) {
    const auto* resource = static_cast<const scope::vulkan_detail::VulkanReadbackResource*>(
        output.overview_image.resource.get());
    std::vector<uint8_t> rgba(OverviewBytes(output));
    if (resource != nullptr && !rgba.empty() &&
        resource->Read(std::as_writable_bytes(std::span(rgba)))) {
      snapshot.overview = MakeOverview(std::move(rgba), output);
    }
  }
#endif

#if !defined(HAVE_CUDA) && !defined(HAVE_METAL) && !defined(HAVE_OPENCL) && !defined(HAVE_VULKAN)
  (void)output;
#endif

  return snapshot;
}

}  // namespace alcedo
