//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The Neural Engine demosaic of the Vulkan Develop pass (#1036, phase VK16): the tile geometry of
// the DemosaicNet modules against the shared tile planner; the neural branch of
// ExecuteVulkanDevelop on a Bayer and an X-Trans RAW, with highlight reconstruction off and on,
// gives `develop.sensor_linear` of the output size with finite values; the model cache, the
// recording, and the failure rules.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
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
#include "decoders/processor/nn/vulkan_demosaicnet.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/input/prepared_raw_input.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/runtime/execution_plan.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/vulkan/vulkan_develop_pass.hpp"
#include "vulkan_pass_test_support.hpp"
#include "vulkan_workspace_test_support.hpp"

namespace alcedo {
namespace {

using namespace vulkan_pass_test;  // NOLINT(google-build-using-namespace)
namespace fs                     = std::filesystem;

constexpr const char* kBayerRaw  = "raw/street/_DSC0155.NEF";
constexpr const char* kXTransRaw = "raw/xtrans_edge/DSCF0019.RAF";

/// The full-size prepared input of @p path, decoded one time for the run. Null when it is absent.
auto                  LoadEncoded(const fs::path& path) -> std::shared_ptr<const PreparedRawInput> {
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

auto MakeNeuralDocument(bool highlights_reconstruct) -> PipelineDocument {
  auto document                  = CreateDefaultPipelineDocument();
  auto payload                   = document.Develop()->Params().Params();
  payload.demosaic_method        = "neural_engine";
  payload.highlights_reconstruct = highlights_reconstruct;
  document.Develop()->Params().ReplaceParams(std::move(payload));
  return document;
}

/// One Develop on a new Vulkan render device; returns `develop.sensor_linear`.
auto RenderVulkan(const PipelineDocument& document, const PreparedRawInput& input)
    -> std::vector<float> {
  const auto plan = GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
  VulkanRenderDevice device;
  device.BeginRender();
  ExecuteVulkanDevelop(device, plan, input, document);
  device.EndRender();
  device.WaitIdle();
  return DownloadImage(device, plan.sensor_linear_output);
}

auto DevelopExtent(const PreparedRawInput& input, const PipelineDocument& document) {
  return GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{})
      .source.develop_output_extent;
}

/// A synthetic RGGB CFA of @p width x @p height.
auto SyntheticBayer(std::uint32_t width, std::uint32_t height) -> PreparedRawInput {
  const auto pattern = gpu_dag_test::MakeRggbPattern();
  return RawInputLoader::FromUnpackedCfa(gpu_dag_test::MakeU16CfaPlane(width, height, pattern),
                                         pattern, gpu_dag_test::DefaultLinearization(),
                                         gpu_dag_test::FullSensor(width, height), DecodeRes::FULL);
}

class VulkanNeuralDevelopTest : public vulkan_workspace_test::VulkanWorkspaceFixture {
 protected:
  void TearDown() override {
    SetVulkanDevelopNeuralModelDirForTesting({});
    VulkanWorkspaceFixture::TearDown();
  }

  static auto RequireSample(const char* relative) -> std::shared_ptr<const PreparedRawInput> {
    auto input = LoadEncoded(fs::path(TEST_IMG_PATH) / relative);
    EXPECT_NE(input, nullptr) << "test image is missing: " << relative;
    return input;
  }

  /// The neural Develop of @p input with highlight reconstruction off and on: the output size,
  /// finite values.
  static void ExpectBothHighlightModesFinite(const std::string&      label,
                                             const PreparedRawInput& input) {
    for (const bool hlr : {false, true}) {
      const auto document = MakeNeuralDocument(hlr);
      const auto extent   = DevelopExtent(input, document);
      ExpectFiniteImage(label + (hlr ? ", highlight reconstruction" : ""),
                        RenderVulkan(document, input), extent.width, extent.height);
    }
  }
};

TEST(VulkanDemosaicNetGeometryTest, TrimmedTilesKeepTheOwnedTileAndWholePackCells) {
  const auto bayer = VulkanDemosaicNet::TileGeometry(VulkanDemosaicNetVariant::Bayer);
  EXPECT_EQ(bayer.trim, 14);
  EXPECT_EQ(bayer.input, 1058);
  EXPECT_EQ(bayer.packed, 529);
  EXPECT_EQ(bayer.trunk_output, 513);
  EXPECT_EQ(bayer.post_output, 1024);
  EXPECT_EQ(bayer.crop, 0);
  const auto xtrans = VulkanDemosaicNet::TileGeometry(VulkanDemosaicNetVariant::XTrans);
  EXPECT_EQ(xtrans.trim, 2);
  EXPECT_EQ(xtrans.input, 1044);
  EXPECT_EQ(xtrans.packed, 522);
  EXPECT_EQ(xtrans.trunk_output, 514);
  EXPECT_EQ(xtrans.post_output, 1026);
  EXPECT_EQ(xtrans.crop, 1);
  for (const auto& g : {bayer, xtrans}) {
    // An even shift keeps the 2 x 2 pack cells; the owned tile fits in the post output.
    EXPECT_EQ(g.trim % 2, 0);
    EXPECT_EQ(g.input % 2, 0);
    EXPECT_LE(g.crop + g.owned, g.post_output);
  }
}

TEST(VulkanDemosaicNetGeometryTest, TileJobsEqualTheSharedPlanner) {
  struct Case {
    VulkanDemosaicNetVariant variant;
    int                      width;
    int                      height;
  };
  // Small, one tile, a tile edge plus and minus one, and the two test RAWs.
  const std::vector<Case> cases = {
      {VulkanDemosaicNetVariant::Bayer, 36, 36},
      {VulkanDemosaicNetVariant::Bayer, 1024, 1024},
      {VulkanDemosaicNetVariant::Bayer, 1026, 2046},
      {VulkanDemosaicNetVariant::Bayer, 6064, 4040},
      {VulkanDemosaicNetVariant::XTrans, 24, 24},
      {VulkanDemosaicNetVariant::XTrans, 1020, 1026},
      {VulkanDemosaicNetVariant::XTrans, 2046, 1014},
      {VulkanDemosaicNetVariant::XTrans, 7752, 5178},
  };
  for (const auto& c : cases) {
    const auto policy   = c.variant == VulkanDemosaicNetVariant::Bayer
                              ? detail::MakeBayerStudentTilePolicy()
                              : detail::MakeXTransStudentTilePolicy();
    const auto expected = detail::BuildTileJobs(cv::Rect(0, 0, c.width, c.height),
                                                cv::Size(c.width, c.height), policy);
    const auto jobs     = VulkanDemosaicNetTileJobs(c.variant, c.width, c.height);
    ASSERT_EQ(jobs.size(), expected.size()) << c.width << "x" << c.height;
    for (std::size_t i = 0; i < jobs.size(); ++i) {
      EXPECT_EQ(jobs[i].input_origin, expected[i].input_origin) << i;
      EXPECT_EQ(jobs[i].destination_roi, expected[i].destination_roi) << i;
      EXPECT_EQ(jobs[i].model_output_roi, expected[i].model_output_roi) << i;
      EXPECT_EQ(jobs[i].owned_w, expected[i].owned_w) << i;
      EXPECT_EQ(jobs[i].owned_h, expected[i].owned_h) << i;
      EXPECT_EQ(jobs[i].input_w, expected[i].input_w) << i;
      EXPECT_EQ(jobs[i].input_h, expected[i].input_h) << i;
    }
  }
}

TEST_F(VulkanNeuralDevelopTest, BayerRawDevelopsToFiniteValues) {
  const auto input = RequireSample(kBayerRaw);
  ASSERT_NE(input, nullptr);
  ExpectBothHighlightModesFinite("Bayer NEF, Neural Engine", *input);
}

TEST_F(VulkanNeuralDevelopTest, XTransRawDevelopsToFiniteValues) {
  const auto input = RequireSample(kXTransRaw);
  ASSERT_NE(input, nullptr);
  ExpectBothHighlightModesFinite("X-Trans RAF, Neural Engine", *input);
}

TEST_F(VulkanNeuralDevelopTest, DevelopRecordsWithoutASubmissionAndAStableDevelopLoadsNothing) {
  const auto input    = SyntheticBayer(1200, 900);
  const auto document = MakeNeuralDocument(false);
  const auto plan     = GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  backend.ResetCounters();

  device.BeginRender();
  ExecuteVulkanDevelop(device, plan, input, document);
  EXPECT_EQ(backend.SubmitCount(), 0U);
  EXPECT_EQ(backend.WaitCount(), 0U);
  EXPECT_TRUE(device.CommandContext().IsRecording());
  device.EndRender();
  device.WaitIdle();
  const auto first_buffers = backend.BufferCreateCount();
  auto&      models        = VulkanDemosaicNetModels::Of(backend);
  EXPECT_TRUE(models.IsLoaded(VulkanDemosaicNetVariant::Bayer));
  EXPECT_FALSE(models.IsLoaded(VulkanDemosaicNetVariant::XTrans));
  EXPECT_EQ(models.LoadCount(), 1U);
  const auto first = DownloadImage(device, plan.sensor_linear_output);
  ASSERT_FALSE(first.empty());
  EXPECT_TRUE(std::all_of(first.begin(), first.end(), [](float v) { return std::isfinite(v); }));

  // The second Develop reuses the weights and the activation slots: no load and three buffers
  // fewer (the weight buffer and the two slots).
  backend.ResetCounters();
  device.BeginRender();
  ExecuteVulkanDevelop(device, plan, input, document);
  device.EndRender();
  device.WaitIdle();
  EXPECT_EQ(models.LoadCount(), 1U);
  EXPECT_EQ(backend.BufferCreateCount() + 3U, first_buffers);
  EXPECT_EQ(DownloadImage(device, plan.sensor_linear_output), first);

  // The device releases the tile workspace after a Develop; the weights stay.
  device.ReleaseNeuralDemosaicWorkspace();
  EXPECT_EQ(backend.GetAttachment(VulkanBackend::AttachmentSlot::NeuralDemosaicWorkspace), nullptr);
  EXPECT_NE(backend.GetAttachment(VulkanBackend::AttachmentSlot::NeuralDemosaicModels), nullptr);
}

TEST_F(VulkanNeuralDevelopTest, MissingModelFailsBeforeACommandAndRunsNoOtherDemosaic) {
  SetVulkanDevelopNeuralModelDirForTesting("alcedo-missing-demosaicnet-models");
  const auto input    = SyntheticBayer(256, 192);
  const auto document = MakeNeuralDocument(true);
  const auto plan     = GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  backend.ResetCounters();
  device.BeginRender();
  try {
    ExecuteVulkanDevelop(device, plan, input, document);
    ADD_FAILURE() << "a missing model did not fail";
  } catch (const std::runtime_error& error) {
    EXPECT_NE(std::string(error.what()).find("Neural Engine unavailable"), std::string::npos)
        << error.what();
  }
  EXPECT_FALSE(device.CommandContext().IsRecording());
  EXPECT_EQ(backend.BufferCreateCount(), 0U);
  EXPECT_EQ(backend.TextureCreateCount(), 0U);
  device.CancelRender();
}

TEST_F(VulkanNeuralDevelopTest, WrongModelFileFailsWithTheModuleCheck) {
  // An X-Trans file in the place of the Bayer file fails the metadata check of the module.
  const fs::path source = VulkanDemosaicNetModels::ResolveModelDir({});
  ASSERT_TRUE(fs::is_regular_file(source / "xtrans.safetensors")) << source.string();
  const fs::path folder = fs::temp_directory_path() / "alcedo_vk16_wrong_model";
  fs::create_directories(folder);
  fs::copy_file(source / "xtrans.safetensors", folder / "bayer.safetensors",
                fs::copy_options::overwrite_existing);
  SetVulkanDevelopNeuralModelDirForTesting(folder);

  const auto input    = SyntheticBayer(256, 192);
  const auto document = MakeNeuralDocument(false);
  const auto plan     = GraphCompiler::Compile(document, input.CompileSource(), RenderRequest{});
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  backend.ResetCounters();
  device.BeginRender();
  try {
    ExecuteVulkanDevelop(device, plan, input, document);
    ADD_FAILURE() << "a wrong model file did not fail";
  } catch (const std::runtime_error& error) {
    const std::string message = error.what();
    EXPECT_NE(message.find("Neural Engine unavailable"), std::string::npos) << message;
    EXPECT_NE(message.find("VulkanBayerDemosaicNet"), std::string::npos) << message;
  }
  EXPECT_FALSE(device.CommandContext().IsRecording());
  EXPECT_EQ(backend.BufferCreateCount(), 0U);
  device.CancelRender();
  fs::remove_all(folder);
}

TEST_F(VulkanNeuralDevelopTest, InvalidFrameIsRejectedBeforeACommand) {
  VulkanRenderDevice device;
  auto&              backend = device.Workspace().Device();
  device.BeginRender();
  const auto& module = VulkanDemosaicNetModels::Of(backend).Acquire(
      backend, device.CommandContext(), VulkanDemosaicNetVariant::Bayer);
  device.EndRender();
  device.WaitIdle();

  auto                   mono   = backend.CreateBuffer(std::size_t{256} * 192 * 4);
  auto                   canvas = backend.CreateBuffer(std::size_t{256} * 192 * 16);
  VulkanDemosaicNetFrame valid;
  valid.mono                = mono.DeviceAddress();
  valid.mono_bytes          = mono.Bytes();
  valid.src_width           = 256;
  valid.src_height          = 192;
  valid.aligned_width       = 256;
  valid.aligned_height      = 192;
  valid.canvas              = canvas.DeviceAddress();
  valid.canvas_bytes        = canvas.Bytes();
  valid.period              = 2;
  valid.colors              = {0, 1, 1, 2};

  auto no_canvas            = valid;
  no_canvas.canvas          = 0;
  auto small_canvas         = valid;
  small_canvas.canvas_bytes = canvas.Bytes() / 2;
  auto wrong_period         = valid;
  wrong_period.period       = 6;
  auto odd_size             = valid;
  odd_size.aligned_width    = 255;
  auto outside              = valid;
  outside.crop_x            = 2;
  auto bad_color            = valid;
  bad_color.colors[1]       = 3;
  auto& work                = VulkanDemosaicNetWorkspace::Of(backend);
  backend.ResetCounters();
  device.BeginRender();
  for (const auto* frame :
       {&no_canvas, &small_canvas, &wrong_period, &odd_size, &outside, &bad_color}) {
    EXPECT_THROW(
        (void)RecordVulkanDemosaicNetTiles(backend, device.CommandContext(), module, work, *frame),
        std::invalid_argument);
  }
  EXPECT_FALSE(device.CommandContext().IsRecording());
  EXPECT_EQ(backend.BufferCreateCount(), 0U);
  device.CancelRender();
}

}  // namespace
}  // namespace alcedo
