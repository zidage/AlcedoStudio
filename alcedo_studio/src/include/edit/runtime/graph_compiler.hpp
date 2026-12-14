//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

#include "edit/geometry/render_request.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/runtime/develop_compile_source.hpp"
#include "edit/runtime/execution_plan.hpp"

namespace alcedo {

/**
 * @brief Builds Develop -> every backbone Color Grade -> DRT. Does not allocate GPU memory.
 *
 * Validates the document graph and image backbone. Zero Color Grades omits
 * PrimaryColorGrade and feeds DRT from Develop. Each Color Grade is a distinct pass
 * with explicit scene (and optional mask) bindings; the node id need not be grade.primary.
 * SensorDevelop, GeometryResample, and CameraToAp1 are separate compiled passes with
 * distinct GraphValueIds. DRT/Post neighborhood steps and the display transform are
 * recorded on the compiled DRT node.
 *
 * The static plan key covers graph topology, adjustment types and order, source layout,
 * and backend capability version. Selecting Neural Engine replaces the develop output
 * extent with the student-tiled neural rectangle, so that selection is part of the key.
 * Viewport, crop, CCT, Grade values, and DRT values are bound per frame and do not
 * recompile the static pass list.
 */
class GraphCompiler {
 public:
  /**
   * @brief Compile pass list and parameter bindings. Does not resolve viewport geometry.
   *
   * @param backend_capability_version Backend trait revision mixed into @ref StaticPlanKey.
   */
  [[nodiscard]] static auto CompileStatic(const PipelineDocument&     document,
                                          const DevelopCompileSource& source,
                                          std::uint32_t backend_capability_version = 0)
      -> ExecutionPlan;

  /**
   * @brief Fill @p plan.geometry from the document crop/rotation and the per-frame request.
   *
   * With `request.document_geometry == RotatedUncroppedSource` the frame uses a full-frame crop,
   * the document rotation, and the bounding box of the rotated source. With `ReferenceSource` the
   * frame uses a full-frame crop and no rotation (EditSpace is ReferenceSpace). The document is
   * only read.
   *
   * A region render (a visible rect that is not the whole frame) is enlarged by the support of the
   * enabled neighborhood operations of the plan (Grade Clarity and Grade Sharpen, and the DRT/Post
   * Clarity, Sharpen, and Halation), on the same render grid (PadRenderGeometry, #1492): @p
   * plan.geometry is the enlarged render, @p plan.output_geometry the requested one, and @p
   * plan.output_region the requested pixels in the enlarged render. The margin is the sum of the
   * supports, rounded up to a power of two, so a radius drag changes the render size rarely. The
   * origin of the enlarged render falls on the pyramid grid of the largest Clarity band (#1493).
   *
   * Does not change @p plan.static_key or the pass list. Must run before execute.
   * @throws std::runtime_error when a compiled neighborhood adjustment is missing from @p document.
   */
  static void               BindFrameGeometry(ExecutionPlan& plan, const PipelineDocument& document,
                                              const RenderRequest& request);

  /**
   * @brief CompileStatic plus BindFrameGeometry. Existing tests and one-shot callers use this.
   */
  [[nodiscard]] static auto Compile(const PipelineDocument&     document,
                                    const DevelopCompileSource& source,
                                    const RenderRequest&        request) -> ExecutionPlan;

  /**
   * @brief True when topology, source layout, or backend capability differs from @p previous.
   *
   * Parameter values and viewport are not inputs and never force a recompile.
   */
  [[nodiscard]] static auto NeedsRecompile(const ExecutionPlan&        previous,
                                           const PipelineDocument&     document,
                                           const DevelopCompileSource& source) -> bool;

  [[nodiscard]] static auto MakeStaticPlanKey(const PipelineDocument&     document,
                                              const DevelopCompileSource& source,
                                              std::uint32_t backend_capability_version = 0)
      -> StaticPlanKey;
};

}  // namespace alcedo
