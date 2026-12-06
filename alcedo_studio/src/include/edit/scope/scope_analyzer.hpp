//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "ui/edit_viewer/frame_sink.hpp"

namespace alcedo {

enum class GpuBackend : uint32_t {
  None   = 0,
  Cuda   = 1,
  Metal  = 2,
  OpenCL = 3,
  /// The pipeline device of `VulkanContext` (#1036, phase VK17).
  Vulkan = 4,
};

enum class AnalysisDomain : uint32_t {
  DisplayEncoded = 0,
  LinearLight    = 1,
};

struct SharedGpuImageHandle {
  GpuBackend            backend       = GpuBackend::None;
  std::shared_ptr<void> resource      = {};
  int                   width         = 0;
  int                   height        = 0;
  size_t                row_bytes     = 0;
  FramePixelFormat      format        = FramePixelFormat::RGBA32F;
  FrameWriteTargetType  resource_type = FrameWriteTargetType::LinearBuffer;

  explicit operator bool() const { return resource != nullptr && width > 0 && height > 0; }
};

struct SharedGpuBufferHandle {
  GpuBackend            backend    = GpuBackend::None;
  std::shared_ptr<void> resource   = {};
  size_t                size_bytes = 0;

  explicit              operator bool() const { return resource != nullptr && size_bytes > 0; }
};

struct GpuSignalHandle {
  GpuBackend            backend  = GpuBackend::None;
  std::shared_ptr<void> resource = {};

  explicit              operator bool() const { return resource != nullptr; }
};

struct FinalDisplayFrameView {
  SharedGpuImageHandle image              = {};
  int                  width              = 0;
  int                  height             = 0;
  FramePixelFormat     format             = FramePixelFormat::RGBA32F;
  ViewerDisplayConfig  display_config     = {};
  AnalysisDomain       domain             = AnalysisDomain::DisplayEncoded;
  GpuSignalHandle      ready_signal       = {};
  uint64_t             frame_id           = 0;
  // Identity of the image/session that owns the GPU image.
  uint64_t             image_identity     = 0;
  uint64_t             session_epoch      = 0;
  // Render generation of the final display frame, distinct from the analyzer
  // output generation below.
  uint64_t             display_generation = 0;
  /// The part of the render reference (image UV, 0..1) that the frame's pixels cover: the whole
  /// image for a full frame, the viewport region of a region frame (the `source_roi_norm` of the
  /// frame's submission). The color probe (#1388) maps its image UV points to pixels with it.
  FrameRoiRect         source_roi         = {};

  explicit             operator bool() const { return image && width > 0 && height > 0; }
};

/// The most points one SampleProbes call reads: the live sample and 4 pins of the color probe
/// (#1388).
inline constexpr int kScopeProbeMaxPoints = 5;

/// A pixel of a final display frame, counted from its top-left corner.
struct ScopeProbePixel {
  int  x                                                      = 0;
  int  y                                                      = 0;

  auto operator==(const ScopeProbePixel& other) const -> bool = default;
};

/// The display-encoded R, G, B of a probe point: the mean of the 3 x 3 pixels around the point
/// that lie in the frame, each value clamped to [0, 1] as the scopes clamp it.
struct ScopeProbeValue {
  float red   = 0.0f;
  float green = 0.0f;
  float blue  = 0.0f;
};

/**
 * @brief A host copy of a staged frame for the color probe (#1388).
 *
 * The clamped R, G, B of every pixel as 16-bit codes (value * 65535, rounded), four codes per
 * pixel (R, G, B, unused), row-major. The probe reads its points from it on the GUI thread, so a
 * pointer move reads its value at once, without the device. The copy is immutable: any thread
 * may read it while a holder keeps it.
 */
struct ScopeProbeImage {
  int                         width  = 0;
  int                         height = 0;
  /// width * height * 4 codes.
  const std::uint16_t*        codes  = nullptr;
  /// Keeps @ref codes alive.
  std::shared_ptr<const void> owner;

  /// The value of @p pixel, as SampleProbes reads it: the mean of the clamped 3 x 3 pixels
  /// around it that lie in the image. Zero for an empty image.
  [[nodiscard]] auto          Sample(const ScopeProbePixel& pixel) const -> ScopeProbeValue;
};

enum class ScopeType : uint32_t {
  Histogram    = 1u << 0,
  Waveform     = 1u << 1,
  /// The Vectorscope card (#1379): the Cb, Cr density of the display-encoded pixels, with the
  /// luma weights of the display primaries (ComputeScopeVectorscopeLuma).
  Vectorscope  = 1u << 2,
  Chromaticity = 1u << 3,
  /// A small RGBA8 copy of the whole frame for the Navigator card (#1379): the frame
  /// box-filtered down to `overview_long_edge` pixels on its long edge.
  Overview     = 1u << 4,
  /// The RGB Parade card (#1379): a waveform of each channel in its own third of the plot,
  /// R on the left, G in the middle, B on the right.
  RgbParade    = 1u << 5,
};

/// The scope types every analyzer computes: the histogram and the waveform.
inline constexpr uint32_t kBaseScopeMask =
    static_cast<uint32_t>(ScopeType::Histogram) | static_cast<uint32_t>(ScopeType::Waveform);

struct ScopeRequest {
  uint32_t enabled_mask =
      static_cast<uint32_t>(ScopeType::Histogram) | static_cast<uint32_t>(ScopeType::Waveform);
  int histogram_bins      = 256;
  int waveform_width      = 384;
  int waveform_height     = 192;
  /// Cells on each side of the square Vectorscope density: Cb from -0.5 (left) to 0.5 (right),
  /// Cr from 0.5 (top) to -0.5 (bottom).
  int vectorscope_size    = 256;
  int chromaticity_size   = 256;
  /// Long edge of the Overview image. A frame smaller than this keeps its size.
  int overview_long_edge  = 512;
  /// Columns of the whole RGB Parade plot. Each channel gets parade_width / 3 columns (at least
  /// 1), so the output is 3 * (parade_width / 3) columns wide.
  int parade_width        = 384;
  int parade_height       = 192;
  int analysis_downsample = 4;
  int target_fps          = 20;
};

struct ScopeOutputSet {
  SharedGpuBufferHandle histogram_buffer   = {};
  SharedGpuImageHandle  waveform_image     = {};
  /// The Vectorscope counts: one uint32 per cell, `vectorscope_size` cells per row, rows packed
  /// (row_bytes = vectorscope_size * 4). The `format` field of the handle does not apply.
  SharedGpuImageHandle  vectorscope_image  = {};
  SharedGpuImageHandle  chromaticity_image = {};
  /// RGBA8 rows of `overview_width` pixels, packed (row_bytes = overview_width * 4). The `format`
  /// field of the handle does not apply.
  SharedGpuImageHandle  overview_image     = {};
  /// The RGB Parade counts: the cells of the waveform (R, G, B, and a fourth count), where a
  /// cell holds only the count of the channel of its third.
  SharedGpuImageHandle  parade_image       = {};

  int                   histogram_bins     = 0;
  int                   waveform_width     = 0;
  int                   waveform_height    = 0;
  int                   vectorscope_size   = 0;
  int                   chromaticity_size  = 0;
  int                   overview_width     = 0;
  int                   overview_height    = 0;
  int                   parade_width       = 0;
  int                   parade_height      = 0;
  /// The luma weights of red and blue that the Vectorscope used.
  float                 vectorscope_luma_red  = 0.0f;
  float                 vectorscope_luma_blue = 0.0f;

  bool                 histogram_valid    = false;
  bool                  waveform_valid     = false;
  bool                  vectorscope_valid  = false;
  bool                  chromaticity_valid = false;
  bool                  overview_valid     = false;
  bool                  parade_valid       = false;
  uint64_t              generation         = 0;
  uint64_t              image_identity     = 0;
  uint64_t              session_epoch      = 0;
  uint64_t              display_generation = 0;
};

/// Display heights of an RGB histogram. `rgb` holds `bins` heights per channel (R, G, B), each a
/// square-root height in [0, 1] against the display reference of BuildScopeHistogramRenderData.
/// A bin whose count is above the reference shows at 1 and is marked in `peak_cut`.
struct ScopeHistogramRenderData {
  int                  bins                   = 0;
  int                  clip_tail_bins         = 0;
  float                shadow_clip_ratio      = 0.0f;
  float                highlight_clip_ratio   = 0.0f;
  bool                 shadow_clip_warning    = false;
  bool                 highlight_clip_warning = false;
  std::vector<float>   rgb                    = {};
  // One entry per value of `rgb`: 1 when the count is above the display reference.
  std::vector<uint8_t> peak_cut               = {};
  bool                 valid                  = false;
};

struct ScopeWaveformRenderData {
  int                width  = 0;
  int                height = 0;
  std::vector<float> rgba   = {};
  bool               valid  = false;
};

/// The Overview image: `width` x `height` RGBA8 pixels (bytes R, G, B, A), rows packed. The
/// values are the display-encoded values of the frame, clamped to [0, 1].
struct ScopeOverviewRenderData {
  int                  width  = 0;
  int                  height = 0;
  std::vector<uint8_t> rgba   = {};
  bool                 valid  = false;
};

/// The luma weights of the display primaries for the Vectorscope: Y = red * R + (1 - red - blue)
/// * G + blue * B.
struct ScopeVectorscopeLuma {
  float red  = 0.2126f;
  float blue = 0.0722f;
};

/// The Vectorscope density: `size` x `size` cells, row-major, Cb from -0.5 (left) to 0.5
/// (right) and Cr from 0.5 (top) to -0.5 (bottom). Each value is log(1 + count) / log(1 + peak)
/// in [0, 1], so a sparse color still shows next to the pile of neutral pixels. `luma` is the
/// weights the counts used; the graticule targets take the same weights.
struct ScopeVectorscopeRenderData {
  int                  size    = 0;
  std::vector<float>   density = {};
  ScopeVectorscopeLuma luma    = {};
  bool                 valid   = false;
};

struct ScopeRenderSnapshot {
  ScopeHistogramRenderData   histogram          = {};
  ScopeWaveformRenderData    waveform           = {};
  ScopeOverviewRenderData    overview           = {};
  /// The RGB Parade in the form of the waveform: the left third holds only R density, the
  /// middle third only G, the right third only B.
  ScopeWaveformRenderData    parade             = {};
  ScopeVectorscopeRenderData vectorscope        = {};
  uint64_t                 generation         = 0;
  uint64_t                 image_identity     = 0;
  uint64_t                 session_epoch      = 0;
  uint64_t                 display_generation = 0;
};

class IScopeAnalyzer {
 public:
  virtual ~IScopeAnalyzer() = default;

  virtual void SubmitFrame(const FinalDisplayFrameView& frame, const ScopeRequest& request) = 0;

  virtual auto GetLatestOutput() -> ScopeOutputSet                                          = 0;

  virtual void ResizeResources(const ScopeRequest& request)                                 = 0;

  virtual void ReleaseResources()                                                           = 0;

  /// The `ScopeType` bits this analyzer computes. The editor offers only the Inspect card types
  /// of these bits.
  [[nodiscard]] virtual auto SupportedScopeMask() const -> uint32_t { return kBaseScopeMask; }

  /// Synchronously stage a stable, analyzer-owned copy of the final display
  /// frame's GPU input on the render thread, while the pipeline source is
  /// still valid. Returns a FinalDisplayFrameView backed by analyzer-owned
  /// memory plus a readiness signal the analyzer's own execution stream can
  /// wait on; the deferred SubmitFrame later analyzes that staged frame
  /// without touching the pipeline's reused scratch buffers or stream.
  /// Backends whose source is already stable (or tests that do not need
  /// staging) keep the default, which returns the frame unchanged.
  virtual auto StageFrame(const FinalDisplayFrameView& frame, const ScopeRequest& request)
      -> FinalDisplayFrameView {
    (void)request;
    return frame;
  }

  /// Whether SampleProbes reads values (#1388). The editor offers the color probe only on an
  /// analyzer that does.
  [[nodiscard]] virtual auto SupportsProbeSampling() const -> bool { return false; }

  /// The value of each pixel of @p pixels (at most kScopeProbeMaxPoints) in @p frame, a frame
  /// that StageFrame of this analyzer returned: one value per pixel, in order. Empty when the
  /// analyzer cannot read the frame any more (a later frame took its staging memory) or has no
  /// probe kernel. The call waits for the device; it does not touch the scope outputs.
  virtual auto               SampleProbes(const FinalDisplayFrameView&        frame,
                                          const std::vector<ScopeProbePixel>& pixels)
      -> std::vector<ScopeProbeValue> {
    (void)frame;
    (void)pixels;
    return {};
  }

  /// The host copy of @p frame, a frame that StageFrame of this analyzer returned (#1388). The
  /// call waits for the device. Null when the analyzer has no host copies, or cannot read the
  /// frame any more; the probe then reads its points with SampleProbes.
  virtual auto ReadProbeImage(const FinalDisplayFrameView& frame)
      -> std::shared_ptr<const ScopeProbeImage> {
    (void)frame;
    return nullptr;
  }

  /// Frees the memory that the analyzer keeps for host copies; a copy that a holder still has
  /// keeps its own. The probe calls it when it stops reading the frames of this analyzer.
  virtual void ReleaseProbeImages() {}
};

class IFinalDisplayFrameProvider {
 public:
  virtual ~IFinalDisplayFrameProvider()                                    = default;

  virtual auto GetCurrentDisplayFrameView() const -> FinalDisplayFrameView = 0;
};

class CudaScopeAnalyzer;
class MetalScopeAnalyzer;
class OpenClScopeAnalyzer;

auto CreateCudaScopeAnalyzer() -> std::shared_ptr<IScopeAnalyzer>;
auto CreateMetalScopeAnalyzer() -> std::shared_ptr<IScopeAnalyzer>;
auto CreateOpenClScopeAnalyzer() -> std::shared_ptr<IScopeAnalyzer>;
/// The analyzer of Vulkan frames (phase VK17). Without HAVE_VULKAN it analyzes nothing.
auto CreateVulkanScopeAnalyzer() -> std::shared_ptr<IScopeAnalyzer>;
auto CreateDefaultScopeAnalyzer() -> std::shared_ptr<IScopeAnalyzer>;

auto ReadScopeRenderSnapshot(const ScopeOutputSet& output) -> ScopeRenderSnapshot;

/// Converts R, G, B bin counts (`bins` values per channel) into display heights.
///
/// The display reference is the largest count, limited to kHistogramPeakReferenceLimit times the
/// kHistogramPeakReferencePercentile count of the populated bins. So a narrow peak, for example a
/// sky in a few bins, cannot set the scale: it shows at full height with a cut mark, and the other
/// bins keep a readable height. The height is the square root of count / reference, which shows
/// sparse tones like the waveform density does. Empty bins stay at 0. A clipped tail that raised
/// a clip warning is not used for the reference.
auto BuildScopeHistogramRenderData(const std::vector<uint32_t>& counts, int bins)
    -> ScopeHistogramRenderData;

/// The Overview size of a @p width x @p height frame: the long edge is
/// min(@p long_edge, the frame's long edge), the short edge keeps the aspect (at least 1).
/// Zero for an empty frame or a long_edge below 1.
struct ScopeOverviewSize {
  int width  = 0;
  int height = 0;
};
auto ComputeScopeOverviewSize(int width, int height, int long_edge) -> ScopeOverviewSize;

/// The pixel of @p frame_width x @p frame_height frame pixels that shows image UV @p u, @p v,
/// where the frame covers @p source_roi of the image (#1388): the column floor((u - roi.x) /
/// roi.width * frame_width), at most frame_width - 1, and the row the same way. Empty when the
/// point lies outside the region of the frame or the frame is empty.
auto ScopeProbePixelOfImageUv(float u, float v, int frame_width, int frame_height,
                              const FrameRoiRect& source_roi) -> std::optional<ScopeProbePixel>;

/// The bin of @p value in @p bins bins: min(int(clamp(value, 0, 1) * (bins - 1) + 0.5), bins - 1);
/// 0 for fewer than 1 bin. The arithmetic of the scope kernels for a histogram bin, a waveform or
/// RGB Parade level (counted from the bottom) and column, and a Vectorscope cell.
auto ScopeBinOf(float value, int bins) -> int;

/// Columns of one channel of the RGB Parade for a request of @p parade_width columns:
/// parade_width / 3, at least 1. A width below 1 is the default of ScopeRequest.
auto ScopeParadeChannelColumns(int parade_width) -> int;

/// The Vectorscope luma weights of a display encoded in @p space: the Y row of its RGB to XYZ
/// matrix. A space without usable weights (CIE XYZ) gets the BT.709 weights.
auto ComputeScopeVectorscopeLuma(ColorUtils::ColorSpace space) -> ScopeVectorscopeLuma;

/// Cb and Cr of a display-encoded R, G, B (each clamped to [0, 1]) with the weights @p luma:
/// Cb = (B - Y) / (2 (1 - blue)), Cr = (R - Y) / (2 (1 - red)), each in [-0.5, 0.5]. The
/// arithmetic of the Vectorscope kernels.
auto ScopeVectorscopeChroma(float red, float green, float blue, const ScopeVectorscopeLuma& luma)
    -> std::array<float, 2>;

/// The cell {column, row} of @p cb, @p cr in a Vectorscope of @p size cells on each side: column
/// min(int((cb + 0.5) * (size - 1) + 0.5), size - 1), and the row of Cr counted from the top.
/// The arithmetic of the Vectorscope kernels.
auto ScopeVectorscopeCell(float cb, float cr, int size) -> std::array<int, 2>;

/// The Vectorscope density of @p counts (`size` x `size` cells, row-major).
auto BuildScopeVectorscopeRenderData(const std::vector<uint32_t>& counts, int size,
                                     const ScopeVectorscopeLuma& luma)
    -> ScopeVectorscopeRenderData;

inline constexpr float kHistogramPeakReferencePercentile = 0.9f;
inline constexpr float kHistogramPeakReferenceLimit      = 4.0f;

}  // namespace alcedo
