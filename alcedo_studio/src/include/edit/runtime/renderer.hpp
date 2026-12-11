//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "edit/geometry/render_request.hpp"
#include "edit/geometry/resolved_render_geometry.hpp"
#include "edit/graph/graph_ids.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/input/ai_denoise_model_session.hpp"
#include "edit/input/prepared_source_cache.hpp"
#include "edit/input/raster_input_loader.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/runtime/executor_role.hpp"
#include "edit/runtime/gpu_node_pass_stats.hpp"
#include "edit/runtime/lut_resource_resolver.hpp"
#include "edit/runtime/mask_asset_reader.hpp"
#include "edit/runtime/pipeline_apply_request.hpp"
#include "edit/runtime/render_device_type.hpp"
#include "edit/runtime/rendered_pipeline_image.hpp"
#include "edit/runtime/static_execution_plan_cache.hpp"
#include "io/image/export_color_profile_config.hpp"
#include "type/type.hpp"
#include "ui/edit_viewer/frame_sink.hpp"
#include "utils/logging/log.hpp"

namespace alcedo {

class ImageBuffer;

/**
 * @brief Queryable prepare/compile and result-cache counters for one product session.
 */
struct RenderSessionStats {
  std::uint64_t    prepared_source_hits     = 0;
  std::uint64_t    prepared_source_misses   = 0;
  std::uint64_t    libraw_open_unpack_count = 0;
  std::uint64_t    plan_cache_hits          = 0;
  std::uint64_t    plan_cache_misses        = 0;
  std::uint64_t    plan_compile_count       = 0;
  GpuNodePassStats pass{};
};

using CudaProductSessionStats = RenderSessionStats;

/**
 * @brief Live GPU/host allocations owned by one renderer's device and source cache.
 */
struct RenderSessionResources {
  std::size_t               published_result_count      = 0;
  std::size_t               texture_pool_used_bytes     = 0;
  std::size_t               texture_pool_entry_count    = 0;
  std::size_t               prepared_source_host_bytes  = 0;
  std::size_t               prepared_source_entry_count = 0;
  std::size_t               transient_used_bytes        = 0;
  std::size_t               transient_capacity_bytes    = 0;
  std::size_t               transient_slab_count        = 0;
  std::size_t               parameter_slot_count        = 0;
  std::size_t               parameter_capacity_bytes    = 0;
  std::vector<GraphValueId> session_value_ids;
};

using CudaProductSessionResources = RenderSessionResources;

/**
 * @brief GPU DAG renderer of one backend in one @ref ExecutorRole.
 *
 * Holds no document. Every render receives an immutable @ref PipelineGraphSnapshot and only
 * reads it; parameter changes are found by revision, so any number of renderers can read the
 * same snapshot. The role is fixed at construction:
 *
 * - Interactive: keeps prepared sources, compiled static plans, and published GPU results for
 *   the current @ref RenderBindingKey. A render with another key first releases all of them
 *   (@ref ReleaseBinding). Frames may present to a sink.
 * - Batch: the device uses a dedicated submission queue. Every render unpacks its source and
 *   compiles its plan, and releases every result resource after delivery or failure.
 *
 * Thread: one render at a time, on the caller's thread (the executor's render lock).
 *
 * @tparam Backend Render backend. Include that backend's device header before
 *         instantiating this class so @ref RenderDeviceType is specialized.
 */
template <class Backend>
class Renderer {
 public:
  using RenderDevice = typename RenderDeviceType<Backend>::Type;

  /**
   * @param lut_resources Resolver for Color Grade LUT references, shared with the device
   *        workspace. Null selects the file-path-only DefaultLutResourceResolver.
   * @param mask_assets Reader of AI Mask assets, shared with the device workspace. Null selects
   *        DefaultMaskAssetReader.
   * @param ai_denoise Owner of the AI Denoise model session (integration plan, DN6). A full-size
   *        render with `ai_denoise` on runs the model through it. Null runs no model: such a
   *        render reports the input error of RequireDevelopInputForAiDenoise.
   */
  explicit Renderer(ExecutorRole role, PreparedSourceCache::UnpackFn unpack = {},
                    std::shared_ptr<const LutResourceResolver> lut_resources = nullptr,
                    std::shared_ptr<const MaskAssetReader>     mask_assets   = nullptr,
                    std::shared_ptr<DenoiseModelSession>       ai_denoise    = nullptr);
  ~Renderer();

  Renderer(const Renderer&)                    = delete;
  auto operator=(const Renderer&) -> Renderer& = delete;

  [[nodiscard]] auto Role() const -> ExecutorRole { return role_; }

  /**
   * @brief Render one frame of @p snapshot.
   *
   * An interactive renderer whose binding differs from the snapshot's key releases the previous
   * binding first. A batch renderer releases its result resources before it returns or throws.
   *
   * @pre No other render runs on this renderer.
   * @throws std::invalid_argument when `request.role` differs from @ref Role.
   * @throws std::runtime_error for invalid input, GPU execution, or presentation failure.
   */
  [[nodiscard]] auto Render(const PipelineGraphSnapshot&        snapshot,
                            const std::shared_ptr<ImageBuffer>& input,
                            const PipelineApplyRequest& request) -> std::shared_ptr<ImageBuffer>;

  /**
   * @brief Render one frame of @p snapshot like @ref Render, and also return the exact geometry
   *        and display encoding of the executed plan.
   *
   * @ref Render returns the `pixels` member of this result. `pixels` holds the host download
   * when `request.require_host_output` is true, and an empty buffer otherwise. An interactive
   * request with frame role QualityBase keeps only the sensor result and releases every
   * downstream result of this render after presentation and download.
   *
   * With `request.mask_coverage_probe`, the render also writes the R8 coverage of the probed Mask
   * into a coverage display target, and after the photo frame it publishes that coverage to
   * `request.mask_coverage_sink` with the identity and geometry of the photo frame (or clears the
   * channel when the render does not evaluate the Mask); `mask_coverage` of the result says
   * which. The probe changes no photo pixel and no result key.
   *
   * With `request.curve_input_histogram`, the grade pass of the requested Color Grade also counts
   * its curve input, and after the photo frame the render reads the counts and gives them to the
   * sink of the request with the identity of the frame (issue #888). When the plan has no such
   * Grade, the sink receives a histogram with no counts. The histogram changes no photo pixel and
   * no result key.
   *
   * With `request.pipeline_point_sample`, the render also records the mean of the square of the
   * requested pipeline value at the requested point (issue #1457), and after the photo frame it
   * gives the sample to the sink of the request. The sink gets one call for each request: the
   * sample, or a failure with its reason when the plan has no such Color Grade or the render
   * throws (also for a throw before the render starts, and after the second try of an out of
   * device memory render). The sample changes no photo pixel and no result key.
   *
   * @pre No other render runs on this renderer.
   * @throws std::invalid_argument when `request.role` differs from @ref Role, for a probe
   *         without an interactive role, a frame sink, and a coverage sink, for a curve input
   *         histogram without an interactive role and a histogram sink, or for a pipeline point
   *         sample without an interactive role and a sample sink.
   * @throws std::runtime_error for invalid input, GPU execution, presentation, coverage
   *         publication, or download failure. Nothing is returned for a failed render. A failed
   *         coverage publication happens after the photo frame and its results are published.
   *
   * A backend with a device memory limit (`kEnforcesDeviceMemoryLimit`, Vulkan) runs a render
   * that fails out of device memory one more time, after it gives back the GPU caches of this
   * renderer (#1301). The second failure throws: at the smallest preview size
   * (`DecodeRes::EIGHTH`) with `kSmallestRenderOutOfDeviceMemoryText` after the error text, so its
   * error record has the backend scope.
   */
  [[nodiscard]] auto RenderImage(const PipelineGraphSnapshot&        snapshot,
                                 const std::shared_ptr<ImageBuffer>& input,
                                 const PipelineApplyRequest& request) -> RenderedPipelineImage;

  /**
   * @brief Render one frame from explicit arguments; the request role is this renderer's role.
   */
  [[nodiscard]] auto Render(const PipelineGraphSnapshot&        snapshot,
                            const std::shared_ptr<ImageBuffer>& input, DecodeRes decode_res,
                            const RenderRequest& request, IFrameSink* sink,
                            const FrameCompletionSubmission& submission, bool require_host_output,
                            const std::optional<ExportColorProfileConfig>& output_color = {})
      -> std::shared_ptr<ImageBuffer>;

  /** @brief Source and static-plan cache counters since construction or ResetStats. */
  [[nodiscard]] auto Stats() const -> RenderSessionStats;
  void               ResetStats();

  /**
   * @brief Release every resource of the current binding and forget the binding.
   *
   * Drops published GPU results, transients, local tone caches, the plan cache, prepared
   * sources, and the neural demosaic workspace after the device is idle. The device and its
   * queue are kept, so the next render does not create GPU streams again.
   * @pre No render runs on this renderer.
   */
  void ReleaseBinding();

  /// Binding of the last interactive render; empty for a batch renderer and after a release.
  [[nodiscard]] auto Binding() const -> const std::optional<RenderBindingKey>& { return binding_; }

  /**
   * @brief Geometry of the last full photo frame (IsRenderReferenceFrame) that a render of this
   *        renderer presented to a sink; empty before the first one and after @ref ReleaseBinding.
   *
   * Coverage-only presentation (SM8 section 5.2) writes coverage on this grid, so the coverage
   * frame follows the photo frame that the viewport displays.
   */
  [[nodiscard]] auto PresentedFrameGeometry() const
      -> const std::optional<ResolvedRenderGeometry>& {
    return presented_frame_geometry_;
  }

  /// Live allocations of this renderer's device and source cache.
  [[nodiscard]] auto Resources() const -> RenderSessionResources;

  /**
   * @brief Address of the device, or 0 when none exists. Stable until the renderer is
   *        destroyed; tests use it to detect device reconstruction.
   */
  [[nodiscard]] auto DebugDeviceIdentity() const -> std::uintptr_t;

  /**
   * @brief Native queue/stream identity of the device, or 0 when none exists or the backend
   *        has no queue query. Tests use it to verify that batch renderers do not share a queue.
   */
  [[nodiscard]] auto DebugQueueIdentity() const -> std::uintptr_t;

  [[nodiscard]] auto Device() -> RenderDevice& {
    EnsureDevice();
    return *device_;
  }
  [[nodiscard]] auto Device() const -> const RenderDevice& {
    if (!device_) {
      throw std::runtime_error("Renderer: device has not been created");
    }
    return *device_;
  }

  [[nodiscard]] auto SourceCache() -> PreparedSourceCache& { return source_cache_; }
  [[nodiscard]] auto SourceCache() const -> const PreparedSourceCache& { return source_cache_; }
  [[nodiscard]] auto PlanCache() -> StaticExecutionPlanCache& { return plan_cache_; }
  [[nodiscard]] auto PlanCache() const -> const StaticExecutionPlanCache& { return plan_cache_; }

 private:
  /// @ref RenderImage without the failure call of the pipeline point sample sink: one try, and one
  /// more try after an out of device memory failure.
  [[nodiscard]] auto RenderImageWithMemoryRetry(const PipelineGraphSnapshot&        snapshot,
                                                const std::shared_ptr<ImageBuffer>& input,
                                                const PipelineApplyRequest&         request)
      -> RenderedPipelineImage;
  /// One try of @ref RenderImage.
  [[nodiscard]] auto RenderImageOnce(const PipelineGraphSnapshot&        snapshot,
                                     const std::shared_ptr<ImageBuffer>& input,
                                     const PipelineApplyRequest& request) -> RenderedPipelineImage;
  void               EnsureDevice();
  void               ReleaseDeviceResources();

  ExecutorRole                    role_;
  std::unique_ptr<RenderDevice>   device_;
  PreparedSourceCache::UnpackFn   unpack_;
  PreparedSourceCache             source_cache_;
  StaticExecutionPlanCache        plan_cache_{Backend::kCapabilityVersion};
  std::optional<RenderBindingKey> binding_;
  std::optional<ResolvedRenderGeometry>      presented_frame_geometry_;
  std::shared_ptr<const LutResourceResolver> lut_resources_;
  std::shared_ptr<const MaskAssetReader>     mask_assets_;
  std::shared_ptr<DenoiseModelSession>       ai_denoise_;
};

template <class Backend>
Renderer<Backend>::Renderer(ExecutorRole role, PreparedSourceCache::UnpackFn unpack,
                            std::shared_ptr<const LutResourceResolver> lut_resources,
                            std::shared_ptr<const MaskAssetReader>     mask_assets,
                            std::shared_ptr<DenoiseModelSession>       ai_denoise)
    : role_(role),
      device_(),
      unpack_(unpack ? std::move(unpack)
                     : PreparedSourceCache::UnpackFn{[](std::span<const std::byte> encoded,
                                                        DecodeRes                  decode_res) {
                         return LoadEncodedImage(encoded, decode_res);
                       }}),
      source_cache_(unpack_),
      plan_cache_(Backend::kCapabilityVersion),
      lut_resources_(lut_resources ? std::move(lut_resources) : DefaultLutResourceResolver()),
      mask_assets_(mask_assets ? std::move(mask_assets) : DefaultMaskAssetReader()),
      ai_denoise_(std::move(ai_denoise)) {}

template <class Backend>
Renderer<Backend>::~Renderer() = default;

template <class Backend>
void Renderer<Backend>::EnsureDevice() {
  if (device_) {
    return;
  }
  device_ = std::make_unique<RenderDevice>();
  device_->Workspace().SetLutResources(lut_resources_);
  device_->Workspace().SetMaskAssets(mask_assets_);
  if (role_ == ExecutorRole::Batch) {
    if constexpr (requires {
                    { device_->Workspace().Device().UseDedicatedQueue() };
                  }) {
      // Batch devices get an isolated submission stream (CUDA uses a stream per command
      // context; OpenCL a dedicated command queue) so parallel batch renders never share one
      // queue object.
      device_->Workspace().Device().UseDedicatedQueue();
    }
  }
  const char* label = role_ == ExecutorRole::Batch ? "batch" : "interactive";
  device_->SetErrorReporter([label](std::string_view message) {
    ALCEDO_LOG_ERROR(Render) << Backend::kName << " DAG " << label << " render failed: " << message;
  });
}

template <class Backend>
auto Renderer<Backend>::Stats() const -> RenderSessionStats {
  const auto         source = source_cache_.GetStats();
  const auto         plan   = plan_cache_.GetStats();
  RenderSessionStats stats;
  stats.prepared_source_hits     = source.hits;
  stats.prepared_source_misses   = source.misses;
  stats.libraw_open_unpack_count = source.libraw_open_unpack_count;
  stats.plan_cache_hits          = plan.hits;
  stats.plan_cache_misses        = plan.misses;
  stats.plan_compile_count       = plan.compiles;
  if (device_) {
    stats.pass = device_->PassStats();
  }
  return stats;
}

template <class Backend>
void Renderer<Backend>::ResetStats() {
  source_cache_.ResetStats();
  plan_cache_.ResetStats();
  if (device_) {
    device_->ResetPassStats();
  }
}

template <class Backend>
void Renderer<Backend>::ReleaseDeviceResources() {
  if (!device_) {
    return;
  }
  device_->WaitIdle();
  device_->Workspace().ReleaseSessionResources();
  if constexpr (requires(RenderDevice& device) { device.ReleaseNeuralDemosaicWorkspace(); }) {
    device_->ReleaseNeuralDemosaicWorkspace();
  }
  if constexpr (requires(RenderDevice& device) {
                  device.Workspace().Device().ReleaseKeptMemory();
                }) {
    // Vulkan (#1283): the memory that the exports of a queue kept for the next export, with the
    // AI Denoise session (#1287).
    device_->Workspace().Device().ReleaseKeptMemory();
  }
}

template <class Backend>
void Renderer<Backend>::ReleaseBinding() {
  source_cache_.Clear();
  plan_cache_.Clear();
  binding_.reset();
  presented_frame_geometry_.reset();
  ReleaseDeviceResources();
  if (device_) {
    device_->ResetPassStats();
  }
}

template <class Backend>
auto Renderer<Backend>::Resources() const -> RenderSessionResources {
  RenderSessionResources resources;
  resources.prepared_source_host_bytes  = source_cache_.HostBytesUsed();
  resources.prepared_source_entry_count = source_cache_.EntryCount();
  if (!device_) {
    return resources;
  }
  const auto& workspace              = device_->Workspace();
  resources.published_result_count   = workspace.Images().PublishedCount();
  resources.texture_pool_used_bytes  = workspace.Textures().UsedBytes();
  resources.texture_pool_entry_count = workspace.Textures().EntryCount();
  resources.transient_used_bytes     = workspace.TransientBuffers().used_bytes();
  resources.transient_capacity_bytes = workspace.TransientBuffers().capacity_bytes();
  resources.transient_slab_count     = workspace.TransientBuffers().slab_count();
  resources.parameter_slot_count     = workspace.Parameters().SlotCount();
  resources.parameter_capacity_bytes = workspace.Parameters().capacity_bytes();
  resources.session_value_ids        = workspace.Images().CurrentValueIds();
  return resources;
}

template <class Backend>
auto Renderer<Backend>::DebugDeviceIdentity() const -> std::uintptr_t {
  return reinterpret_cast<std::uintptr_t>(device_.get());
}

template <class Backend>
auto Renderer<Backend>::DebugQueueIdentity() const -> std::uintptr_t {
  std::uintptr_t identity = 0;
  if (device_) {
    if constexpr (requires {
                    { device_->Workspace().Device().NativeQueue() };
                  }) {
      identity = reinterpret_cast<std::uintptr_t>(device_->Workspace().Device().NativeQueue());
    }
  }
  return identity;
}

}  // namespace alcedo
