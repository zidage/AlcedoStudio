//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "edit/runtime/graph_compiler.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "edit/geometry/render_geometry_resolver.hpp"
#include "edit/geometry/source_geometry.hpp"
#include "edit/graph/adjustment_ownership.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/i_node_model.hpp"
#include "edit/graph/pipeline_graph.hpp"
#include "edit/mask/mask_model.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/operator_type_id.hpp"
#include "edit/runtime/adjustment_runtime.hpp"
#include "edit/runtime/develop_demosaic.hpp"
#include "edit/runtime/local_tone_mapping.hpp"

namespace alcedo {
namespace {

constexpr std::size_t kAlign = 256;

auto                  AlignUp(std::size_t value, std::size_t alignment) -> std::size_t {
  return (value + alignment - 1) & ~(alignment - 1);
}

auto PlaneBytes(std::size_t pixels, std::size_t bytes_per_pixel) -> std::size_t {
  return AlignUp(pixels * bytes_per_pixel, kAlign);
}

auto EstimateDevelopTransientBytes(const DevelopCompileSource& source) -> std::size_t {
  if (source.kind == DevelopInputKind::DirectRgb || source.kind == DevelopInputKind::Raster ||
      source.kind == DevelopInputKind::DenoisedRgb) {
    // Raster: uploaded RGBA (at most 16 bytes) + linearized RGB, then the packed copy.
    const auto pixels =
        static_cast<std::size_t>(source.host_extent.width) * source.host_extent.height;
    // Uploaded RGBA + linear RGB + HLR RGB and aligned reduction scalars.
    return PlaneBytes(pixels, 16) + 2 * PlaneBytes(pixels, 12) + 4 * kAlign;
  }
  const std::size_t pixels =
      static_cast<std::size_t>(source.host_extent.width) * source.host_extent.height;
  const std::size_t cfa_u16 = PlaneBytes(pixels, 2);
  const std::size_t cfa_f32 = PlaneBytes(pixels, 4);
  const std::size_t stats   = AlignUp(4 + 16 + 16, kAlign);
  const std::size_t pad     = 64 * kAlign;
  if (source.kind == DevelopInputKind::XTransCfa) {
    // U16 CFA + F32 CFA + green + RGB + HLR RGB. HLR coexists with the RGB plane.
    return cfa_u16 + cfa_f32 + PlaneBytes(pixels, 4) + PlaneBytes(pixels, 12) +
           PlaneBytes(pixels, 12) + stats + pad;
  }
  // Bayer: the larger of the two Bayer methods, Neural Engine with HLR: U16 CFA + F32 CFA + the
  // RGBA canvas + HLR RGB. LMMSE holds less: the CFA code, the difference words (a quarter of a
  // plane), and the three planes of HLR.
  return cfa_u16 + cfa_f32 + PlaneBytes(pixels, 16) + PlaneBytes(pixels, 12) + stats + pad;
}

auto EstimatePeakTransientBytes(const DevelopCompileSource& source) -> std::size_t {
  const std::size_t llf = local_tone_mapping::EstimateLlfTransientBytes(
      static_cast<int>(source.full_reference_extent.width),
      static_cast<int>(source.full_reference_extent.height), kAlign);
  return (std::max)(EstimateDevelopTransientBytes(source), llf);
}

/**
 * @brief Reads the document geometry for the frame. ReferenceSource uses identity geometry.
 *        The editing view resolves its placement from the same crop and rotation as the product.
 */
auto ImageParamsForRequest(const PipelineDocument& document, DocumentGeometryUse use)
    -> ImageGeometryParams {
  if (use == DocumentGeometryUse::ReferenceSource) {
    return {};
  }
  return document.Geometry().RenderParams();
}

auto MixU64(std::uint64_t hash, std::uint64_t value) -> std::uint64_t {
  hash ^= value;
  hash *= 1099511628211ull;
  return hash;
}

auto MixText(std::uint64_t hash, std::string_view text) -> std::uint64_t {
  hash = MixU64(hash, Fnv1a64(text));
  return MixU64(hash, 0xFFull);
}

auto CompileAdjustmentAlgorithm(const OperatorTypeId& type) -> CompiledAdjustmentAlgorithm {
  if (type == type_ids::Shadows() || type == type_ids::Highlights()) {
    return CompiledAdjustmentAlgorithm::LocalLaplacian;
  }
  if (type == type_ids::Clarity() || type == type_ids::GradeClarity() ||
      type == type_ids::Sharpen() || type == type_ids::GradeSharpen() ||
      type == type_ids::Halation() || type == type_ids::FilmGrain()) {
    return CompiledAdjustmentAlgorithm::Neighborhood;
  }
  return CompiledAdjustmentAlgorithm::Pointwise;
}

/// What a region render needs for the neighborhood operations of a plan.
struct NeighborhoodReach {
  /// The render pixels around an output pixel that the operations read: the sum of their
  /// supports, as each one reads the output of the one before.
  std::uint32_t margin    = 0;
  /// The multiple of render pixels for the origin of the render: the largest grid alignment of
  /// the operations (a power of two).
  std::uint32_t alignment = 1;
};

/// Adds the support and the grid alignment of one neighborhood adjustment to @p reach; nothing
/// when it is disabled.
void AddAdjustmentReach(const IOperatorModel& model, const OperatorTypeId& type,
                        const ResolvedRenderGeometry& geometry, NeighborhoodReach& reach) {
  const auto behavior = ResolveAdjustmentBehavior(type);
  // Film Grain makes its noise from reference coordinates and reads no other image pixel.
  if (behavior == AdjustmentBehavior::FilmGrain) {
    return;
  }
  const auto params = MakeGradeNeighborParams(model, behavior, geometry);
  if (params.enabled == 0U) {
    return;
  }
  reach.margin += NeighborhoodSupportRadius(params);
  reach.alignment = std::max(reach.alignment, NeighborhoodGridAlignment(params));
}

/// The support and the grid alignment of the neighborhood operations of @p plan.
auto NeighborhoodReachOf(const ExecutionPlan& plan, const PipelineDocument& document,
                         const ResolvedRenderGeometry& geometry) -> NeighborhoodReach {
  NeighborhoodReach reach;
  for (const auto& compiled_grade : plan.grade_nodes) {
    const auto* grade =
        dynamic_cast<const ColorGradeNodeModel*>(document.Graph().FindNode(compiled_grade.node_id));
    if (grade == nullptr) {
      throw std::runtime_error("GraphCompiler: compiled Color Grade is missing");
    }
    for (const auto& compiled : compiled_grade.adjustments) {
      if (compiled.algorithm != CompiledAdjustmentAlgorithm::Neighborhood) {
        continue;
      }
      const auto* model = grade->FindAdjustment(compiled.instance_id);
      if (model == nullptr) {
        throw std::runtime_error("GraphCompiler: compiled adjustment " +
                                 std::string{compiled.instance_id.Value()} + " is missing");
      }
      AddAdjustmentReach(*model, compiled.type, geometry, reach);
    }
  }
  const auto* drt = document.Drt();
  if (drt != nullptr) {
    for (const auto& compiled : plan.drt.post_adjustments) {
      const auto* model = drt->FindAdjustment(compiled.instance_id);
      if (model == nullptr) {
        throw std::runtime_error("GraphCompiler: compiled adjustment " +
                                 std::string{compiled.instance_id.Value()} + " is missing");
      }
      AddAdjustmentReach(*model, compiled.type, geometry, reach);
    }
  }
  return reach;
}

/// @p margin rounded up to a power of two of at least 8, or 0: a radius drag then changes the
/// size of a region render, and so its cached Develop result, only at a power of two.
auto RoundNeighborhoodMargin(std::uint32_t margin) -> std::uint32_t {
  if (margin == 0) {
    return 0;
  }
  return std::bit_ceil(std::max<std::uint32_t>(margin, 8U));
}

auto StageKindFor(CompiledAdjustmentAlgorithm algorithm) -> CompiledGradeStageKind {
  switch (algorithm) {
    case CompiledAdjustmentAlgorithm::LocalLaplacian:
      return CompiledGradeStageKind::LocalLaplacian;
    case CompiledAdjustmentAlgorithm::Neighborhood:
      return CompiledGradeStageKind::Neighborhood;
    case CompiledAdjustmentAlgorithm::Pointwise:
      return CompiledGradeStageKind::Pointwise;
  }
  return CompiledGradeStageKind::Pointwise;
}

void AppendGradeStage(CompiledGradeNode& grade, CompiledAdjustmentAlgorithm algorithm) {
  const auto kind  = StageKindFor(algorithm);
  const auto index = static_cast<std::uint32_t>(grade.adjustments.size() - 1);
  if (!grade.stages.empty()) {
    auto& last = grade.stages.back();
    if (last.kind == kind && kind != CompiledGradeStageKind::Neighborhood) {
      ++last.count;
      return;
    }
  }
  grade.stages.push_back(CompiledGradeStage{kind, index, 1});
}

auto HashGraphTopology(const PipelineDocument& document) -> std::uint64_t {
  std::uint64_t                  hash = MixU64(14695981039346656037ull, 1);

  std::vector<const INodeModel*> nodes;
  nodes.reserve(document.Graph().Nodes().size());
  for (const auto& node : document.Graph().Nodes()) {
    nodes.push_back(node.get());
  }
  std::sort(nodes.begin(), nodes.end(),
            [](const INodeModel* a, const INodeModel* b) { return a->Id() < b->Id(); });
  for (const auto* node : nodes) {
    hash              = MixText(hash, node->Id().Value());
    hash              = MixText(hash, node->Type().Text());
    const auto* grade = dynamic_cast<const ColorGradeNodeModel*>(node);
    if (grade != nullptr) {
      // Hidden Color Grades leave the plan, so visibility is plan structure.
      hash = MixU64(hash, grade->Enabled() ? 1 : 0);
      hash = MixU64(hash, grade->AdjustmentCount());
      std::vector<OperatorTypeId> grade_types;
      grade_types.reserve(grade->AdjustmentCount());
      for (std::size_t index = 0; index < grade->AdjustmentCount(); ++index) {
        grade_types.push_back(grade->AdjustmentAt(index).Type());
      }
      for (const auto index : ColorGradeCompileIndexOrder(grade_types)) {
        hash = MixText(hash, grade->AdjustmentIdAt(index).Value());
        hash = MixText(hash, grade->AdjustmentAt(index).Type().Text());
      }
      std::vector<const MaskModel*> masks;
      masks.reserve(grade->MaskCount());
      for (const auto& mask : grade->Masks()) {
        masks.push_back(&mask);
      }
      std::sort(masks.begin(), masks.end(),
                [](const MaskModel* a, const MaskModel* b) { return a->id < b->id; });
      hash = MixU64(hash, masks.size());
      for (const auto* mask : masks) {
        hash = MixText(hash, mask->id.Value());
        hash = MixText(hash, MaskSourceKindText(GetMaskSourceKind(mask->source)));
        // Range presence is plan structure; range values are parameters and enter the Mask
        // result key (result_content_key.cpp), so a range drag keeps the plan.
        hash = MixU64(hash, mask->color_range.has_value() ? 1 : 0);
        hash = MixU64(hash, mask->luminance_range.has_value() ? 1 : 0);
      }
      continue;
    }
    const auto* drt = dynamic_cast<const DrtNodeModel*>(node);
    if (drt == nullptr) {
      continue;
    }
    hash = MixU64(hash, drt->AdjustmentCount());
    for (std::size_t index = 0; index < drt->AdjustmentCount(); ++index) {
      hash = MixText(hash, drt->AdjustmentIdAt(index).Value());
      hash = MixText(hash, drt->AdjustmentAt(index).Type().Text());
    }
  }

  std::vector<GraphEdge> edges = document.Graph().Edges();
  std::sort(edges.begin(), edges.end(), [](const GraphEdge& a, const GraphEdge& b) {
    if (a.from_node != b.from_node) {
      return a.from_node < b.from_node;
    }
    if (a.from_port != b.from_port) {
      return a.from_port < b.from_port;
    }
    if (a.to_node != b.to_node) {
      return a.to_node < b.to_node;
    }
    return a.to_port < b.to_port;
  });
  for (const auto& edge : edges) {
    hash = MixText(hash, edge.from_node.Value());
    hash = MixText(hash, edge.from_port.Value());
    hash = MixText(hash, edge.to_node.Value());
    hash = MixText(hash, edge.to_port.Value());
  }
  return hash;
}

void RequireValidGraph(const PipelineDocument& document) {
  const auto errors = document.Graph().Validate();
  if (!errors.empty()) {
    throw std::runtime_error("GraphCompiler: graph is invalid: " + errors.front().message);
  }
  const auto backbone = document.Graph().ValidateImageBackbone();
  if (!backbone.empty()) {
    throw std::runtime_error("GraphCompiler: image backbone is invalid: " +
                             backbone.front().message);
  }
  if (document.Develop() == nullptr) {
    throw std::runtime_error("GraphCompiler: missing develop endpoint");
  }
  if (document.Drt() == nullptr) {
    throw std::runtime_error("GraphCompiler: missing DRT endpoint");
  }
  for (const auto& node : document.Graph().Nodes()) {
    const auto& type = node->Type();
    if (type == type_ids::DevelopNode() || type == type_ids::ColorGradeNode() ||
        type == type_ids::DrtNode()) {
      continue;
    }
    throw std::runtime_error("GraphCompiler: unsupported GPU DAG node");
  }
}

auto NextOrdinal(const ExecutionPlan& plan, GpuPassKind kind) -> std::uint32_t {
  std::uint32_t ordinal = 0;
  for (const auto& pass : plan.passes) {
    if (pass.kind == kind) {
      ++ordinal;
    }
  }
  return ordinal;
}

void PushPass(ExecutionPlan& plan, GpuPassKind kind, NodeId owner,
              std::vector<CompiledPassInput> inputs, std::vector<CompiledPassOutput> outputs,
              std::optional<AdjustmentInstanceId> adjustment = {},
              std::vector<AdjustmentInstanceId> parameters = {}, MaskId mask_id = {}) {
  const auto ordinal = NextOrdinal(plan, kind);
  plan.passes.push_back(MakeGpuPass(kind, std::move(owner), ordinal, std::move(inputs),
                                    std::move(outputs), std::move(adjustment),
                                    std::move(parameters), std::move(mask_id)));
}

auto SceneImageIncoming(const PipelineDocument& document, const NodeId& node_id) -> GraphValueId {
  for (const auto& edge : document.Graph().Edges()) {
    if (edge.to_node == node_id && edge.to_port == PortId{"image"}) {
      return GraphValueId{edge.from_node, edge.from_port};
    }
  }
  throw std::runtime_error("GraphCompiler: missing scene-image incoming edge for " +
                           std::string{node_id.Value()});
}

auto CompileGradeOwnedMaskStack(const ColorGradeNodeModel& grade, GraphValueId scene_input,
                                const DevelopCompileSource& source, ExecutionPlan& plan)
    -> std::optional<CompiledMaskStack> {
  if (grade.MaskCount() == 0) {
    return std::nullopt;
  }

  CompiledMaskStack stack;
  stack.owner_node_id = grade.Id();
  stack.union_output  = MaskUnionValue(grade.Id());
  stack.sources.reserve(grade.MaskCount());
  for (const auto& mask : grade.Masks()) {
    CompiledMaskSource compiled;
    compiled.owner_node_id    = grade.Id();
    compiled.mask_id          = mask.id;
    compiled.source_kind      = GetMaskSourceKind(mask.source);
    compiled.source_output    = MaskSourceValue(grade.Id(), mask.id);
    compiled.effective_output = compiled.source_output;
    compiled.range_input      = scene_input;
    stack.sources.push_back(std::move(compiled));
  }
  std::sort(stack.sources.begin(), stack.sources.end(),
            [](const CompiledMaskSource& lhs, const CompiledMaskSource& rhs) {
              return lhs.mask_id < rhs.mask_id;
            });

  std::vector<CompiledPassInput> union_inputs;
  union_inputs.reserve(stack.sources.size());
  for (const auto& compiled : stack.sources) {
    PushPass(plan, GpuPassKind::MaskEvaluate, grade.Id(),
             {{PortId{"image"}, plan.geometry_output, CompiledValueKind::SceneImage},
              {PortId{"range"}, compiled.range_input, CompiledValueKind::SceneImage}},
             {{compiled.source_output, CompiledValueKind::Mask}}, {}, {}, compiled.mask_id);
    union_inputs.push_back({PortId{std::string{compiled.mask_id.Value()}},
                            compiled.effective_output, CompiledValueKind::Mask});
#ifdef ALCEDO_ENABLE_BRUSH_MASK
    if (compiled.source_kind == MaskSourceKind::Brush) {
      throw std::runtime_error(
          "GraphCompiler: Brush mask rasterization is not available in this build");
    }
#endif
  }
  PushPass(plan, GpuPassKind::MaskUnion, grade.Id(), std::move(union_inputs),
           {{stack.union_output, CompiledValueKind::Mask}});
  return stack;
}

/// @p backbone_input is the document value on the incoming edge (the previous backbone node,
/// hidden or not); @p scene_input is the compiled value the grade reads (the last visible one).
auto CompileColorGrade(const PipelineDocument& document, const ColorGradeNodeModel& grade,
                       const GraphValueId& backbone_input, GraphValueId scene_input,
                       const DevelopCompileSource& source, ExecutionPlan& plan)
    -> CompiledGradeNode {
  const auto incoming = SceneImageIncoming(document, grade.Id());
  if (incoming != backbone_input) {
    throw std::runtime_error(
        "GraphCompiler: Color Grade scene input does not follow the image backbone");
  }

  CompiledGradeNode compiled;
  compiled.node_id      = grade.Id();
  compiled.scene_input  = scene_input;
  compiled.scene_output = GraphValueId{grade.Id(), PortId{"image"}};
  compiled.mask_stack   = CompileGradeOwnedMaskStack(grade, scene_input, source, plan);
  if (compiled.mask_stack.has_value()) {
    compiled.mask_output = compiled.mask_stack->union_output;
  }

  // Fixed stage order: Basic Tone pointwise stage, the Local Laplacian stage, then the
  // Color pointwise stage. Stored document order never selects execution order.
  std::vector<OperatorTypeId> document_types;
  document_types.reserve(grade.AdjustmentCount());
  for (std::size_t index = 0; index < grade.AdjustmentCount(); ++index) {
    document_types.push_back(grade.AdjustmentAt(index).Type());
  }
  const auto                        compile_order = ColorGradeCompileIndexOrder(document_types);

  std::vector<AdjustmentInstanceId> parameters;
  parameters.reserve(grade.AdjustmentCount());
  compiled.adjustments.reserve(grade.AdjustmentCount());
  for (const auto index : compile_order) {
    const auto& type = grade.AdjustmentAt(index).Type();
    RequireAdjustmentOwner(type, AdjustmentParameterOwner::ColorGrade, "GraphCompiler Color Grade");
    const auto algorithm = CompileAdjustmentAlgorithm(type);
    const auto instance  = grade.AdjustmentIdAt(index);
    compiled.adjustments.push_back({instance, type, algorithm});
    AppendGradeStage(compiled, algorithm);
    parameters.push_back(instance);
  }

  std::vector<CompiledPassInput> inputs{
      {PortId{"image"}, compiled.scene_input, CompiledValueKind::SceneImage}};
  if (compiled.mask_stack.has_value()) {
    inputs.push_back({PortId{"mask"}, compiled.mask_output, CompiledValueKind::Mask});
  }
  PushPass(plan, GpuPassKind::PrimaryColorGrade, grade.Id(), std::move(inputs),
           {{compiled.scene_output, CompiledValueKind::SceneImage}}, {}, std::move(parameters));
  return compiled;
}

auto CompileDrt(const DrtNodeModel& drt, GraphValueId scene_input, ExecutionPlan& plan)
    -> CompiledDrtNode {
  CompiledDrtNode compiled;
  compiled.node_id        = drt.Id();
  compiled.scene_input    = scene_input;
  compiled.scene_linear   = GraphValueId{drt.Id(), PortId{"runtime.scene_linear"}};
  compiled.scene_output   = GraphValueId{drt.Id(), PortId{"runtime.display_base"}};
  compiled.display_output = GraphValueId{drt.Id(), PortId{"display"}};

  std::vector<OperatorTypeId>       drt_types;
  std::vector<AdjustmentInstanceId> parameters;
  drt_types.reserve(drt.AdjustmentCount());
  parameters.reserve(drt.AdjustmentCount());
  compiled.post_adjustments.reserve(drt.AdjustmentCount());
  compiled.steps.push_back(CompiledDrtStep{CompiledDrtStepKind::DisplayTransform,
                                           {},
                                           OperatorTypeId{},
                                           compiled.scene_linear,
                                           compiled.scene_output});
  GraphValueId step_input = compiled.scene_output;
  for (std::size_t index = 0; index < drt.AdjustmentCount(); ++index) {
    const auto& type = drt.AdjustmentAt(index).Type();
    drt_types.push_back(type);
    const auto algorithm = CompileAdjustmentAlgorithm(type);
    if (algorithm != CompiledAdjustmentAlgorithm::Neighborhood) {
      throw std::runtime_error(
          "GraphCompiler: DRT/Post adjustment is not a neighborhood operation");
    }
    const auto instance = drt.AdjustmentIdAt(index);
    compiled.post_adjustments.push_back({instance, type, algorithm});
    parameters.push_back(instance);
    const GraphValueId step_output{drt.Id(), PortId{"runtime.post." + std::to_string(index)}};
    compiled.steps.push_back(CompiledDrtStep{CompiledDrtStepKind::Neighborhood, instance, type,
                                             step_input, step_output});
    step_input = step_output;
  }
  RequireCompleteDrtPostTypes(drt_types, "GraphCompiler DRT");
  if (compiled.steps.size() >= 2) {
    compiled.steps.back().output = compiled.display_output;
  }

  // Always compiled: strength 0 still decodes ACEScc to linear, so a strength edit never
  // recompiles and the DRT never repeats the transfer-function decode.
  PushPass(plan, GpuPassKind::DiffusionFilter, drt.Id(),
           {{PortId{"image"}, compiled.scene_input, CompiledValueKind::SceneImage}},
           {{compiled.scene_linear, CompiledValueKind::SceneImage}});
  PushPass(plan, GpuPassKind::Drt, drt.Id(),
           {{PortId{"image"}, compiled.scene_linear, CompiledValueKind::SceneImage}},
           {{compiled.scene_output, CompiledValueKind::DisplayImage},
            {compiled.display_output, CompiledValueKind::DisplayImage}},
           {}, std::move(parameters));
  return compiled;
}

void CompileDevelopPasses(ExecutionPlan& plan, const NodeId& develop_id,
                          const DevelopCompileSource& source) {
  const CompiledPassInput  sensor_in{PortId{"sensor_linear"}, plan.sensor_linear_output,
                                    CompiledValueKind::SceneImage};
  const CompiledPassOutput sensor_out{plan.sensor_linear_output, CompiledValueKind::SceneImage};
  if (source.kind == DevelopInputKind::DirectRgb || source.kind == DevelopInputKind::Raster) {
    // Raster input: UploadRgb runs LinearizeRaster, so lens and geometry see linear light.
    PushPass(plan, GpuPassKind::UploadRgb, develop_id, {}, {sensor_out});
  } else if (source.kind == DevelopInputKind::DenoisedRgb) {
    // AI Denoise output: the model replaced Linearize and Demosaic. UploadRgb applies the white
    // balance and the clamp of the CFA path, then the highlight recovery runs as for a CFA.
    PushPass(plan, GpuPassKind::UploadRgb, develop_id, {}, {sensor_out});
    PushPass(plan, GpuPassKind::HighlightRecover, develop_id, {sensor_in}, {sensor_out});
    PushPass(plan, GpuPassKind::InverseCamMulPack, develop_id, {sensor_in}, {sensor_out});
  } else {
    PushPass(plan, GpuPassKind::UploadRaw, develop_id, {}, {sensor_out});
    PushPass(plan, GpuPassKind::Linearize, develop_id, {sensor_in}, {sensor_out});
    PushPass(plan, GpuPassKind::CfaClamp, develop_id, {sensor_in}, {sensor_out});
    PushPass(plan, GpuPassKind::Demosaic, develop_id, {sensor_in}, {sensor_out});
    PushPass(plan, GpuPassKind::HighlightRecover, develop_id, {sensor_in}, {sensor_out});
    PushPass(plan, GpuPassKind::InverseCamMulPack, develop_id, {sensor_in}, {sensor_out});
  }
  PushPass(plan, GpuPassKind::Lens, develop_id, {sensor_in}, {sensor_out});
  PushPass(plan, GpuPassKind::GeometryResample, NodeId{"geometry"}, {sensor_in},
           {{plan.geometry_output, CompiledValueKind::SceneImage}});
  // Raster input never uses the camera color transform; DisplayToAp1 writes develop_output.
  PushPass(plan,
           source.kind == DevelopInputKind::Raster ? GpuPassKind::DisplayToAp1
                                                   : GpuPassKind::CameraToAp1,
           develop_id,
           {{PortId{"scene_source"}, plan.geometry_output, CompiledValueKind::SceneImage}},
           {{plan.develop_output, CompiledValueKind::SceneImage}});
}

auto ResolveDevelopSourceLayout(const PipelineDocument& document, DevelopCompileSource source)
    -> DevelopCompileSource {
  const auto* develop = document.Develop();
  if (develop == nullptr || source.neural_output_extent.Empty()) {
    return source;
  }
  if (ResolveDevelopDemosaicMethod(develop->Params().Params(), source) !=
      RawDemosaicMethod::NeuralEngine) {
    return source;
  }
  source.develop_output_extent = source.neural_output_extent;
  if (!source.neural_full_reference_extent.Empty()) {
    source.full_reference_extent = source.neural_full_reference_extent;
  }
  return source;
}

}  // namespace

auto GraphCompiler::MakeStaticPlanKey(const PipelineDocument&     document,
                                      const DevelopCompileSource& source,
                                      std::uint32_t backend_capability_version) -> StaticPlanKey {
  StaticPlanKey key;
  key.topology_hash              = HashGraphTopology(document);
  key.source_layout              = ResolveDevelopSourceLayout(document, source);
  key.backend_capability_version = backend_capability_version;
  key.compile_algorithm_version  = kGradeCompileAlgorithmVersion;
  return key;
}

auto GraphCompiler::CompileStatic(const PipelineDocument&     document,
                                  const DevelopCompileSource& source,
                                  std::uint32_t backend_capability_version) -> ExecutionPlan {
  RequireValidGraph(document);
  if (source.host_extent.Empty() || source.develop_output_extent.Empty() ||
      source.full_reference_extent.Empty()) {
    throw std::runtime_error("GraphCompiler: source extents must be positive");
  }

  ExecutionPlan plan;
  plan.static_key           = MakeStaticPlanKey(document, source, backend_capability_version);
  plan.source               = plan.static_key.source_layout;
  const auto* develop       = document.Develop();
  plan.sensor_linear_output = GraphValueId{develop->Id(), PortId{"sensor_linear"}};
  plan.geometry_output      = GraphValueId{NodeId{"geometry"}, PortId{"scene_source"}};
  plan.develop_output       = GraphValueId{develop->Id(), PortId{"image"}};
  plan.peak_transient_bytes = EstimatePeakTransientBytes(plan.source);

  CompileDevelopPasses(plan, develop->Id(), plan.source);

  GraphValueId scene          = plan.develop_output;
  GraphValueId backbone_value = plan.develop_output;
  for (const auto& id : document.Graph().ImageBackboneNodeIds()) {
    const auto* node = document.Graph().FindNode(id);
    if (node == nullptr) {
      throw std::runtime_error("GraphCompiler: backbone node is missing");
    }
    const auto* grade = dynamic_cast<const ColorGradeNodeModel*>(node);
    if (grade == nullptr) {
      continue;
    }
    const auto document_input = backbone_value;
    backbone_value            = GraphValueId{grade->Id(), PortId{"image"}};
    // A hidden Color Grade compiles to nothing: no grade pass, no Mask stack, no Mask
    // evaluation. The last visible scene value flows on to the next node.
    if (!grade->Enabled()) {
      continue;
    }
    auto compiled = CompileColorGrade(document, *grade, document_input, scene, plan.source, plan);
    scene         = compiled.scene_output;
    plan.grade_nodes.push_back(std::move(compiled));
  }

  const auto* drt     = document.Drt();
  plan.drt            = CompileDrt(*drt, scene, plan);
  plan.display_output = plan.drt.display_output;
  if (plan.drt.scene_input != plan.SceneInputForDrt()) {
    throw std::runtime_error("GraphCompiler: DRT scene input is not the last backbone scene value");
  }

  ValidateExecutionPlan(plan);
  return plan;
}

void GraphCompiler::BindFrameGeometry(ExecutionPlan& plan, const PipelineDocument& document,
                                      const RenderRequest& request) {
  const auto geom_source =
      MakeSourceGeometry(plan.source.develop_output_extent, plan.source.full_reference_extent,
                         plan.source.sensor_active_area, plan.source.downsample_passes);
  if (request.final_frame_geometry &&
      (request.document_geometry == DocumentGeometryUse::ReferenceSource ||
       request.final_frame_geometry->output_frame != GeometryOutputFrame::CropFrame)) {
    throw std::invalid_argument(
        "GraphCompiler: explicit final-frame geometry requires crop input and an editing or "
        "product render");
  }
  const auto params = request.final_frame_geometry
                          ? *request.final_frame_geometry
                          : ImageParamsForRequest(document, request.document_geometry);
  plan.output_geometry =
      request.document_geometry == DocumentGeometryUse::GeometryEditingSource
          ? ResolveGeometryEditingView(geom_source, params, request.view, request.resolution,
                                       request.footprint)
          : ResolveRenderGeometry(geom_source, params, request.view, request.resolution,
                                  request.footprint);
  const auto reach  = request.view.visible_rect_in_edit_space.IsFullFrame()
                          ? NeighborhoodReach{}
                          : NeighborhoodReachOf(plan, document, plan.output_geometry);
  auto       padded = PadRenderGeometry(plan.output_geometry, RoundNeighborhoodMargin(reach.margin),
                                        request.footprint, reach.alignment);
  plan.geometry      = std::move(padded.geometry);
  plan.output_region = padded.output_region;
  plan.encode_geometry_resample = !IsIdentityResample(plan.geometry);
}

auto GraphCompiler::Compile(const PipelineDocument& document, const DevelopCompileSource& source,
                            const RenderRequest& request) -> ExecutionPlan {
  auto plan = CompileStatic(document, source);
  BindFrameGeometry(plan, document, request);
  return plan;
}

auto GraphCompiler::NeedsRecompile(const ExecutionPlan& previous, const PipelineDocument& document,
                                   const DevelopCompileSource& source) -> bool {
  return previous.static_key !=
         MakeStaticPlanKey(document, source, previous.static_key.backend_capability_version);
}

}  // namespace alcedo
