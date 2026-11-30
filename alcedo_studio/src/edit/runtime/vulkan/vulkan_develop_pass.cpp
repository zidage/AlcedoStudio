//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#ifdef HAVE_VULKAN

#include "edit/runtime/vulkan/vulkan_develop_pass.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

#include "decoders/processor/nn/demosaicnet_preprocess_common.hpp"
#include "decoders/processor/nn/demosaicnet_specs.hpp"
#include "decoders/processor/nn/vulkan_demosaicnet.hpp"
#include "decoders/processor/operators/gpu/vulkan_lmmse_demosaic.hpp"
#include "decoders/processor/operators/gpu/vulkan_raw_encode.hpp"
#include "decoders/processor/raw_demosaic_method.hpp"
#include "edit/geometry/types.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/develop_raster_input.hpp"
#include "edit/graph/graph_ids.hpp"
#include "edit/runtime/develop_ai_denoise.hpp"
#include "edit/runtime/develop_demosaic.hpp"
#include "edit/runtime/lens/lens_calibration_resolver.hpp"
#include "edit/runtime/lens/vulkan/vulkan_lens_calib.hpp"
#include "edit/runtime/raster_develop_params.hpp"
#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/vulkan/vulkan_buffer_view.hpp"
#include "edit/runtime/vulkan/vulkan_display_to_ap1_pass.hpp"
#include "edit/runtime/vulkan/vulkan_dng_warp.hpp"
#include "utils/diagnostics/preview_performance.hpp"

namespace alcedo {
namespace {

constexpr const char* kOperation = "ExecuteVulkanDevelop";

/// SetVulkanDevelopNeuralModelDirForTesting.
std::filesystem::path g_neural_model_dir_for_test;

/// The parameter records of one Develop share one buffer; each record starts at a multiple of this.
constexpr std::size_t kParameterRecordAlignment = 256;

auto                  Fail(const std::string& message) -> std::runtime_error {
  return std::runtime_error(std::string(kOperation) + ": " + message);
}

auto AlignUp(std::size_t value, std::size_t alignment) -> std::size_t {
  return (value + alignment - 1) / alignment * alignment;
}

auto AcquireRgba(VulkanRenderWorkspace& workspace, const GraphValueId& id, std::uint32_t width,
                 std::uint32_t height) -> ResourceLease<VulkanBackend>& {
  return workspace.AcquireImageForWrite(id, {width, height, TextureFormat::Rgba32f});
}

/// The scratch size from which a stage completes the recorded work before the next stage.
constexpr std::size_t kStageScratchBytes = std::size_t{256} << 20;

/// Completes the work recorded so far when a stage gave back @p scratch_bytes of at least
/// @ref kStageScratchBytes. The backend destroys a buffer that was given back only when every
/// batch that can use it is complete, so without this the scratch of a stage stays allocated
/// while the next stage allocates its own (#1271: a 45 MP Develop then holds about twice the
/// memory that any one stage needs). A small Develop stays one recording.
void CompleteStage(VulkanRenderDevice& device, std::size_t scratch_bytes) {
  if (scratch_bytes >= kStageScratchBytes) {
    device.Workspace().Device().SynchronizeRecordedWork(device.CommandContext());
  }
}

/// The output image of the input stage, acquired at its first use. The image is as large as four
/// planes of the photo and only the last step of the stage writes it, so a stage acquires it
/// after its largest scratch is gone (#1271: the RCD planes of a 100 MP photo and the output
/// together do not fit an 8 GB GPU).
class StageOutput {
 public:
  StageOutput(VulkanRenderWorkspace& workspace, GraphValueId id, std::uint32_t width,
              std::uint32_t height)
      : workspace_(workspace), id_(std::move(id)), width_(width), height_(height) {}

  auto Texture() -> VulkanBackend::Texture2D& {
    if (lease_ == nullptr) {
      lease_ = &AcquireRgba(workspace_, id_, width_, height_);
    }
    return lease_->Texture();
  }

 private:
  VulkanRenderWorkspace&         workspace_;
  GraphValueId                   id_;
  std::uint32_t                  width_  = 0;
  std::uint32_t                  height_ = 0;
  ResourceLease<VulkanBackend>*  lease_  = nullptr;
};

auto CropOrFull(const PreparedRawInput& input, std::uint32_t width, std::uint32_t height) -> RectI {
  if (input.demosaic_output_crop.width > 0 && input.demosaic_output_crop.height > 0) {
    return input.demosaic_output_crop;
  }
  return RectI{0, 0, static_cast<std::int32_t>(width), static_cast<std::int32_t>(height)};
}

auto PlaneBytes(std::uint32_t width, std::uint32_t height) -> std::size_t {
  return static_cast<std::size_t>(width) * height * sizeof(float);
}

/// The buffers of a highlight reconstruction of a @p width x @p height region.
struct HighlightBuffers {
  VulkanBackend::Buffer mask;
  VulkanBackend::Buffer dilated;
  VulkanBackend::Buffer statistics;

  [[nodiscard]] auto    Scratch() -> vulkan::raw::HighlightScratch {
    return {.mask = {&mask, 0}, .dilated = {&dilated, 0}, .statistics = {&statistics, 0}};
  }
};

auto CreateHighlightBuffers(VulkanBackend& backend, std::uint32_t width, std::uint32_t height)
    -> HighlightBuffers {
  const std::size_t mask_bytes = vulkan::raw::HighlightMaskBytes(width, height);
  return HighlightBuffers{
      .mask       = backend.CreateBuffer(mask_bytes),
      .dilated    = backend.CreateBuffer(mask_bytes),
      .statistics = backend.CreateBuffer(vulkan::raw::kHighlightStatisticsBytes),
  };
}

/// The Neural Engine demosaic of a CFA input: the aligned lattice and the model variant.
struct NeuralRequest {
  NeuralAlignedGeometry    geometry;
  VulkanDemosaicNetVariant variant = VulkanDemosaicNetVariant::Bayer;
};

/// The checks of the Neural Engine method (the OpenCL `EncodeNeural` checks, before a command).
auto RequireNeuralRequest(const PreparedRawInput& input) -> NeuralRequest {
  const bool xtrans = input.cfa_pattern.kind == RawCfaKind::XTrans6x6;
  const int  min_spatial =
      xtrans ? DemosaicNetXTransSpec::kMinSpatial : DemosaicNetBayerSpec::kMinSpatial;
  std::string error;
  const auto  geometry =
      ComputeNeuralAlignedGeometry(input.cfa_pattern, static_cast<int>(input.host_extent.width),
                                   static_cast<int>(input.host_extent.height), min_spatial, &error);
  if (!geometry.has_value()) {
    throw Fail("Neural Engine preprocess failed: " + error);
  }
  const RectI crop = input.neural_output_crop;
  if (crop.width <= 0 || crop.height <= 0 || crop.x < 0 || crop.y < 0 ||
      crop.x + crop.width > geometry->aligned_width ||
      crop.y + crop.height > geometry->aligned_height) {
    throw Fail("Neural Engine output crop is outside the aligned CFA");
  }
  return {.geometry = *geometry,
          .variant  = xtrans ? VulkanDemosaicNetVariant::XTrans : VulkanDemosaicNetVariant::Bayer};
}

/// The checks of the request that come before a command or an allocation. Returns the Neural
/// Engine request of a CFA input with that method.
auto RequireSupportedInput(VulkanRenderDevice& device, const ExecutionPlan& plan,
                           const PreparedRawInput& input, const PipelineDocument& document)
    -> std::optional<NeuralRequest> {
  if (!device.Workspace().IsRendering()) {
    throw Fail("BeginRender has not been called");
  }
  const auto* develop = document.Develop();
  if (develop == nullptr) {
    throw Fail("missing develop node");
  }
  const auto width  = input.host_extent.width;
  const auto height = input.host_extent.height;
  if (input.input_kind == RawInputKind::RasterRgb) {
    const auto raster = RequireRasterInput(document, kOperation);
    RequireRasterPixelsMatchDescription(input, raster.source_color_, kOperation);
    if (input.pixels.format == HostPixelFormat::U16Cfa ||
        input.pixels.stride_bytes != width * HostPixelFormatBytesPerPixel(input.pixels.format)) {
      throw Fail("expected tightly packed raster input");
    }
    return std::nullopt;
  }
  if (input.input_kind == RawInputKind::DebayeredRgb ||
      input.input_kind == RawInputKind::DenoisedRgb ||
      plan.source.kind == DevelopInputKind::DirectRgb) {
    if (input.pixels.format != HostPixelFormat::F32Rgba ||
        input.pixels.stride_bytes != width * 4 * sizeof(float)) {
      throw Fail("expected tightly packed RGB input");
    }
    return std::nullopt;
  }
  if (width == 0 || height == 0) {
    throw Fail("empty CFA");
  }
  if (input.pixels.stride_bytes != width * sizeof(std::uint16_t)) {
    throw Fail("CFA plane must be tightly packed");
  }
  const auto method = ResolveDevelopDemosaicMethod(develop->Params().Params(),
                                                   input.cfa_pattern.kind, input.downsample_passes);
  if (method != RawDemosaicMethod::NeuralEngine) {
    return std::nullopt;
  }
  return RequireNeuralRequest(input);
}

/// `DebayeredRgb`, `DenoisedRgb` (the AI Denoise input), and `DirectRgb`: the upload is linearized
/// in place, then optionally reconstructed, then cropped and oriented into @p decoded.
void EncodeRgbInput(VulkanRenderDevice& device, const PreparedRawInput& input, bool hlr,
                    StageOutput& output) {
  auto&      backend = device.Workspace().Device();
  auto&      context = device.CommandContext();
  const auto width   = input.host_extent.width;
  const auto height  = input.host_extent.height;
  auto       source  = backend.CreateBuffer(input.pixels.ByteCount());
  {
    diag::PreviewSubStageInterval upload(diag::PreviewSubStageKind::Upload);
    backend.UploadBufferRange(source, 0, input.pixels.Span(), context);
  }
  {
    diag::PreviewSubStageInterval linearize(diag::PreviewSubStageKind::Linearize);
    vulkan::raw::EncodeLinearizeRgb(backend, context, {&source, 0}, width, height,
                                    DevelopRgbLinearization(input, hlr));
  }
  const RectI crop = CropOrFull(input, width, height);
  if (hlr && input.rgb_linearization.has_value()) {
    auto reconstructed = backend.CreateBuffer(input.pixels.ByteCount());
    auto highlight     = CreateHighlightBuffers(backend, width, height);
    vulkan::raw::EncodeHighlightReconstruct(backend, context, {&source, 0}, {&reconstructed, 0},
                                            highlight.Scratch(), input.linearization.cam_mul, width,
                                            height);
    source.Reset();
    CompleteStage(device, input.pixels.ByteCount());
    auto& decoded = output.Texture();
    vulkan::raw::EncodeCopyRgbaCropInverseOrient(backend, context, {&reconstructed, 0}, decoded,
                                                 crop, width, height, input.linearization.cam_mul,
                                                 input.sensor.orientation_flip);
    return;
  }
  const std::array<float, 4> identity{1.0F, 1.0F, 1.0F, 1.0F};
  auto&                      decoded = output.Texture();
  vulkan::raw::EncodeCopyRgbaCropInverseOrient(
      backend, context, {&source, 0}, decoded, crop, width, height,
      input.rgb_linearization.has_value() ? std::span<const float, 4>(input.linearization.cam_mul)
                                          : std::span<const float, 4>(identity),
      input.sensor.orientation_flip);
}

/// `RasterRgb` (phase VK7): the upload at native depth, `LinearizeRaster` to RGBA32F, then the
/// crop and the orientation into @p decoded.
void EncodeRasterInput(VulkanRenderDevice& device, const PreparedRawInput& input,
                       const PipelineDocument& document, StageOutput& output) {
  auto&      backend = device.Workspace().Device();
  auto&      context = device.CommandContext();
  const auto width   = input.host_extent.width;
  const auto height  = input.host_extent.height;
  const auto params  = PackRasterLinearize(
      ResolveEffectiveRasterDescription(RequireRasterInput(document, kOperation)),
      input.pixels.format);
  const auto param_bytes = std::as_bytes(std::span<const float>(params));
  auto       source      = backend.CreateBuffer(input.pixels.ByteCount());
  auto       parameters  = backend.CreateBuffer(param_bytes.size());
  auto linear = backend.CreateBuffer(static_cast<std::size_t>(width) * height * 4 * sizeof(float));
  {
    diag::PreviewSubStageInterval upload(diag::PreviewSubStageKind::Upload);
    backend.UploadBufferRange(source, 0, input.pixels.Span(), context);
    backend.UploadBufferRange(parameters, 0, param_bytes, context);
  }
  {
    diag::PreviewSubStageInterval linearize(diag::PreviewSubStageKind::Linearize);
    EncodeVulkanLinearizeRaster(backend, context, {&source, 0}, input.pixels.format, width, height,
                                {&parameters, 0}, params.size(), {&linear, 0});
  }
  const std::array<float, 4> identity{1.0F, 1.0F, 1.0F, 1.0F};
  vulkan::raw::EncodeCopyRgbaCropInverseOrient(backend, context, {&linear, 0}, output.Texture(),
                                               CropOrFull(input, width, height), width, height,
                                               identity, input.sensor.orientation_flip);
}

/// The Neural Engine demosaic of the linear CFA plane @p linear (phase VK16, the OpenCL
/// `EncodeNeural`). With highlight reconstruction: the DemosaicNet tiles into the aligned RGBA
/// canvas, the reconstruction of the whole canvas, then the neural output crop and the orientation
/// into @p decoded. Without it the tiles write the crop into @p decoded at once (the same values
/// without the canvas and its copy). @p linear is given back after the tiles.
void EncodeNeural(VulkanRenderDevice& device, const PreparedRawInput& input, bool hlr,
                  const NeuralRequest& request, const VulkanDemosaicNet& module,
                  VulkanBackend::Buffer& linear, StageOutput& output) {
  auto&                  backend   = device.Workspace().Device();
  auto&                  context   = device.CommandContext();
  const auto             aligned_w = static_cast<std::uint32_t>(request.geometry.aligned_width);
  const auto             aligned_h = static_cast<std::uint32_t>(request.geometry.aligned_height);

  VulkanDemosaicNetFrame frame;
  frame.mono                   = linear.DeviceAddress();
  frame.mono_bytes             = linear.Bytes();
  frame.src_width              = static_cast<int>(input.host_extent.width);
  frame.src_height             = static_cast<int>(input.host_extent.height);
  frame.crop_x                 = request.geometry.shift_sx;
  frame.crop_y                 = request.geometry.shift_sy;
  frame.aligned_width          = request.geometry.aligned_width;
  frame.aligned_height         = request.geometry.aligned_height;
  const RawCfaPattern training = DemosaicNetTrainingPattern(input.cfa_pattern.kind);
  frame.period                 = CfaPeriod(training.kind);
  for (int y = 0; y < frame.period; ++y) {
    for (int x = 0; x < frame.period; ++x) {
      frame.colors[static_cast<std::size_t>(y * frame.period + x)] = RgbColorAt(training, y, x);
    }
  }
  const RectI crop = input.neural_output_crop;
  if (!hlr) {
    auto& decoded = output.Texture();
    frame.output  = &decoded;
    vulkan::raw::MakeCropInverseOrientParams(decoded, crop, aligned_w, aligned_h,
                                             input.linearization.cam_mul,
                                             input.sensor.orientation_flip, frame.output_params);
    (void)RecordVulkanDemosaicNetTiles(backend, context, module,
                                       VulkanDemosaicNetWorkspace::Of(backend), frame);
    linear.Reset();
    return;
  }
  auto canvas        = backend.CreateBuffer(PlaneBytes(aligned_w, aligned_h) * 4);
  frame.canvas       = canvas.DeviceAddress();
  frame.canvas_bytes = canvas.Bytes();
  (void)RecordVulkanDemosaicNetTiles(backend, context, module,
                                     VulkanDemosaicNetWorkspace::Of(backend), frame);
  linear.Reset();
  {
    auto reconstructed = backend.CreateBuffer(canvas.Bytes());
    auto highlight     = CreateHighlightBuffers(backend, aligned_w, aligned_h);
    vulkan::raw::EncodeHighlightReconstruct(backend, context, {&canvas, 0}, {&reconstructed, 0},
                                            highlight.Scratch(), input.linearization.cam_mul,
                                            aligned_w, aligned_h);
    vulkan::raw::EncodeCopyRgbaCropInverseOrient(
        backend, context, {&reconstructed, 0}, output.Texture(), crop, aligned_w, aligned_h,
        input.linearization.cam_mul, input.sensor.orientation_flip);
  }
}

/// The LMMSE demosaic of a Bayer CFA (vulkan_lmmse_demosaic.hpp). The uploaded samples become the
/// CFA code in place, and the difference words are a quarter of a plane, so the demosaic holds
/// three quarters of a plane next to the output image. Without highlight reconstruction the last
/// kernel writes the output image and no plane of the photo size exists.
void EncodeBayerLmmse(VulkanRenderDevice& device, const PreparedRawInput& input, bool hlr,
                      StageOutput& output) {
  auto&       backend      = device.Workspace().Device();
  auto&       context      = device.CommandContext();
  const auto  width        = input.host_extent.width;
  const auto  height       = input.host_extent.height;
  const auto& pattern      = input.cfa_pattern.bayer_pattern;
  // Without highlight reconstruction each sample is clamped to 1 (the rule of the CFA clamp).
  const float sample_limit = vulkan::raw::LmmseSampleLimit(input.linearization, !hlr);
  const auto  code_bytes   = vulkan::raw::LmmseCfaCodeBytes(width, height);

  auto        cfa          = backend.CreateBuffer(code_bytes);
  auto        parameters   = backend.CreateBuffer(vulkan::raw::kToLinearRefParameterBytes);
  {
    diag::PreviewSubStageInterval upload(diag::PreviewSubStageKind::Upload);
    backend.UploadBufferRange(cfa, 0, input.pixels.Span(), context);
  }
  {
    diag::PreviewSubStageInterval linearize(diag::PreviewSubStageKind::Linearize);
    vulkan::raw::EncodeLmmseCfaCode(backend, context, {&cfa, 0}, {&parameters, 0}, width, height,
                                    input.linearization, input.cfa_pattern, sample_limit);
  }

  diag::PreviewPerformance::NoteDevelopLayout(diag::PreviewDevelopLayout::FullFrame);
  diag::PreviewSubStageInterval demosaic(diag::PreviewSubStageKind::Demosaic);
  auto difference = backend.CreateBuffer(vulkan::raw::LmmseDifferenceBytes(width, height));
  vulkan::raw::EncodeLmmseDifference(backend, context, {&cfa, 0}, {&difference, 0}, pattern, width,
                                     height);
  const RectI crop = CropOrFull(input, width, height);
  if (!hlr) {
    vulkan::raw::EncodeLmmsePackCropInverseOrient(
        backend, context, {&cfa, 0}, {&difference, 0}, output.Texture(), crop, pattern, width,
        height, sample_limit, input.linearization.cam_mul, input.sensor.orientation_flip);
    return;
  }
  // The highlight reconstruction reads R, G, B planes.
  const auto plane_bytes = PlaneBytes(width, height);
  auto       r           = backend.CreateBuffer(plane_bytes);
  auto       g           = backend.CreateBuffer(plane_bytes);
  auto       b           = backend.CreateBuffer(plane_bytes);
  vulkan::raw::EncodeLmmsePlanes(backend, context, {&cfa, 0}, {&difference, 0}, {&r, 0}, {&g, 0},
                                 {&b, 0}, pattern, width, height, sample_limit);
  cfa.Reset();
  difference.Reset();
  CompleteStage(device, code_bytes + vulkan::raw::LmmseDifferenceBytes(width, height));
  auto& decoded   = output.Texture();
  auto  highlight = CreateHighlightBuffers(backend, static_cast<std::uint32_t>(crop.width),
                                           static_cast<std::uint32_t>(crop.height));
  vulkan::raw::EncodeHighlightReconstructPlanarAndPack(
      backend, context, {&r, 0}, {&g, 0}, {&b, 0}, decoded, highlight.Scratch(),
      input.linearization.cam_mul, crop, width, height, input.sensor.orientation_flip);
}

/// CFA input: the method @p method of a Bayer CFA (RCD for Legacy, or LMMSE), the X-Trans
/// interpolation of VK4, or the Neural Engine demosaic when @p neural_module is set.
void EncodeCfaInput(VulkanRenderDevice& device, const PreparedRawInput& input, bool hlr,
                    StageOutput& output, RawDemosaicMethod method,
                    const std::optional<NeuralRequest>& neural,
                    const VulkanDemosaicNet*            neural_module) {
  if (method == RawDemosaicMethod::Lmmse) {
    EncodeBayerLmmse(device, input, hlr, output);
    return;
  }
  auto&      backend     = device.Workspace().Device();
  auto&      context     = device.CommandContext();
  const auto width       = input.host_extent.width;
  const auto height      = input.host_extent.height;
  const auto plane_bytes = PlaneBytes(width, height);
  const auto xtrans_parameter_offset =
      AlignUp(vulkan::raw::kToLinearRefParameterBytes, kParameterRecordAlignment);

  auto cfa    = backend.CreateBuffer(input.pixels.ByteCount());
  auto linear = backend.CreateBuffer(plane_bytes);
  auto parameters =
      backend.CreateBuffer(xtrans_parameter_offset +
                           AlignUp(vulkan::raw::kXTransParameterBytes, kParameterRecordAlignment));
  {
    diag::PreviewSubStageInterval upload(diag::PreviewSubStageKind::Upload);
    backend.UploadBufferRange(cfa, 0, input.pixels.Span(), context);
  }
  {
    diag::PreviewSubStageInterval linearize(diag::PreviewSubStageKind::Linearize);
    vulkan::raw::EncodeToLinearRef(backend, context, {&cfa, 0}, {&linear, 0}, {&parameters, 0},
                                   width, height, input.linearization, input.cfa_pattern);
  }
  if (!hlr) {
    diag::PreviewSubStageInterval clamp(diag::PreviewSubStageKind::CfaClamp);
    vulkan::raw::EncodeCfaClamp01(backend, context, {&linear, 0}, width, height);
  }
  cfa.Reset();

  if (neural.has_value() && neural_module != nullptr) {
    diag::PreviewPerformance::NoteDevelopLayout(diag::PreviewDevelopLayout::Tiled);
    diag::PreviewSubStageInterval demosaic(diag::PreviewSubStageKind::Demosaic);
    EncodeNeural(device, input, hlr, *neural, *neural_module, linear, output);
    return;
  }

  diag::PreviewPerformance::NoteDevelopLayout(diag::PreviewDevelopLayout::FullFrame);
  diag::PreviewSubStageInterval demosaic(diag::PreviewSubStageKind::Demosaic);
  const RectI                   crop = CropOrFull(input, width, height);
  if (input.cfa_pattern.kind == RawCfaKind::XTrans6x6) {
    auto green = backend.CreateBuffer(plane_bytes);
    auto rgba  = backend.CreateBuffer(plane_bytes * 4);
    vulkan::raw::EncodeXTrans(backend, context, {&linear, 0}, {&green, 0}, {&rgba, 0},
                              {&parameters, static_cast<std::uint32_t>(xtrans_parameter_offset)},
                              input.cfa_pattern.xtrans_pattern, width, height,
                              input.downsample_passes == 0 ? 3 : 1);
    linear.Reset();
    green.Reset();
    CompleteStage(device, plane_bytes * 2);
    auto& decoded = output.Texture();
    if (hlr) {
      auto reconstructed = backend.CreateBuffer(plane_bytes * 4);
      auto highlight     = CreateHighlightBuffers(backend, width, height);
      vulkan::raw::EncodeHighlightReconstruct(backend, context, {&rgba, 0}, {&reconstructed, 0},
                                              highlight.Scratch(), input.linearization.cam_mul,
                                              width, height);
      vulkan::raw::EncodeCopyRgbaCropInverseOrient(backend, context, {&reconstructed, 0}, decoded,
                                                   crop, width, height, input.linearization.cam_mul,
                                                   input.sensor.orientation_flip);
      return;
    }
    vulkan::raw::EncodeCopyRgbaCropInverseOrient(backend, context, {&rgba, 0}, decoded, crop, width,
                                                 height, input.linearization.cam_mul,
                                                 input.sensor.orientation_flip);
    return;
  }

  auto r  = backend.CreateBuffer(plane_bytes);
  auto g  = backend.CreateBuffer(plane_bytes);
  auto b  = backend.CreateBuffer(plane_bytes);
  auto vh = backend.CreateBuffer(plane_bytes);
  auto pq = backend.CreateBuffer(plane_bytes);
  vulkan::raw::EncodeBayerRcd(
      backend, context, {&linear, 0},
      vulkan::raw::RcdPlanes{
          .r = {&r, 0}, .g = {&g, 0}, .b = {&b, 0}, .vh = {&vh, 0}, .pq = {&pq, 0}},
      input.cfa_pattern.bayer_pattern, width, height);
  linear.Reset();
  vh.Reset();
  pq.Reset();
  // The linear plane and the two direction planes go before the output image comes.
  CompleteStage(device, plane_bytes * 3);
  auto& decoded = output.Texture();
  if (hlr) {
    auto highlight = CreateHighlightBuffers(backend, static_cast<std::uint32_t>(crop.width),
                                            static_cast<std::uint32_t>(crop.height));
    vulkan::raw::EncodeHighlightReconstructPlanarAndPack(
        backend, context, {&r, 0}, {&g, 0}, {&b, 0}, decoded, highlight.Scratch(),
        input.linearization.cam_mul, crop, width, height, input.sensor.orientation_flip);
    return;
  }
  vulkan::raw::EncodePackPlanesCropInverseOrient(
      backend, context, {&r, 0}, {&g, 0}, {&b, 0}, decoded, crop, width, height,
      input.linearization.cam_mul, input.sensor.orientation_flip);
}

/// `GpuPassKind::Lens`: the lens calibration of `develop.sensor_linear` in place, recorded into the
/// open recording (the OpenCL form copies to a buffer and waits for the queue).
void EncodeLensCalibration(VulkanRenderDevice& device, const ExecutionPlan& plan,
                           const PreparedRawInput& input, const DevelopPayload& develop_params) {
  const auto params = LensCalibrationResolver::Resolve(
      develop_params, input.color_context, plan.source.develop_output_extent,
      dng::CorrectionsOf(input.dng_warp_rectilinear));
  if (!params.has_value()) {
    return;
  }
  auto& workspace = device.Workspace();
  auto* sensor    = workspace.Images().Find(plan.sensor_linear_output);
  if (sensor == nullptr || sensor->Empty()) {
    throw Fail("missing develop.sensor_linear for the lens calibration");
  }
  auto&      image  = sensor->Texture();
  const auto width  = image.Width();
  const auto height = image.Height();
  const auto steps  = vulkan::lens::ResolveLensCalibrationSteps(*params, width, height);
  if (!steps.Any()) {
    return;
  }
  auto&                                   backend = workspace.Device();
  std::optional<VulkanBackend::Texture2D> warped;
  std::optional<VulkanBackend::Texture2D> cropped;
  if (steps.warp) {
    warped.emplace(backend.CreateTexture2D(width, height, TextureFormat::Rgba32f));
  }
  if (steps.rectangle_crop.has_value()) {
    cropped.emplace(backend.CreateTexture2D(
        static_cast<std::uint32_t>(steps.rectangle_crop->width),
        static_cast<std::uint32_t>(steps.rectangle_crop->height), TextureFormat::Rgba32f));
  }
  auto parameters = backend.CreateBuffer(vulkan::lens::kLensCalibParameterBytes);
  vulkan::lens::EncodeLensCalibration(
      backend, device.CommandContext(), image,
      vulkan::lens::LensCalibrationScratch{.warped  = warped ? &*warped : nullptr,
                                           .cropped = cropped ? &*cropped : nullptr},
      {&parameters, 0}, *params);
}

}  // namespace

void SetVulkanDevelopNeuralModelDirForTesting(std::filesystem::path model_dir) {
  g_neural_model_dir_for_test = std::move(model_dir);
}

void ExecuteVulkanDevelop(VulkanRenderDevice& device, const ExecutionPlan& plan,
                          const PreparedRawInput& input, const PipelineDocument& document) {
  const auto               neural        = RequireSupportedInput(device, plan, input, document);

  // The model comes before the first command of the Develop: a missing or wrong model fails with
  // nothing recorded, and no other demosaic runs in its place (decision B8).
  const VulkanDemosaicNet* neural_module = nullptr;
  if (neural.has_value()) {
    VulkanDemosaicNetLoadOptions options;
    options.model_dir = g_neural_model_dir_for_test;
    auto& backend     = device.Workspace().Device();
    try {
      neural_module = &VulkanDemosaicNetModels::Of(backend).Acquire(
          backend, device.CommandContext(), neural->variant, options);
    } catch (const std::runtime_error& error) {
      throw Fail(error.what());
    }
  }

  auto&              workspace   = device.Workspace();
  const auto         flags       = document.Develop()->Params().Params();
  const bool         hlr         = flags.highlights_reconstruct;
  const auto         out_w       = plan.source.develop_output_extent.width;
  const auto         out_h       = plan.source.develop_output_extent.height;
  const GraphValueId sensor_id   = plan.sensor_linear_output;
  const GraphValueId demosaic_id = input.dng_warp_rectilinear.has_value()
                                       ? GraphValueId{NodeId{"develop"}, PortId{"sensor_unwarped"}}
                                       : sensor_id;

  StageOutput        output(workspace, demosaic_id, out_w, out_h);
  if (input.input_kind == RawInputKind::RasterRgb) {
    EncodeRasterInput(device, input, document, output);
  } else if (input.input_kind == RawInputKind::DebayeredRgb ||
             input.input_kind == RawInputKind::DenoisedRgb ||
             plan.source.kind == DevelopInputKind::DirectRgb) {
    EncodeRgbInput(device, input, hlr, output);
  } else {
    const auto method =
        ResolveDevelopDemosaicMethod(flags, input.cfa_pattern.kind, input.downsample_passes);
    EncodeCfaInput(device, input, hlr, output, method, neural, neural_module);
  }
  if (input.dng_warp_rectilinear.has_value() || plan.Contains(GpuPassKind::Lens)) {
    // The scratch of the input stage (about one full-resolution image or more) goes before the
    // warp and the lens calibration allocate their full-resolution images.
    CompleteStage(device, PlaneBytes(out_w, out_h) * 4);
  }

  if (input.dng_warp_rectilinear.has_value()) {
    auto& warped = AcquireRgba(workspace, sensor_id, out_w, out_h);
    // The acquire can move the leases of the cache: find the source again.
    auto* source = workspace.Images().Find(demosaic_id);
    if (source == nullptr) {
      throw Fail("DNG warp source was lost");
    }
    diag::PreviewSubStageInterval warp(diag::PreviewSubStageKind::DngWarp);
    vulkan::geometry::EncodeWarpRectilinear(workspace.Device(), device.CommandContext(),
                                            source->Texture(), warped.Texture(),
                                            *input.dng_warp_rectilinear);
  }

  if (plan.Contains(GpuPassKind::Lens)) {
    diag::PreviewSubStageInterval lens(diag::PreviewSubStageKind::Lens);
    EncodeLensCalibration(device, plan, input, flags);
  }
}

}  // namespace alcedo

#endif  // HAVE_VULKAN
