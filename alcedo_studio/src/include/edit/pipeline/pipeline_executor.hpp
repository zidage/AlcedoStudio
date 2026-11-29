//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>

#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/input/ai_denoise_model_session.hpp"
#include "edit/pipeline/pipeline_accelerator.hpp"
#include "edit/runtime/executor_role.hpp"
#include "edit/runtime/lut_resource_resolver.hpp"
#include "edit/runtime/mask_asset_reader.hpp"
#include "edit/runtime/mask_coverage_selection.hpp"
#include "edit/runtime/pipeline_apply_request.hpp"
#include "edit/runtime/rendered_pipeline_image.hpp"
#include "image/image_buffer.hpp"
#include "ui/edit_viewer/frame_sink.hpp"
#include "ui/edit_viewer/mask_coverage_sink.hpp"

namespace alcedo {
#if defined(HAVE_CUDA) || defined(HAVE_METAL) || defined(HAVE_OPENCL) || defined(HAVE_VULKAN)
// Renderer<Backend> is defined in backend headers that pull in CUDA / OpenCL / Metal / Vulkan
// device types; this header is included by app and UI code that must not see them. The members below
// hold renderers only through shared_ptr, and pipeline_executor.cpp includes every definition.
template <class Backend>
class Renderer;
#endif
#ifdef HAVE_CUDA
class CudaBackend;
using CudaRenderer        = Renderer<CudaBackend>;
using CudaProductRenderer = CudaRenderer;
#endif
#ifdef HAVE_METAL
class MetalBackend;
using MetalRenderer        = Renderer<MetalBackend>;
using MetalProductRenderer = MetalRenderer;
#endif
#ifdef HAVE_OPENCL
class OpenClBackend;
using OpenClRenderer        = Renderer<OpenClBackend>;
using OpenClProductRenderer = OpenClRenderer;
#endif
#ifdef HAVE_VULKAN
class VulkanBackend;
using VulkanRenderer = Renderer<VulkanBackend>;
#endif

/**
 * @brief Renders immutable pipeline graph snapshots on the selected GPU backend.
 *
 * Holds no document. Every Apply receives the snapshot to render; the executor keeps only GPU
 * state: the render lock, the accelerator selection, the attached frame sink, and one lazily
 * created renderer per compiled backend and served role.
 *
 * Roles (@ref ExecutorRole): an executor constructed with one role serves only that role, so it
 * owns exactly one renderer per backend. Owners: the editor render port owns one Interactive
 * executor; ThumbnailService and ExportService own Batch executors.
 */
class PipelineExecutor {
 private:
  // Sole ownership of the executor for one frame of work: whoever holds this lock may configure,
  // Apply (including present slot wait), or release the binding. The scheduler holds it for the
  // whole task. An owner whose every use runs on one worker thread has exclusive access without
  // it.
  std::mutex                   render_lock_;

  bool                         serves_interactive_           = false;
  bool                         serves_batch_                 = false;

  AcceleratorBackendPreference accelerator_preference_       = AcceleratorBackendPreference::TestDefault;
  GpuBackendKind               resolved_accelerator_backend_ = GpuBackendKind::None;

  IFrameSink*                  frame_sink_                   = nullptr;

  /// Resolver every renderer of this executor uses for Color Grade LUT references.
  std::shared_ptr<const LutResourceResolver> lut_resources_;

  /// Reader every renderer of this executor uses for the R8 assets of AI Masks.
  std::shared_ptr<const MaskAssetReader>     mask_assets_;

  /// The owner of the AI Denoise model session that every renderer of this executor uses.
  std::shared_ptr<DenoiseModelSession>       ai_denoise_;

  /// Renderers of one backend, one per served role; each is created by its first Apply.
  template <class RendererType>
  struct RoleRenderers {
    std::shared_ptr<RendererType> interactive;
    std::shared_ptr<RendererType> batch;
  };
#ifdef HAVE_CUDA
  RoleRenderers<CudaRenderer> cuda_renderers_;
#endif
#ifdef HAVE_METAL
  RoleRenderers<MetalRenderer> metal_renderers_;
#endif
#ifdef HAVE_OPENCL
  RoleRenderers<OpenClRenderer> opencl_renderers_;
#endif
#ifdef HAVE_VULKAN
  RoleRenderers<VulkanRenderer> vulkan_renderers_;
#endif

  /// Shared body of Apply and ApplyImage: the renderer of the resolved backend and request role.
  auto Render(const PipelineGraphSnapshot& snapshot, const std::shared_ptr<ImageBuffer>& input,
              const PipelineApplyRequest& request) -> RenderedPipelineImage;

 public:
  /**
   * @brief Executor that serves only @p role. Resolves the Auto accelerator preference.
   * @param lut_resources Resolver for Color Grade LUT references, handed to every renderer this
   *        executor creates. The application passes the LUT library; null selects the
   *        file-path-only DefaultLutResourceResolver.
   * @param mask_assets Reader of the AI Mask assets of the project, handed to every renderer this
   *        executor creates. Null selects DefaultMaskAssetReader, which fails each read.
   * @param ai_denoise Owner of the AI Denoise model session, handed to every renderer this
   *        executor creates. Null selects @ref ProcessAiDenoiseSession.
   */
  explicit PipelineExecutor(ExecutorRole                               role,
                            std::shared_ptr<const LutResourceResolver> lut_resources = nullptr,
                            std::shared_ptr<const MaskAssetReader>     mask_assets   = nullptr,
                            std::shared_ptr<DenoiseModelSession>       ai_denoise    = nullptr);

  /**
   * @brief The AI Denoise model session that executors use by default
   *        (ProcessDenoiseModelSession() of the library of this class).
   *
   * On Windows this class is in the EditPipeline DLL, which has its own copy of the static
   * EditInput library and so its own process session. The application sets the model folder,
   * reads the installed model, checks the platform, and releases the session through this
   * function, so that it reaches the instance that the renders use (AI Denoise plan, DN7).
   */
  [[nodiscard]] static auto ProcessAiDenoiseSession()
      -> const std::shared_ptr<DenoiseModelSession>&;

  /// The AI Denoise model session of this executor.
  [[nodiscard]] auto AiDenoiseSession() const -> const std::shared_ptr<DenoiseModelSession>& {
    return ai_denoise_;
  }

  [[nodiscard]] auto Serves(ExecutorRole role) const -> bool {
    return role == ExecutorRole::Interactive ? serves_interactive_ : serves_batch_;
  }

  /**
   * @brief Select the accelerator for later renders.
   * @pre Caller holds GetRenderLock() or has exclusive access.
   * Existing renderers and the attached frame sink are kept. A render with a backend that has no
   * compiled renderer throws; no other backend runs in its place.
   */
  void               SetAcceleratorBackendPreference(AcceleratorBackendPreference preference);
  [[nodiscard]] auto GetAcceleratorBackendPreference() const -> AcceleratorBackendPreference {
    return accelerator_preference_;
  }
  [[nodiscard]] auto GetResolvedAcceleratorBackend() const -> GpuBackendKind {
    return resolved_accelerator_backend_;
  }

  auto GetRenderLock() -> std::mutex& { return render_lock_; }

  /**
   * @brief Render @p snapshot with an immutable per-task request.
   *
   * Runs on the renderer of the resolved backend and of `request.role`. The interactive renderer
   * releases every resource of its previous binding when the snapshot's lineage or element
   * differs from it. Neither the snapshot nor the request is stored on the executor.
   *
   * @pre Caller holds GetRenderLock(); camera/profile data is already bound on the document.
   * @param snapshot Graph to render; only read. The caller keeps it alive for the call.
   * @param request Carries the role and the cancel callback.
   * @throws std::invalid_argument when this executor does not serve `request.role`.
   * @throws std::runtime_error for missing backend, decode, GPU, or presentation failure.
   *         Batch result resources are released after GPU last-use or on the failure path.
   */
  auto Apply(const PipelineGraphSnapshot& snapshot, std::shared_ptr<ImageBuffer> input,
             const PipelineApplyRequest& request) -> std::shared_ptr<ImageBuffer>;

  /**
   * @brief Render @p snapshot to host pixels and return them with the exact geometry and display
   *        encoding of the executed plan.
   *
   * Same renderer, binding rule, and failure behavior as @ref Apply; @ref Apply returns the
   * `pixels` member of the same render. The request's own sink is used: a null sink presents
   * nothing, whatever sink is attached to the executor.
   *
   * @pre Caller holds GetRenderLock() or has exclusive access; `request.require_host_output`.
   * @throws std::invalid_argument when this executor does not serve `request.role` or host
   *         output is not requested.
   * @throws std::runtime_error for missing backend, decode, GPU, presentation, or download
   *         failure. Nothing is returned for a failed render.
   */
  auto ApplyImage(const PipelineGraphSnapshot& snapshot, std::shared_ptr<ImageBuffer> input,
                  const PipelineApplyRequest& request) -> RenderedPipelineImage;

  /**
   * @brief Coverage-only presentation of @p selection (SM8 C4, C5): the processed coverage of the
   *        candidate or committed AI Mask, written on the grid of the last presented photo frame
   *        and handed to the coverage channel @p sink.
   *
   * Runs PresentMaskCoverage on the device of the interactive renderer of the resolved backend,
   * with the geometry of its last presented full photo frame (Renderer::PresentedFrameGeometry)
   * and @p mask. It compiles and executes no photo DAG and changes no photo result or binding.
   *
   * @pre Caller holds GetRenderLock() or has exclusive access; this executor serves Interactive.
   * @return Published, or DiscardedForImageChange when the viewport changed image first.
   * @throws std::runtime_error with a "Mask coverage display:" message when no photo frame of the
   *         current binding was presented, and every error of PresentMaskCoverage (validation,
   *         acquisition, display write, transfer). The displayed coverage then stays unchanged.
   */
  auto PresentMaskCoverage(const MaskCoverageSelection& selection, MaskCoverageInvertOpacity mask,
                           const MaskCoverageFrameIdentity& identity, IMaskCoverageSink& sink)
      -> MaskCoveragePublication;

  /// Attach the editor frame sink that later requests read. Caller holds render_lock_ or has
  /// exclusive access.
  void AttachFrameSink(IFrameSink* frame_sink) { frame_sink_ = frame_sink; }
  /// Clear the attached frame sink so no later request presents to it. Caller holds render_lock_
  /// or has exclusive access.
  void DetachFrameSink() { frame_sink_ = nullptr; }

  // Returns the raw frame sink pointer. Caller holds render_lock_ or has exclusive access.
  auto GetFrameSink() const -> IFrameSink* { return frame_sink_; }

  /// Viewport region of the attached frame sink, or nullopt when no sink is attached.
  auto GetViewportRenderRegion() const -> std::optional<ViewportRenderRegion>;

  /**
   * @brief Release every GPU and host resource bound to the last rendered image, in every
   *        created renderer. Devices and the frame sink are kept.
   * @pre Caller holds GetRenderLock() or has exclusive access.
   */
  void               ReleaseBinding();

  /**
   * @brief End the AI Denoise model session and free its device memory (integration plan, 2.3):
   *        the editor GPU release and the editor close call it after @ref ReleaseBinding. The
   *        session is process-wide, so this also releases it for the other executors; their next
   *        run creates it again. Waits for a model run in progress.
   */
  void               ReleaseAiDenoiseSession();

  /**
   * @brief GPU bytes the created renderers hold: texture pool, transient arena capacity, and
   *        parameter arena capacity.
   * @pre Caller holds GetRenderLock() or has exclusive access.
   */
  [[nodiscard]] auto DeviceResourceBytes() const -> std::size_t;

#ifdef HAVE_CUDA
  [[nodiscard]] auto DebugCudaRenderer() -> CudaRenderer* {
    return cuda_renderers_.interactive.get();
  }
  [[nodiscard]] auto DebugCudaProductRenderer() -> CudaRenderer* { return DebugCudaRenderer(); }
  [[nodiscard]] auto DebugCudaBatchRenderer() -> CudaRenderer* {
    return cuda_renderers_.batch.get();
  }
#endif
#ifdef HAVE_METAL
  [[nodiscard]] auto DebugMetalRenderer() -> MetalRenderer* {
    return metal_renderers_.interactive.get();
  }
  [[nodiscard]] auto DebugMetalBatchRenderer() -> MetalRenderer* {
    return metal_renderers_.batch.get();
  }
#endif
#ifdef HAVE_OPENCL
  [[nodiscard]] auto DebugOpenClRenderer() -> OpenClRenderer* {
    return opencl_renderers_.interactive.get();
  }
  [[nodiscard]] auto DebugOpenClBatchRenderer() -> OpenClRenderer* {
    return opencl_renderers_.batch.get();
  }
#endif
#ifdef HAVE_VULKAN
  [[nodiscard]] auto DebugVulkanRenderer() -> VulkanRenderer* {
    return vulkan_renderers_.interactive.get();
  }
  [[nodiscard]] auto DebugVulkanBatchRenderer() -> VulkanRenderer* {
    return vulkan_renderers_.batch.get();
  }
#endif
};
};  // namespace alcedo
