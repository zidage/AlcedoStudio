//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The Develop pass of the Vulkan backend against the Develop pass of a reference backend on the
// same GPU (#1036, phase VK6, decision B9). The reference backend is OpenCL when the build has
// OpenCL (Windows), else Metal (macOS, where the build has no OpenCL). Both sides run the product
// functions on the same prepared input and compare `develop.sensor_linear`. With highlight
// reconstruction the Vulkan Develop has the method of #1275, which the reference backends do not
// have: those cases compare the Develop with the chain of the Vulkan encode functions.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "../input/prepared_raw_test_support.hpp"
#include "decoders/processor/operators/gpu/vulkan_highlight_reconstruct.hpp"
#include "decoders/processor/operators/gpu/vulkan_lmmse_demosaic.hpp"
#include "decoders/processor/operators/gpu/vulkan_raw_encode.hpp"
#include "edit/graph/graph_ids.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/input/prepared_raw_input.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/runtime/develop_ai_denoise.hpp"
#include "edit/runtime/develop_demosaic.hpp"
#include "edit/runtime/execution_plan.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/pass_kind.hpp"
#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/vulkan/vulkan_develop_pass.hpp"
#include "edit/runtime/vulkan/vulkan_pass_encoder.hpp"
#include "vulkan/vulkan_context.hpp"
#include "vulkan_reference_backend_support.hpp"
#include "vulkan_workspace_test_support.hpp"

namespace alcedo {
namespace {

using namespace vulkan_reference;

constexpr const char* kClippedBayerRaw = "raw/street/_DSC0155.NEF";
constexpr const char* kXTransRaw       = "raw/xtrans_edge/DSCF0019.RAF";
constexpr const char* kLinearDng       = "raw/linear_dng/mfzoty.dng";
constexpr const char* kWarpDng =
    "tag @ryanbreitkreutz - free raws from @signatureeditsco - DSC06683.dng";

/// The full-size prepared input of @p path, decoded one time for the run. Null when it is absent.
auto LoadEncoded(const std::filesystem::path& path) -> std::shared_ptr<const PreparedRawInput> {
  static std::map<std::string, std::shared_ptr<const PreparedRawInput>> cache;
  if (const auto it = cache.find(path.string()); it != cache.end()) {
    return it->second;
  }
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return nullptr;
  }
  const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
  std::vector<std::byte>  bytes(chars.size());
  std::memcpy(bytes.data(), chars.data(), chars.size());
  auto input = std::make_shared<const PreparedRawInput>(
      RawInputLoader::LoadEncoded(std::span<const std::byte>(bytes), DecodeRes::FULL));
  cache[path.string()] = input;
  return input;
}

auto MakeDocument(bool highlights_reconstruct, const char* demosaic_method = "legacy")
    -> PipelineDocument {
  auto document                  = CreateDefaultPipelineDocument();
  auto payload                   = document.Develop()->Params().Params();
  payload.demosaic_method        = demosaic_method;
  payload.highlights_reconstruct = highlights_reconstruct;
  document.Develop()->Params().ReplaceParams(std::move(payload));
  return document;
}

/// One Develop on a new render device of @p Device; returns `develop.sensor_linear`.
template <class Device, class Execute>
auto RenderDevelop(const PipelineDocument& document, const PreparedRawInput& input, Execute execute)
    -> std::vector<float> {
  const auto plan = GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
  Device     device;
  device.BeginRender();
  execute(device, plan, input, document);
  device.EndRender();
  device.WaitIdle();
  return DownloadImage(device, plan.sensor_linear_output);
}

/// The width of `develop.sensor_linear` of @p input.
auto DevelopWidth(const PreparedRawInput& input) -> std::uint32_t {
  return GraphCompiler::Compile(CreateDefaultPipelineDocument(), input.CompileSource(),
                                RenderRequest{})
      .source.develop_output_extent.width;
}

auto RenderVulkan(const PipelineDocument& document, const PreparedRawInput& input)
    -> std::vector<float> {
  return RenderDevelop<VulkanRenderDevice>(document, input, ExecuteVulkanDevelop);
}

auto RenderReference(const PipelineDocument& document, const PreparedRawInput& input)
    -> std::vector<float> {
  return RenderDevelop<ReferenceRenderDevice>(document, input, ExecuteReferenceDevelop);
}

class VulkanDevelopTest : public vulkan_workspace_test::VulkanWorkspaceFixture {
 protected:
  void SetUp() override {
    VulkanWorkspaceFixture::SetUp();
    const std::string reason = PrepareReferenceBackend();
    ASSERT_TRUE(reason.empty()) << reason;
  }

  static auto RequireSample(const char* relative) -> std::shared_ptr<const PreparedRawInput> {
    auto input = LoadEncoded(std::filesystem::path(TEST_IMG_PATH) / relative);
    EXPECT_NE(input, nullptr) << "test image is missing: " << relative;
    return input;
  }

  /// The Develop of @p input without highlight reconstruction on both backends.
  static void ExpectDevelopEqualsTheReferenceBackend(const std::string&      label,
                                                     const PreparedRawInput& input,
                                                     const Tolerance&        tolerance) {
    const auto document = MakeDocument(false);
    ExpectEqualToReference(label, RenderReference(document, input), RenderVulkan(document, input),
                           DevelopWidth(input), tolerance);
  }
};

// The tolerances of the measurement of this phase (plan, VK6 completion record).
/// The demosaic and highlight cases where the two backends round the RCD steps differently: the
/// bound is the root mean square; the largest value only catches a gross error.
constexpr Tolerance kRoundingDemosaicTolerance = {0.5, 0.5, 0, 2.5e-4};

/// The tolerance of the demosaic and highlight cases on the GPU of the Vulkan context.
auto                DemosaicTolerance() -> Tolerance {
#if defined(HAVE_OPENCL)
  // Intel Iris Xe: on a clipped Bayer RAW the red and blue RCD steps of the Intel Vulkan and
  // OpenCL drivers differ by up to 0.058 at about 2600 of 24 million texels (rms 1.4e-5; 1.2e-4
  // with the highlight reconstruction, which spreads them). Accepted by the user 2026-11-27
  // (#1213). Other GPUs: the RCD tolerance of VK4 against OpenCL (B9).
  constexpr std::uint32_t kIntelVendorId = 0x8086;
  if (vulkan::VulkanContext::Instance().Capabilities().vendor_id == kIntelVendorId) {
    return kRoundingDemosaicTolerance;
  }
  return Uniform(1.0e-4);
#else
  // Metal: the Metal RAW kernels have fast math and contract products into FMAs, the OpenCL and
  // Vulkan kernels do not: on the Apple M4 the RCD and X-Trans results of Metal differ from Vulkan
  // by up to 0.47 (rms 1.3e-4) at a few edges of the image. With Metal built without fast math and
  // contraction, the two were equal bit for bit (VK6 record).
  return kRoundingDemosaicTolerance;
#endif
}
constexpr Tolerance kDevelopTolerance = Uniform(1.0e-4);
constexpr Tolerance kLensTolerance    = Uniform(5.0e-4);
/// 1e-5 inside (the DNG warp tolerance of VK5); 8 ulp of a coordinate below 16384 in the border
/// band, where the bilinear footprint reaches outside the source and a value difference is the
/// position difference (VK5 record).
constexpr Tolerance kWarpTolerance    = {1.0e-5, 8.0 * 0x1p-10, 16};

TEST_F(VulkanDevelopTest, BayerRawEqualsTheReferenceBackend) {
  const auto input = RequireSample(kClippedBayerRaw);
  ASSERT_NE(input, nullptr);
  ASSERT_EQ(input->cfa_pattern.kind, RawCfaKind::Bayer2x2);
  ExpectDevelopEqualsTheReferenceBackend("Bayer NEF", *input, DemosaicTolerance());
}

TEST_F(VulkanDevelopTest, XTransRawEqualsTheReferenceBackend) {
  const auto input = RequireSample(kXTransRaw);
  ASSERT_NE(input, nullptr);
  ASSERT_EQ(input->cfa_pattern.kind, RawCfaKind::XTrans6x6);
  ExpectDevelopEqualsTheReferenceBackend("X-Trans RAF", *input, DemosaicTolerance());
}

TEST_F(VulkanDevelopTest, LinearDngEqualsTheReferenceBackend) {
  const auto input = RequireSample(kLinearDng);
  ASSERT_NE(input, nullptr);
  ASSERT_EQ(input->input_kind, RawInputKind::DebayeredRgb);
  ExpectDevelopEqualsTheReferenceBackend("linear DNG", *input, kDevelopTolerance);
}

// ---- Highlight reconstruction
// --------------------------------------------------------------------

auto CropOf(const PreparedRawInput& input) -> RectI {
  if (input.demosaic_output_crop.width > 0 && input.demosaic_output_crop.height > 0) {
    return input.demosaic_output_crop;
  }
  return RectI{0, 0, static_cast<std::int32_t>(input.host_extent.width),
               static_cast<std::int32_t>(input.host_extent.height)};
}

/// The Develop of @p input with highlight reconstruction and the legacy demosaic, recorded with the
/// encode functions: the linearization, the demosaic (RCD for Bayer, the X-Trans interpolation),
/// and the reconstruction with the pack (vulkan_highlight_reconstruct.hpp).
auto HighlightDevelopWithTheEncodeFunctions(const PreparedRawInput& input) -> std::vector<float> {
  const auto         width  = input.host_extent.width;
  const auto         height = input.host_extent.height;
  const auto         count  = static_cast<std::size_t>(width) * height;
  const RectI        crop   = CropOf(input);
  const int          flip   = input.sensor.orientation_flip;
  const bool         turned = flip == 5 || flip == 6;
  VulkanRenderDevice device;
  auto&              backend     = device.Workspace().Device();
  auto&              context     = device.CommandContext();
  auto               destination = backend.CreateTexture2D(
      static_cast<std::uint32_t>(turned ? crop.height : crop.width),
      static_cast<std::uint32_t>(turned ? crop.width : crop.height), TextureFormat::Rgba32f);
  auto       scratch = backend.CreateBuffer(vulkan::raw::HighlightScratchBytes(
      static_cast<std::uint32_t>(crop.width), static_cast<std::uint32_t>(crop.height)));
  const auto cam     = std::span<const float, 4>(input.linearization.cam_mul);
  auto       upload  = backend.CreateBuffer(input.pixels.ByteCount());
  backend.UploadBufferRange(upload, 0, input.pixels.Span(), context);
  if (input.input_kind == RawInputKind::DebayeredRgb) {
    EXPECT_TRUE(input.rgb_linearization.has_value());
    vulkan::raw::EncodeLinearizeRgb(backend, context, {&upload, 0}, width, height,
                                    DevelopRgbLinearization(input, true));
    vulkan::raw::EncodeHighlightRgbaAndPack(backend, context, {&upload, 0}, destination,
                                            {&scratch, 0}, cam, crop, width, height, flip);
  } else {
    auto linear     = backend.CreateBuffer(count * sizeof(float));
    auto parameters = backend.CreateBuffer(vulkan::raw::kToLinearRefParameterBytes);
    vulkan::raw::EncodeToLinearRef(backend, context, {&upload, 0}, {&linear, 0}, {&parameters, 0},
                                   width, height, input.linearization, input.cfa_pattern);
    if (input.cfa_pattern.kind == RawCfaKind::XTrans6x6) {
      auto green             = backend.CreateBuffer(count * sizeof(float));
      auto rgba              = backend.CreateBuffer(count * 4 * sizeof(float));
      auto xtrans_parameters = backend.CreateBuffer(vulkan::raw::kXTransParameterBytes);
      vulkan::raw::EncodeXTrans(backend, context, {&linear, 0}, {&green, 0}, {&rgba, 0},
                                {&xtrans_parameters, 0}, input.cfa_pattern.xtrans_pattern, width,
                                height, input.downsample_passes == 0 ? 3 : 1);
      vulkan::raw::EncodeHighlightRgbaAndPack(backend, context, {&rgba, 0}, destination,
                                              {&scratch, 0}, cam, crop, width, height, flip);
      backend.SynchronizeRecordedWork(context);
    } else {
      auto r  = backend.CreateBuffer(count * sizeof(float));
      auto g  = backend.CreateBuffer(count * sizeof(float));
      auto b  = backend.CreateBuffer(count * sizeof(float));
      auto vh = backend.CreateBuffer(count * sizeof(float));
      auto pq = backend.CreateBuffer(count * sizeof(float));
      vulkan::raw::EncodeBayerRcd(
          backend, context, {&linear, 0},
          vulkan::raw::RcdPlanes{
              .r = {&r, 0}, .g = {&g, 0}, .b = {&b, 0}, .vh = {&vh, 0}, .pq = {&pq, 0}},
          input.cfa_pattern.bayer_pattern, width, height);
      vulkan::raw::EncodeHighlightPlanesAndPack(backend, context, {&r, 0}, {&g, 0}, {&b, 0},
                                                destination, {&scratch, 0}, cam, crop, width,
                                                height, flip);
      backend.SynchronizeRecordedWork(context);
    }
  }
  std::vector<float> rgba(static_cast<std::size_t>(crop.width) * crop.height * 4);
  backend.DownloadTexture2D(destination, std::as_writable_bytes(std::span<float>(rgba)), context);
  return rgba;
}

/// The Develop of @p input with highlight reconstruction equals the encode functions: the same
/// kernels with the same parameters give the same bits.
void ExpectHighlightDevelopEqualsTheEncodeFunctions(const std::string&      label,
                                                    const PreparedRawInput& input) {
  ExpectEqualToReference(label + ", highlight reconstruction",
                         HighlightDevelopWithTheEncodeFunctions(input),
                         RenderVulkan(MakeDocument(true), input), DevelopWidth(input), Uniform(0.0),
                         "the encode functions");
}

TEST_F(VulkanDevelopTest, HighlightDevelopOfABayerRawEqualsTheEncodeFunctions) {
  const auto input = RequireSample(kClippedBayerRaw);
  ASSERT_NE(input, nullptr);
  ExpectHighlightDevelopEqualsTheEncodeFunctions("Bayer NEF", *input);
}

TEST_F(VulkanDevelopTest, HighlightDevelopOfAnXTransRawEqualsTheEncodeFunctions) {
  const auto input = RequireSample(kXTransRaw);
  ASSERT_NE(input, nullptr);
  ExpectHighlightDevelopEqualsTheEncodeFunctions("X-Trans RAF", *input);
}

TEST_F(VulkanDevelopTest, HighlightDevelopOfALinearDngEqualsTheEncodeFunctions) {
  const auto input = RequireSample(kLinearDng);
  ASSERT_NE(input, nullptr);
  ASSERT_EQ(input->input_kind, RawInputKind::DebayeredRgb);
  ExpectHighlightDevelopEqualsTheEncodeFunctions("linear DNG", *input);
}

TEST_F(VulkanDevelopTest, DngWarpOfARealDngEqualsTheReferenceBackend) {
  // The OpcodeList3 WarpRectilinear of a real DNG on a position ramp of its sensor size (plan
  // section 11): `develop.sensor_unwarped` to `develop.sensor_linear` in the Develop pass.
  const auto dng = LoadEncoded(std::filesystem::path(ALCEDO_CI_RAW_FIXTURE_ROOT) / kWarpDng);
  ASSERT_NE(dng, nullptr) << "test image is missing: " << kWarpDng;
  ASSERT_TRUE(dng->dng_warp_rectilinear.has_value());
  const std::uint32_t width  = dng->host_extent.width;
  const std::uint32_t height = dng->host_extent.height;
  auto input = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(width, height),
                                             gpu_dag_test::FullSensor(width, height));
  input.dng_warp_rectilinear = dng->dng_warp_rectilinear;
  const auto document        = MakeDocument(false);
  const auto vulkan          = RenderVulkan(document, input);
  const auto expected        = RenderReference(document, input);
  ExpectEqualToReference("WarpRectilinear of a real DNG (" +
                             std::to_string(dng->dng_warp_rectilinear->coefficient_set_count) +
                             " sets)",
                         expected, vulkan, width, kWarpTolerance);
}

TEST_F(VulkanDevelopTest, LensCalibrationEqualsTheReferenceBackend) {
  // A position ramp (R = (x + 0.5) / width, G = (y + 0.5) / height; plan section 11) with the
  // Lensfun profile of the OpenCL vignetting test: a value difference is a position difference.
  constexpr std::uint32_t kWidth  = 640;
  constexpr std::uint32_t kHeight = 480;
  auto input = RawInputLoader::FromDirectRgb(gpu_dag_test::MakeF32RgbaPlane(kWidth, kHeight),
                                             gpu_dag_test::FullSensor(kWidth, kHeight));
  input.color_context.valid_               = true;
  input.color_context.lens_metadata_valid_ = false;
  input.color_context.focal_length_mm_     = 32.0f;
  input.color_context.aperture_f_number_   = 1.8f;
  input.color_context.focus_distance_m_    = 10.0f;
  input.color_context.crop_factor_hint_    = 1.534f;

  const auto plain                         = MakeDocument(false);
  auto       document                      = MakeDocument(false);
  auto       payload                       = document.Develop()->Params().Params();
  payload.lens_enabled                     = true;
  payload.apply_vignetting                 = true;
  payload.apply_distortion                 = true;
  payload.apply_tca                        = true;
  payload.apply_crop                       = false;
  payload.projection_enabled               = false;
  payload.lens_maker                       = "Zeiss";
  payload.lens_model                       = "Touit 1.8/32";
  payload.lens_profile_db_path             = ALCEDO_LENS_PROFILE_DB_DIR;
  document.Develop()->Params().ReplaceParams(std::move(payload));
  const auto plan = GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
  ASSERT_TRUE(plan.Contains(GpuPassKind::Lens));

  const auto vulkan   = RenderVulkan(document, input);
  const auto expected = RenderReference(document, input);
  const auto without  = RenderVulkan(plain, input);
  ASSERT_EQ(vulkan.size(), without.size());
  // The lens stage ran.
  EXPECT_GT(Compare(without, vulkan, Uniform(1.0e-3)).above, 0U);
  ExpectEqualToReference("lens vignetting, distortion, TCA", expected, vulkan, kWidth,
                         kLensTolerance);
}

TEST_F(VulkanDevelopTest, DevelopRecordsIntoOneRecordingWithoutASubmission) {
  const auto pattern = gpu_dag_test::MakeRggbPattern();
  const auto input   = RawInputLoader::FromUnpackedCfa(
      gpu_dag_test::MakeU16CfaPlane(96, 64, pattern), pattern, gpu_dag_test::DefaultLinearization(),
      gpu_dag_test::FullSensor(96, 64), DecodeRes::FULL);
  const auto document = MakeDocument(true);
  const auto plan     = GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  backend.ResetCounters();
  device.BeginRender();
  PassEncoder<VulkanBackend, GpuPassKind::UploadRaw>::Encode(device, plan, input, document);
  EXPECT_EQ(backend.SubmitCount(), 0U);
  EXPECT_EQ(backend.WaitCount(), 0U);
  EXPECT_TRUE(device.CommandContext().IsRecording());
  device.EndRender();
  device.WaitIdle();
  EXPECT_EQ(backend.SubmitCount(), 1U);
  const auto pixels = DownloadImage(device, plan.sensor_linear_output);
  ASSERT_EQ(pixels.size(), static_cast<std::size_t>(plan.source.develop_output_extent.width) *
                               plan.source.develop_output_extent.height * 4U);
  EXPECT_TRUE(std::all_of(pixels.begin(), pixels.end(), [](float v) { return std::isfinite(v); }));
}

TEST_F(VulkanDevelopTest, LargeDevelopCompletesAStageBeforeTheNextOneAllocates) {
  // #1271: the three RCD planes that a 24 MP Develop gives back are above the stage scratch
  // size, so the recorded work completes and they are destroyed before the highlight
  // reconstruction allocates.
  const auto input = RequireSample(kClippedBayerRaw);
  ASSERT_NE(input, nullptr);
  const auto document = MakeDocument(true);
  const auto plan     = GraphCompiler::Compile(document, input->CompileSource(), RenderRequest{});
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  backend.ResetCounters();
  device.BeginRender();
  PassEncoder<VulkanBackend, GpuPassKind::UploadRaw>::Encode(device, plan, *input, document);
  EXPECT_GE(backend.SubmitCount(), 1U);
  device.EndRender();
  device.WaitIdle();
}

TEST_F(VulkanDevelopTest, ScratchIsReleasedAndTheOutputIsReusedByASecondDevelop) {
  const auto pattern = gpu_dag_test::MakeRggbPattern();
  const auto input   = RawInputLoader::FromUnpackedCfa(
      gpu_dag_test::MakeU16CfaPlane(96, 64, pattern), pattern, gpu_dag_test::DefaultLinearization(),
      gpu_dag_test::FullSensor(96, 64), DecodeRes::FULL);
  const auto document = MakeDocument(true);
  const auto plan     = GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  const auto         before  = backend.AllocationTotals();
  backend.ResetCounters();

  device.BeginRender();
  ExecuteVulkanDevelop(device, plan, input, document);
  // The output texture; the buffers: the CFA upload, the linear plane, the parameters, five RCD
  // planes, the highlight scratch.
  EXPECT_EQ(backend.TextureCreateCount(), 1U);
  EXPECT_EQ(backend.BufferCreateCount(), 9U);
  // PlanExecutor waits after the Develop pass; then only the output is live.
  backend.SynchronizeRecordedWork(device.CommandContext());
  EXPECT_EQ(backend.RetiredResourceCount(), 0U);
  EXPECT_EQ(backend.AllocationTotals().live_allocations, before.live_allocations + 1U);
  device.EndRender();
  device.WaitIdle();
  const auto first = DownloadImage(device, plan.sensor_linear_output);

  device.BeginRender();
  ExecuteVulkanDevelop(device, plan, input, document);
  device.EndRender();
  device.WaitIdle();
  EXPECT_EQ(backend.TextureCreateCount(), 1U) << "the second Develop creates no output texture";
  EXPECT_EQ(DownloadImage(device, plan.sensor_linear_output), first);
}

// ---- The LMMSE demosaic ------------------------------------------------------------------------

/// The LMMSE demosaic of @p input with the encode functions of vulkan_lmmse_demosaic.hpp and the
/// crop, the orientation, and the highlight reconstruction of the Develop: the image that the
/// Develop with the method `lmmse` must give.
auto LmmseWithTheEncodeFunctions(const PreparedRawInput& input, bool hlr) -> std::vector<float> {
  const auto  width   = input.host_extent.width;
  const auto  height  = input.host_extent.height;
  const auto& pattern = input.cfa_pattern.bayer_pattern;
  const float limit   = vulkan::raw::LmmseSampleLimit(input.linearization, !hlr);
  const int   flip    = input.sensor.orientation_flip;
  RectI       crop{0, 0, static_cast<std::int32_t>(width), static_cast<std::int32_t>(height)};
  if (input.demosaic_output_crop.width > 0 && input.demosaic_output_crop.height > 0) {
    crop = input.demosaic_output_crop;
  }
  const bool         turned = flip == 5 || flip == 6;
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  auto&              context = device.CommandContext();
  auto               cfa     = backend.CreateBuffer(vulkan::raw::LmmseCfaCodeBytes(width, height));
  auto               parameters = backend.CreateBuffer(vulkan::raw::kToLinearRefParameterBytes);
  auto difference  = backend.CreateBuffer(vulkan::raw::LmmseDifferenceBytes(width, height));
  auto destination = backend.CreateTexture2D(
      static_cast<std::uint32_t>(turned ? crop.height : crop.width),
      static_cast<std::uint32_t>(turned ? crop.width : crop.height), TextureFormat::Rgba32f);
  backend.UploadBufferRange(cfa, 0, input.pixels.Span(), context);
  vulkan::raw::EncodeLmmseCfaCode(backend, context, {&cfa, 0}, {&parameters, 0}, width, height,
                                  input.linearization, input.cfa_pattern, limit);
  vulkan::raw::EncodeLmmseDifference(backend, context, {&cfa, 0}, {&difference, 0}, pattern, width,
                                     height);
  std::vector<float> rgba(static_cast<std::size_t>(crop.width) * crop.height * 4);
  if (!hlr) {
    vulkan::raw::EncodeLmmsePackCropInverseOrient(backend, context, {&cfa, 0}, {&difference, 0},
                                                  destination, crop, pattern, width, height, limit,
                                                  input.linearization.cam_mul, flip);
    backend.DownloadTexture2D(destination, std::as_writable_bytes(std::span<float>(rgba)), context);
    return rgba;
  }
  const std::size_t plane_bytes = static_cast<std::size_t>(width) * height * sizeof(float);
  auto              r           = backend.CreateBuffer(plane_bytes);
  auto              g           = backend.CreateBuffer(plane_bytes);
  auto              b           = backend.CreateBuffer(plane_bytes);
  vulkan::raw::EncodeLmmsePlanes(backend, context, {&cfa, 0}, {&difference, 0}, {&r, 0}, {&g, 0},
                                 {&b, 0}, pattern, width, height, limit);
  auto scratch = backend.CreateBuffer(vulkan::raw::HighlightScratchBytes(
      static_cast<std::uint32_t>(crop.width), static_cast<std::uint32_t>(crop.height)));
  vulkan::raw::EncodeHighlightPlanesAndPack(backend, context, {&r, 0}, {&g, 0}, {&b, 0},
                                            destination, {&scratch, 0}, input.linearization.cam_mul,
                                            crop, width, height, flip);
  backend.DownloadTexture2D(destination, std::as_writable_bytes(std::span<float>(rgba)), context);
  return rgba;
}

TEST_F(VulkanDevelopTest, LmmseDevelopOfABayerRawEqualsTheLmmseEncodeFunctions) {
  const auto input = RequireSample(kClippedBayerRaw);
  ASSERT_NE(input, nullptr);
  const std::uint32_t width = DevelopWidth(*input);
  for (const bool hlr : {false, true}) {
    const auto document = MakeDocument(hlr, "lmmse");
    // The same kernels with the same parameters give the same bits.
    ExpectEqualToReference(hlr ? "LMMSE, highlight reconstruction" : "LMMSE",
                           LmmseWithTheEncodeFunctions(*input, hlr), RenderVulkan(document, *input),
                           width, Uniform(0.0), "the LMMSE encode functions");
  }
  // The method changes the image: the Develop does not run RCD for it.
  const auto lmmse  = RenderVulkan(MakeDocument(false, "lmmse"), *input);
  const auto legacy = RenderVulkan(MakeDocument(false), *input);
  EXPECT_GT(Compare(legacy, lmmse, Uniform(1.0e-3)).above, 0U);
}

TEST_F(VulkanDevelopTest, LmmseDevelopHoldsLessThanAPlaneOfScratchBesideTheOutput) {
  constexpr std::uint32_t kWidth  = 1024;
  constexpr std::uint32_t kHeight = 768;
  const auto              pattern = gpu_dag_test::MakeRggbPattern();
  const auto              input =
      RawInputLoader::FromUnpackedCfa(gpu_dag_test::MakeU16CfaPlane(kWidth, kHeight, pattern),
                                      pattern, gpu_dag_test::DefaultLinearization(),
                                      gpu_dag_test::FullSensor(kWidth, kHeight), DecodeRes::FULL);
  const std::size_t plane_bytes    = static_cast<std::size_t>(kWidth) * kHeight * sizeof(float);
  const std::size_t output_bytes   = plane_bytes * 4;

  // The device memory that a Develop holds when its last command is recorded and nothing is
  // complete: the output image and every scratch range of the method.
  const auto        recorded_bytes = [&](const char* method, std::uint32_t* buffers) {
    const auto document = MakeDocument(false, method);
    const auto plan = GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
    VulkanRenderDevice device;
    auto&              backend = device.Workspace().Device();
    const auto         before  = backend.AllocationTotals();
    backend.ResetCounters();
    device.BeginRender();
    ExecuteVulkanDevelop(device, plan, input, document);
    const auto bytes = backend.AllocationTotals().live_bytes - before.live_bytes;
    *buffers         = static_cast<std::uint32_t>(backend.BufferCreateCount());
    device.EndRender();
    device.WaitIdle();
    return bytes;
  };
  std::uint32_t     lmmse_buffers  = 0;
  std::uint32_t     legacy_buffers = 0;
  const std::size_t lmmse          = recorded_bytes("lmmse", &lmmse_buffers);
  const std::size_t legacy         = recorded_bytes("legacy", &legacy_buffers);
  std::printf(
      "[%u x %u] recorded bytes beside the output of %zu: LMMSE %zu (%u buffers), RCD %zu "
      "(%u buffers); one plane is %zu\n",
      kWidth, kHeight, output_bytes, lmmse - output_bytes, lmmse_buffers, legacy - output_bytes,
      legacy_buffers, plane_bytes);
  // The CFA code, the parameters, and the difference words.
  EXPECT_EQ(lmmse_buffers, 3U);
  EXPECT_LT(lmmse - output_bytes, plane_bytes);
  // RCD: the CFA upload, the linear plane, and five planes.
  EXPECT_GT(legacy - output_bytes, plane_bytes * 6);
}

TEST_F(VulkanDevelopTest, BayerRawWithoutASavedMethodDevelopsWithLmmse) {
  // #1282: the Bayer default of the Vulkan backend is LMMSE.
  const auto input = RequireSample(kClippedBayerRaw);
  ASSERT_NE(input, nullptr);
  const std::uint32_t width = DevelopWidth(*input);
  for (const bool hlr : {false, true}) {
    ExpectEqualToReference(hlr ? "default, highlight reconstruction" : "default",
                           RenderVulkan(MakeDocument(hlr, "lmmse"), *input),
                           RenderVulkan(MakeDocument(hlr, "default"), *input), width, Uniform(0.0),
                           "the LMMSE method");
  }
}

TEST_F(VulkanDevelopTest, ReferenceBackendDevelopsABayerRawWithRcdForDefaultAndLmmse) {
  // The reference backend (OpenCL or Metal) has no LMMSE demosaic. Its Bayer default stays RCD,
  // and a photo with the saved method `lmmse` renders with that default, without an error
  // (#1282).
  const auto input = RequireSample(kClippedBayerRaw);
  ASSERT_NE(input, nullptr);
  const std::uint32_t width  = DevelopWidth(*input);
  const auto          legacy = RenderReference(MakeDocument(false, "legacy"), *input);
  ExpectEqualToReference("default", legacy, RenderReference(MakeDocument(false, "default"), *input),
                         width, Uniform(0.0), "the Legacy method");
  ExpectEqualToReference("lmmse", legacy, RenderReference(MakeDocument(false, "lmmse"), *input),
                         width, Uniform(0.0), "the Legacy method");
}

TEST(DevelopDemosaicMethodTest, LmmseIsABayerMethodOfTheFullSize) {
  constexpr DevelopDemosaicSupport kWithLmmse{.lmmse = true};
  DevelopPayload                   payload;
  payload.demosaic_method = "lmmse";
  EXPECT_EQ(ResolveDevelopDemosaicMethod(payload, RawCfaKind::Bayer2x2, 0, kWithLmmse),
            RawDemosaicMethod::Lmmse);
  EXPECT_EQ(ResolveDevelopDemosaicMethod(payload, RawCfaKind::XTrans6x6, 0, kWithLmmse),
            RawDemosaicMethod::Legacy);
  // A reduced-resolution input uses Legacy for every method.
  EXPECT_EQ(ResolveDevelopDemosaicMethod(payload, RawCfaKind::Bayer2x2, 1, kWithLmmse),
            RawDemosaicMethod::Legacy);
  EXPECT_EQ(RawDemosaicMethodToString(RawDemosaicMethod::Lmmse), "lmmse");
}

TEST(DevelopDemosaicMethodTest, DefaultFollowsTheLmmseSupportOfTheBackend) {
  // #1282: LMMSE is the Bayer default of a backend with LMMSE; the other backends keep Legacy
  // (RCD) and render a saved `lmmse` with it.
  constexpr DevelopDemosaicSupport kWithLmmse{.lmmse = true};
  constexpr DevelopDemosaicSupport kWithoutLmmse{};
  static_assert(DevelopDemosaicSupportOf<VulkanBackend>().lmmse);
  DevelopPayload payload;
  EXPECT_EQ(payload.demosaic_method, "default");
  EXPECT_EQ(ResolveDevelopDemosaicMethod(payload, RawCfaKind::Bayer2x2, 0, kWithLmmse),
            RawDemosaicMethod::Lmmse);
  EXPECT_EQ(ResolveDevelopDemosaicMethod(payload, RawCfaKind::Bayer2x2, 0, kWithoutLmmse),
            RawDemosaicMethod::Legacy);
  // X-Trans and reduced-resolution inputs keep their rule on each backend.
  for (const auto support : {kWithLmmse, kWithoutLmmse}) {
    EXPECT_EQ(ResolveDevelopDemosaicMethod(payload, RawCfaKind::XTrans6x6, 0, support),
              RawDemosaicMethod::NeuralEngine);
    EXPECT_EQ(ResolveDevelopDemosaicMethod(payload, RawCfaKind::Bayer2x2, 1, support),
              RawDemosaicMethod::Legacy);
  }
  payload.demosaic_method = "lmmse";
  EXPECT_EQ(ResolveDevelopDemosaicMethod(payload, RawCfaKind::Bayer2x2, 0, kWithoutLmmse),
            RawDemosaicMethod::Legacy);
  // A saved method stays as saved.
  payload.demosaic_method = "legacy";
  EXPECT_EQ(ResolveDevelopDemosaicMethod(payload, RawCfaKind::Bayer2x2, 0, kWithLmmse),
            RawDemosaicMethod::Legacy);
}

// The Neural Engine method runs since phase VK16 (vulkan_neural_develop_test.cpp).
TEST_F(VulkanDevelopTest, RasterPixelsWithoutRasterInputFail) {
  const auto pattern = gpu_dag_test::MakeRggbPattern();
  const auto cfa     = RawInputLoader::FromUnpackedCfa(
      gpu_dag_test::MakeU16CfaPlane(96, 64, pattern), pattern, gpu_dag_test::DefaultLinearization(),
      gpu_dag_test::FullSensor(96, 64), DecodeRes::FULL);
  const auto         document = MakeDocument(false);
  const auto         plan = GraphCompiler::Compile(document, cfa.CompileSource(), RenderRequest{});

  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  backend.ResetCounters();
  device.BeginRender();
  auto raster       = cfa;
  raster.input_kind = RawInputKind::RasterRgb;
  try {
    ExecuteVulkanDevelop(device, plan, raster, document);
    ADD_FAILURE() << "raster pixels of a document without a raster input did not fail";
  } catch (const std::runtime_error& error) {
    // Phase VK7: the raster input runs; the document needs its raster input object.
    EXPECT_NE(std::string(error.what()).find("no raster input"), std::string::npos) << error.what();
  }
  EXPECT_FALSE(device.CommandContext().IsRecording());
  EXPECT_EQ(backend.BufferCreateCount(), 0U);
  device.CancelRender();
}

TEST_F(VulkanDevelopTest, InvalidRequestIsRejectedBeforeACommand) {
  const auto pattern = gpu_dag_test::MakeRggbPattern();
  const auto input   = RawInputLoader::FromUnpackedCfa(
      gpu_dag_test::MakeU16CfaPlane(96, 64, pattern), pattern, gpu_dag_test::DefaultLinearization(),
      gpu_dag_test::FullSensor(96, 64), DecodeRes::FULL);
  const auto document = MakeDocument(false);
  const auto plan     = GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});

  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  backend.ResetCounters();
  // Outside BeginRender.
  EXPECT_THROW(ExecuteVulkanDevelop(device, plan, input, document), std::runtime_error);

  device.BeginRender();
  auto padded                = input;
  padded.pixels.stride_bytes = (96 + 2) * sizeof(std::uint16_t);
  EXPECT_THROW(ExecuteVulkanDevelop(device, plan, padded, document), std::runtime_error);
  auto empty              = input;
  empty.host_extent.width = 0;
  EXPECT_THROW(ExecuteVulkanDevelop(device, plan, empty, document), std::runtime_error);
  PipelineDocument no_develop;
  EXPECT_THROW(ExecuteVulkanDevelop(device, plan, input, no_develop), std::runtime_error);
  EXPECT_FALSE(device.CommandContext().IsRecording());
  EXPECT_EQ(backend.BufferCreateCount(), 0U);
  EXPECT_EQ(backend.TextureCreateCount(), 0U);
  device.CancelRender();
}

}  // namespace
}  // namespace alcedo
