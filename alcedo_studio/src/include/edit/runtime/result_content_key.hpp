//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <map>
#include <span>

#include "edit/geometry/resolved_render_geometry.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/input/prepared_raw_input.hpp"
#include "edit/runtime/content_key.hpp"
#include "edit/runtime/execution_plan.hpp"
#include "edit/runtime/runtime_revision.hpp"

namespace alcedo {

/**
 * @brief Content keys and extents for one product frame's GPU result cache lookups.
 *
 * Viewport is in @ref geometry_scene_source only. CCT/tint is in @ref develop_image only.
 * Each compiled output also has an entry in @ref values keyed by @ref GraphValueId.
 * @ref primary_grade is the first compiled Color Grade scene key, or a no-Grade
 * identity derived from Develop when the backbone has none.
 *
 * @ref film_uv_table and @ref film_print_table follow only the selections of the film print, so a
 * slider change keeps them. They are empty for other DRT methods.
 */
struct FrameResultContentKeys {
  ContentKey                           sensor_linear{};
  ContentKey                           geometry_scene_source{};
  ContentKey                           develop_image{};
  ContentKey                           primary_grade{};
  ContentKey                           drt_display{};
  ContentKey                           mask{};
  ContentKey                           film_uv_table{};
  ContentKey                           film_print_table{};
  ImageExtent                          sensor_extent{};
  ImageExtent                          geometry_extent{};
  std::map<GraphValueId, ContentKey>   values;

  /**
   * @brief Content key for @p id, or empty when that value was not hashed.
   *
   * Does not throw. Callers that require a compiled output must check Empty().
   */
  [[nodiscard]] auto Value(const GraphValueId& id) const -> ContentKey {
    const auto it = values.find(id);
    return it == values.end() ? ContentKey{} : it->second;
  }

  /**
   * @brief Scene-image key for Color Grade @p id, or empty when it was not compiled.
   */
  [[nodiscard]] auto GradeScene(const NodeId& id) const -> ContentKey {
    return Value(GraphValueId{id, PortId{"image"}});
  }
};

/**
 * @brief Hash PreparedSourceKey fields. Viewport is omitted.
 */
[[nodiscard]] auto HashPreparedSourceKey(const PreparedSourceKey& key) -> ContentKey;

/**
 * @brief Hash RAW linearization fields used by SensorDevelop.
 */
[[nodiscard]] auto HashLinearizationParams(const RawLinearizationParams& linearization)
    -> ContentKey;

/**
 * @brief Hash the full ResolvedRenderGeometry, including crop, rotation, ROI, and sampling.
 */
[[nodiscard]] auto HashResolvedRenderGeometry(const ResolvedRenderGeometry& geometry) -> ContentKey;

/**
 * @brief Canonical LLF/crop identity. Viewport ROI and render extent are omitted.
 */
[[nodiscard]] auto HashCanonicalReferenceIdentity(const ExecutionPlan& plan,
                                                  const PreparedRawInput& input) -> ContentKey;

/**
 * @brief Viewport-inclusive frame identity for resampled image results.
 */
[[nodiscard]] auto HashFrameImageIdentity(const ExecutionPlan& plan, const PreparedRawInput& input,
                                          RuntimeRevision document_epoch) -> ContentKey;

/**
 * @brief SensorDevelop identity: prepared source, linearization, and implementation version.
 *
 * Develop operator values are not mixed; those use dependency revisions.
 */
[[nodiscard]] auto HashSensorSourceIdentity(const PreparedRawInput& input) -> ContentKey;

/**
 * @brief Identity of the canonical LLF reference for @p grade_id. Viewport ROI is omitted.
 *
 * Includes prepared source, user crop/rotation, CameraColor params, every preceding
 * Color Grade, this Grade's mask, and this Grade's Basic Tone and local-tone
 * adjustments. This Grade's Color adjustments (Curve through LMT) run after the LLF
 * stage and are not mixed. Viewport, render extent, and dynamic scale are not mixed.
 *
 * @param grade_id Compiled Color Grade that owns the LLF stage.
 * @throws std::runtime_error when @p grade_id is not a compiled Color Grade.
 */
[[nodiscard]] auto HashLlfReferenceKey(const ExecutionPlan& plan, const PreparedRawInput& input,
                                       const PipelineDocument& document, const NodeId& grade_id)
    -> ContentKey;

/**
 * @brief @ref HashLlfReferenceKey for the first compiled Color Grade, or shared
 * identity alone when the backbone has none.
 */
[[nodiscard]] auto HashLlfReferenceKey(const ExecutionPlan& plan, const PreparedRawInput& input,
                                       const PipelineDocument& document) -> ContentKey;

/**
 * @brief Identity of the canonical LLF source pyramid for @p grade_id.
 *
 * Viewport ROI, this Grade's Shadows/Highlights slider values, and this Grade's Color
 * adjustments are omitted, so a slider edit or a Curve edit can reuse the source.
 * Preceding Grades are mixed in full, including their local-tone sliders.
 *
 * @param grade_id Compiled Color Grade that owns the LLF stage.
 * @throws std::runtime_error when @p grade_id is not a compiled Color Grade.
 */
[[nodiscard]] auto HashLlfSourceKey(const ExecutionPlan& plan, const PreparedRawInput& input,
                                    const PipelineDocument& document, const NodeId& grade_id)
    -> ContentKey;

/**
 * @brief @ref HashLlfSourceKey for the first compiled Color Grade, or shared
 * identity alone when the backbone has none.
 */
[[nodiscard]] auto HashLlfSourceKey(const ExecutionPlan& plan, const PreparedRawInput& input,
                                    const PipelineDocument& document) -> ContentKey;

/**
 * @brief Hash pass inputs in PortId order. Does not sort by content hash.
 *
 * @param inputs Consumer ports and producer values. Duplicate ports are hashed twice.
 * @param produced Content key of each producer. Missing producers throw.
 * @throws std::runtime_error when an input has no producer key.
 */
[[nodiscard]] auto HashBoundInputs(std::span<const CompiledPassInput>     inputs,
                                   const std::map<GraphValueId, ContentKey>& produced)
    -> ContentKey;

/**
 * @brief Content identity of an all-disabled nonempty Mask list (zero coverage).
 *
 * Distinct from an empty list, which mixes no Mask key into the Grade.
 */
[[nodiscard]] auto AllDisabledMaskUnionKey() -> ContentKey;

/**
 * @brief Hash the input of the whole-image Dehaze analysis.
 *
 * Includes Develop, canonical geometry, visible grades, masks, and resolved LUT identities.
 * The request strength and the viewport, diffusion, and display settings are omitted.
 * @pre The plan has bound Dehaze settings.
 */
[[nodiscard]] auto HashDehazeAnalysisInput(const ExecutionPlan& plan, const PreparedRawInput& input,
                                           const PipelineDocument&                document,
                                           const std::map<NodeId, std::uint64_t>& lut_identities)
    -> ContentKey;

/**
 * @brief Build layer keys for the current document, prepared source, and bound geometry.
 *
 * @pre @p plan.geometry is the per-frame ResolvedRenderGeometry.
 */
[[nodiscard]] auto BuildFrameResultContentKeys(
    const ExecutionPlan& plan, const PreparedRawInput& input, const PipelineDocument& document)
    -> FrameResultContentKeys;

}  // namespace alcedo
