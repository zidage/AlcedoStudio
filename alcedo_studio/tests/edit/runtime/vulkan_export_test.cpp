//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The export of the Vulkan backend through PipelineExecutor (#1036, phase VK17): the host
// download, the Vulkan renderer, and the export split of plan section 4.2; and the memory that an
// export queue keeps (#1283, #1287).
//
// The reference backend renders the same snapshot on the same GPU through PipelineExecutor:
// OpenCL on the Vulkan device. ALCEDO_VULKAN_EXPORT_REFERENCE=cuda selects CUDA on an NVIDIA
// device. The tolerance is the one of the end-to-end OpenCL against CUDA
// test (opencl_cuda_full_pipeline_benchmark.cpp: largest 0.15, mean 4e-3; decision B9).

#ifndef HAVE_VULKAN
#error "VulkanExportTest needs HAVE_VULKAN"
#endif

#include <gtest/gtest.h>
#include <libraw/libraw.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <opencv2/core.hpp>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "edit/graph/develop_color_transform.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/pipeline/pipeline_accelerator.hpp"
#include "edit/pipeline/pipeline_executor.hpp"
#include "edit/runtime/executor_role.hpp"
#include "edit/runtime/pipeline_apply_request.hpp"
#include "edit/runtime/vulkan/vulkan_renderer.hpp"
#include "edit/runtime/vulkan/vulkan_submission_split.hpp"
#include "image/image_buffer.hpp"
#include "image/metadata_extractor.hpp"
#include "vulkan/vulkan_context.hpp"
#include "../../ai_denoise/ai_denoise_test_support.hpp"
#include "../graph/test_camera_profile.hpp"
#include "edit/input/ai_denoise_model_session.hpp"
#include "vulkan_workspace_test_support.hpp"
#ifdef HAVE_OPENCL
#include "../../vulkan/vulkan_opencl_comparison.hpp"
#endif

namespace alcedo {
namespace {

constexpr float  kLargestTolerance = 0.15F;
constexpr double kMeanTolerance    = 4.0e-3;

auto             EnvValue(const char* name) -> std::string {
  char*       value  = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) {
    return {};
  }
  std::string text(value);
  std::free(value);
  return text;
}

auto ReadBytes(const std::filesystem::path& path) -> std::vector<std::uint8_t> {
  std::ifstream stream(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

/// The encoded RAW and a Default document with the camera profile of the file.
struct ExportInput {
  std::shared_ptr<ImageBuffer>      encoded;
  std::shared_ptr<PipelineDocument> document;
};

auto LoadExportInput(const std::filesystem::path& relative) -> ExportInput {
  const auto path = std::filesystem::path(TEST_IMG_PATH) / relative;
  if (!std::filesystem::exists(path)) {
    throw std::runtime_error("missing test RAW " + path.string());
  }
  auto bytes = ReadBytes(path);
  auto raw   = std::make_unique<LibRaw>();
  if (raw->open_buffer(bytes.data(), bytes.size()) != LIBRAW_SUCCESS) {
    throw std::runtime_error("LibRaw cannot open " + path.string());
  }
  RawRuntimeColorContext imported;
  MetadataExtractor::PopulateRuntimeContextFromOpenLibRaw(*raw, imported);
  auto document = std::make_shared<PipelineDocument>(CreateDefaultPipelineDocument());
  BindImportedCameraProfile(*document, imported);
  return {std::make_shared<ImageBuffer>(std::move(bytes)), std::move(document)};
}

/// Exposure, Contrast, Shadows, Highlights, and Saturation: the point, curve, and local tone
/// stages of the Color Grade.
void ApplyEdits(PipelineDocument& document) {
  auto* grade = document.PrimaryGrade();
  ASSERT_NE(grade, nullptr);
  const auto set = [&](const OperatorTypeId& type, const char* key, double value) {
    auto* adjustment = grade->FindAdjustmentByType(type);
    ASSERT_NE(adjustment, nullptr) << key;
    adjustment->LoadJson({{key, value}});
  };
  set(type_ids::Exposure(), "exposure_ev", 0.4);
  set(type_ids::Contrast(), "contrast", 20.0);
  set(type_ids::Shadows(), "shadows", 40.0);
  set(type_ids::Highlights(), "highlights", -30.0);
  set(type_ids::Saturation(), "saturation", 15.0);
}

void SetDemosaicMethod(PipelineDocument& document, const char* method) {
  auto payload            = document.Develop()->Params().Params();
  payload.demosaic_method = method;
  document.Develop()->Params().ReplaceParams(std::move(payload));
}

auto MakeExportRequest() -> PipelineApplyRequest {
  PipelineApplyRequest request;
  request.role                         = ExecutorRole::Batch;
  request.decode_res                   = DecodeRes::FULL;
  request.geometry.resolution.max_edge = 0;
  request.geometry.resolution.quality  = RenderQuality::Export;
  request.require_host_output          = true;
  return request;
}

auto Render(PipelineExecutor& executor, const ExportInput& input,
            const PipelineApplyRequest& request) -> cv::Mat {
  std::unique_lock lock(executor.GetRenderLock());
  const auto       snapshot = PipelineGraphSnapshot::Preview(
      input.document->Freeze(), 1, PipelineLineageId::Next(), transaction_chain_hash_t{});
  const auto result = executor.ApplyImage(*snapshot, input.encoded, request);
  if (!result.pixels || !result.pixels->cpu_data_valid_) {
    throw std::runtime_error("the render has no host pixels");
  }
  return result.pixels->GetCPUData().clone();
}

struct PixelDifference {
  double largest = 0.0;
  double mean    = 0.0;
  double rms     = 0.0;
  int    x       = 0;
  int    y       = 0;
  int    channel = 0;
};

auto Compare(const cv::Mat& reference, const cv::Mat& vulkan) -> PixelDifference {
  PixelDifference difference;
  double          sum     = 0.0;
  double          squares = 0.0;
  for (int y = 0; y < reference.rows; ++y) {
    const auto* a = reference.ptr<cv::Vec4f>(y);
    const auto* b = vulkan.ptr<cv::Vec4f>(y);
    for (int x = 0; x < reference.cols; ++x) {
      for (int c = 0; c < 4; ++c) {
        const double d = std::abs(static_cast<double>(a[x][c]) - static_cast<double>(b[x][c]));
        sum += d;
        squares += d * d;
        if (d > difference.largest || std::isnan(d)) {
          difference.largest = std::isnan(d) ? INFINITY : d;
          difference.x       = x;
          difference.y       = y;
          difference.channel = c;
        }
      }
    }
  }
  const double count = static_cast<double>(reference.total()) * 4.0;
  difference.mean    = sum / count;
  difference.rms     = std::sqrt(squares / count);
  return difference;
}

class VulkanExportTest : public vulkan_workspace_test::VulkanWorkspaceFixture {
 protected:
  void SetUp() override {
    VulkanWorkspaceFixture::SetUp();
    if (IsSkipped() || HasFatalFailure()) {
      return;
    }
    // The reference is OpenCL on the Vulkan device. CUDA on request: its Bayer exports differ
    // from OpenCL and Vulkan by a mean of about 0.01 (phase VK17 record), above the tolerance.
    const bool nvidia = vulkan::VulkanContext::Instance().Capabilities().vendor_id == 0x10DE;
    if (nvidia && EnvValue("ALCEDO_VULKAN_EXPORT_REFERENCE") == "cuda") {
      try {
        if (ResolveAcceleratorBackend(AcceleratorBackendPreference::CUDA) == GpuBackendKind::CUDA) {
          reference_ = AcceleratorBackendPreference::CUDA;
          return;
        }
      } catch (const std::exception&) {
      }
    }
#ifdef HAVE_OPENCL
    const std::string reason = vulkan_opencl_comparison::PrepareOpenClOnTheVulkanDevice();
    if (!reason.empty()) {
      GTEST_SKIP() << reason;
    }
    reference_ = AcceleratorBackendPreference::OpenCL;
#else
    GTEST_SKIP() << "no reference backend on this GPU";
#endif
  }

  void ExpectExportEqualsReference(const std::filesystem::path& relative, bool edited,
                                   const char* demosaic_method = "default") {
    auto input = LoadExportInput(relative);
    SetDemosaicMethod(*input.document, demosaic_method);
    if (edited) {
      ApplyEdits(*input.document);
      ASSERT_FALSE(HasFatalFailure());
    }
    PipelineExecutor vulkan(ExecutorRole::Batch);
    vulkan.SetAcceleratorBackendPreference(AcceleratorBackendPreference::Vulkan);
    PipelineExecutor reference(ExecutorRole::Batch);
    reference.SetAcceleratorBackendPreference(reference_);

    const cv::Mat vulkan_pixels    = Render(vulkan, input, MakeExportRequest());
    const cv::Mat reference_pixels = Render(reference, input, MakeExportRequest());
    ASSERT_EQ(vulkan_pixels.size(), reference_pixels.size());
    ASSERT_EQ(vulkan_pixels.type(), CV_32FC4);
    ASSERT_EQ(reference_pixels.type(), CV_32FC4);

    const auto difference = Compare(reference_pixels, vulkan_pixels);
    std::printf(
        "[export] %s%s %dx%d against %s: largest %.3g at (%d,%d) channel %d, mean %.3g, "
        "rms %.3g\n",
        relative.filename().string().c_str(), edited ? " (edited)" : "", vulkan_pixels.cols,
        vulkan_pixels.rows, AcceleratorBackendPreferenceToString(reference_).data(),
        difference.largest, difference.x, difference.y, difference.channel, difference.mean,
        difference.rms);
    EXPECT_LE(difference.largest, kLargestTolerance);
    EXPECT_LE(difference.mean, kMeanTolerance);

    // The export split measured each submission of the Vulkan render.
    auto* renderer = vulkan.DebugVulkanBatchRenderer();
    ASSERT_NE(renderer, nullptr);
    const auto submissions = renderer->Device().CommandContext().SplitSubmissionMilliseconds();
    EXPECT_FALSE(submissions.empty());
  }

  AcceleratorBackendPreference reference_ = AcceleratorBackendPreference::OpenCL;
};

TEST_F(VulkanExportTest, BayerExportEqualsTheReferenceBackend) {
  // The Bayer default differs between the backends (LMMSE on Vulkan, RCD on the reference,
  // #1282); the comparison uses the method that both have.
  ExpectExportEqualsReference("raw/street/_DSC0155.NEF", false, "legacy");
}

TEST_F(VulkanExportTest, EditedBayerExportEqualsTheReferenceBackend) {
  ExpectExportEqualsReference("raw/street/_DSC0155.NEF", true, "legacy");
}

TEST_F(VulkanExportTest, BayerExportWithoutASavedMethodUsesLmmse) {
  // #1282: the export resolves the Bayer default of the Vulkan backend, as the editor does.
  auto defaulted = LoadExportInput("raw/street/_DSC0155.NEF");
  ASSERT_EQ(defaulted.document->Develop()->Params().Params().demosaic_method, "default");
  auto lmmse = LoadExportInput("raw/street/_DSC0155.NEF");
  SetDemosaicMethod(*lmmse.document, "lmmse");

  PipelineExecutor vulkan(ExecutorRole::Batch);
  vulkan.SetAcceleratorBackendPreference(AcceleratorBackendPreference::Vulkan);
  const cv::Mat defaulted_pixels = Render(vulkan, defaulted, MakeExportRequest());
  const cv::Mat lmmse_pixels     = Render(vulkan, lmmse, MakeExportRequest());
  ASSERT_EQ(defaulted_pixels.size(), lmmse_pixels.size());
  EXPECT_EQ(Compare(lmmse_pixels, defaulted_pixels).largest, 0.0);
}

TEST_F(VulkanExportTest, XTransExportEqualsTheReferenceBackend) {
  ExpectExportEqualsReference("raw/xtrans_edge/DSCF0019.RAF", true);
}

// Plan section 4.2 (VX3): no export submission above 8 ms of measured GPU time, the first export
// of the size included (its work of no known time runs one unit first). On Iris Xe (vendor
// 0x8086) the cost of a row of the highlight reconstruction kernels grows up to 2.7 times along
// the image inside one submission (phase VK17 record), so the limit there is twice the budget;
// the test prints the measured values of each device.
TEST_F(VulkanExportTest, FullResolutionExportStaysInTheSubmissionBudget) {
  const auto input = LoadExportInput("raw/camera/nikon/z8/DSC_2230.NEF");
  ApplyEdits(*input.document);
  ASSERT_FALSE(HasFatalFailure());
  const bool       intel    = vulkan::VulkanContext::Instance().Capabilities().vendor_id == 0x8086;
  const double     limit_ms = (intel ? 2.0 : 1.0) * VulkanSubmissionSplit::kBudgetNs * 1.0e-6;
  PipelineExecutor executor(ExecutorRole::Batch);
  executor.SetAcceleratorBackendPreference(AcceleratorBackendPreference::Vulkan);
  for (int run = 0; run < 3; ++run) {
    const cv::Mat pixels      = Render(executor, input, MakeExportRequest());
    auto&         context     = executor.DebugVulkanBatchRenderer()->Device().CommandContext();
    const auto    submissions = context.SplitSubmissionMilliseconds();
    ASSERT_FALSE(submissions.empty());
    const auto largest = std::max_element(submissions.begin(), submissions.end());
    double     total   = 0.0;
    for (const double ms : submissions) {
      total += ms;
    }
    std::printf("[split] run %d %dx%d: %zu submissions, largest %.3f ms (#%zu), sum %.1f ms\n", run,
                pixels.cols, pixels.rows, submissions.size(), *largest,
                static_cast<std::size_t>(largest - submissions.begin()), total);
    for (std::size_t i = 0; i < submissions.size(); ++i) {
      EXPECT_LE(submissions[i], limit_ms) << "run " << run << " submission " << i;
    }
  }
}

// A thumbnail (batch, preview quality) and a preview have no split: their work goes to the queue
// without timestamps and without a wait between submissions.
TEST_F(VulkanExportTest, ThumbnailRenderIsNotSplit) {
  const auto       input   = LoadExportInput("raw/street/_DSC0155.NEF");
  auto             request = MakeExportRequest();
  PipelineExecutor executor(ExecutorRole::Batch);
  executor.SetAcceleratorBackendPreference(AcceleratorBackendPreference::Vulkan);
  (void)Render(executor, input, request);
  auto& context = executor.DebugVulkanBatchRenderer()->Device().CommandContext();
  EXPECT_TRUE(context.ExportSplitEnabled());

  request.geometry.resolution.max_edge = 512;
  request.geometry.resolution.quality  = RenderQuality::Preview;
  const cv::Mat thumbnail              = Render(executor, input, request);
  EXPECT_EQ(std::max(thumbnail.cols, thumbnail.rows), 512);
  EXPECT_FALSE(context.ExportSplitEnabled());
  // Turning the split on cleared the times; a render without it adds none.
  const auto before = context.SplitSubmissionMilliseconds().size();
  (void)Render(executor, input, request);
  EXPECT_EQ(context.SplitSubmissionMilliseconds().size(), before);
}

// #1283: an export keeps the device memory it gives back, the next export of the same size takes
// it instead of new memory, and the release of the binding at the end of the queue gives it back.
// A render of another quality gives it back at its start.
TEST_F(VulkanExportTest, ExportKeepsItsMemoryForTheNextExportUntilTheBindingIsReleased) {
  const auto       input = LoadExportInput("raw/street/_DSC0155.NEF");
  PipelineExecutor executor(ExecutorRole::Batch);
  executor.SetAcceleratorBackendPreference(AcceleratorBackendPreference::Vulkan);
  const cv::Mat first   = Render(executor, input, MakeExportRequest());
  auto&         backend = executor.DebugVulkanBatchRenderer()->Device().Workspace().Device();
  EXPECT_TRUE(backend.KeepsFreedMemory());
  const auto kept = backend.KeptMemoryBytes();
  EXPECT_GT(kept, std::size_t{0});

  // The first export allocated its memory (the device was created for it).
  const auto first_allocations = backend.MallocCount();
  backend.ResetCounters();
  const cv::Mat second = Render(executor, input, MakeExportRequest());
  std::printf(
      "[keep] kept %zu bytes; first export %llu allocations; second export %llu "
      "allocations, %llu reuses\n",
      kept, static_cast<unsigned long long>(first_allocations),
      static_cast<unsigned long long>(backend.MallocCount()),
      static_cast<unsigned long long>(backend.KeptMemoryReuseCount()));
  EXPECT_GT(backend.KeptMemoryReuseCount(), 0U);
  EXPECT_LT(backend.MallocCount() * 4, first_allocations);
  ASSERT_EQ(first.size(), second.size());
  EXPECT_EQ(cv::norm(first, second, cv::NORM_INF), 0.0);

  {
    std::unique_lock lock(executor.GetRenderLock());
    executor.ReleaseBinding();
  }
  EXPECT_EQ(backend.KeptMemoryBytes(), 0U);

  (void)Render(executor, input, MakeExportRequest());
  EXPECT_GT(backend.KeptMemoryBytes(), std::size_t{0});
  auto thumbnail                         = MakeExportRequest();
  thumbnail.geometry.resolution.max_edge = 512;
  thumbnail.geometry.resolution.quality  = RenderQuality::Preview;
  (void)Render(executor, input, thumbnail);
  EXPECT_FALSE(backend.KeepsFreedMemory());
  EXPECT_EQ(backend.KeptMemoryBytes(), 0U);
}

// #1287: an export keeps the AI Denoise session for the next export of its queue as kept memory of
// the device, and the end of the queue (the release of the binding) gives it back. An export that
// creates the session gives back the kept memory of the device first. A render that is not an
// export gives the session back after its run (#1271). The model runs on a test platform.
class VulkanExportAiDenoiseTest : public vulkan_workspace_test::VulkanWorkspaceFixture {};

TEST_F(VulkanExportAiDenoiseTest, ExportKeepsTheSessionForTheNextExportOfItsQueue) {
  const ai_denoise_test::TestModelFolder folder("vulkan_export_session");
  const auto record  = std::make_shared<ai_denoise_test::TestPlatformRecord>();
  const auto session = ai_denoise_test::MakeTestModelSession(record, folder);
  auto       document = std::make_shared<PipelineDocument>(CreateDefaultPipelineDocument());
  gpu_dag_test::EnsureTestCameraProfile(*document);
  document->Develop()->Params().ApplyAiDenoiseUpdate(DevelopAiDenoise{std::string(64, 'c')});
  const auto snapshot = PipelineGraphSnapshot::Preview(
      document->Freeze(), 1, PipelineLineageId::Next(), transaction_chain_hash_t{});
  const auto image  = std::make_shared<ImageBuffer>(std::vector<std::uint8_t>(256, 7));
  const auto unpack = [](std::span<const std::byte>, DecodeRes) {
    return ai_denoise_test::MakeBayerInput(96, 64, ai_denoise_test::BayerPattern("RGGB"));
  };
  const auto render = [&](VulkanRenderer& renderer, const PipelineApplyRequest& request) {
    const auto pixels = renderer.Render(*snapshot, image, request);
    EXPECT_TRUE(pixels && pixels->cpu_data_valid_);
  };

  VulkanRenderer renderer(ExecutorRole::Batch, unpack, nullptr, nullptr, session);
  render(renderer, MakeExportRequest());
  auto& backend = renderer.Device().Workspace().Device();
  EXPECT_TRUE(session->IsSessionLoaded());
  EXPECT_TRUE(backend.KeepsMemoryOutsideTheDevice());
  render(renderer, MakeExportRequest());
  EXPECT_EQ(session->Stats().denoise_runs, 2U);
  EXPECT_EQ(record->sessions_created.load(), 1);

  // The editor gave the session back: the next export creates it with no kept device memory.
  session->Release();
  ASSERT_GT(backend.KeptMemoryBytes(), std::size_t{0});
  backend.ResetCounters();
  render(renderer, MakeExportRequest());
  EXPECT_EQ(record->sessions_created.load(), 2);
  const auto allocations_with_new_session = backend.MallocCount();
  EXPECT_GT(allocations_with_new_session, 0U);
  // With the session loaded, the next export takes the kept memory.
  backend.ResetCounters();
  render(renderer, MakeExportRequest());
  EXPECT_EQ(record->sessions_created.load(), 2);
  EXPECT_LT(backend.MallocCount(), allocations_with_new_session);

  renderer.ReleaseBinding();
  EXPECT_FALSE(session->IsSessionLoaded());
  EXPECT_FALSE(backend.KeepsMemoryOutsideTheDevice());

  // A render of another quality gives it back after its run.
  render(renderer, MakeExportRequest());
  EXPECT_TRUE(session->IsSessionLoaded());
  auto preview                         = MakeExportRequest();
  preview.geometry.resolution.max_edge = 512;
  preview.geometry.resolution.quality  = RenderQuality::Preview;
  render(renderer, preview);
  EXPECT_FALSE(session->IsSessionLoaded());
  EXPECT_FALSE(backend.KeepsMemoryOutsideTheDevice());

  // The editor gives it back after its run.
  VulkanRenderer editor(ExecutorRole::Interactive, unpack, nullptr, nullptr, session);
  auto           interactive = MakeExportRequest();
  interactive.role           = ExecutorRole::Interactive;
  interactive.geometry.resolution.quality = RenderQuality::Preview;
  const auto runs = session->Stats().denoise_runs;
  render(editor, interactive);
  EXPECT_EQ(session->Stats().denoise_runs, runs + 1);
  EXPECT_FALSE(session->IsSessionLoaded());
}

// From phase VK18 a Vulkan render presents into the Vulkan frame image of the sink. A sink without
// one fails the render with that error: no frame is published, and no host or other backend path
// presents in its place (decision B8).
TEST_F(VulkanExportTest, RenderWithASinkWithoutAVulkanFrameImageFails) {
  class NullSink final : public IFrameSink {
   public:
    void EnsureSize(int, int) override {}
    auto MapResourceForWrite(FrameMemoryDomain domain) -> FrameWriteMapping override {
      requested_domain = domain;
      return {};
    }
    void UnmapResource() override {}
    void NotifyFrameReady(const FrameCompletionSubmission&) override { ++frames_ready; }
    auto GetWidth() const -> int override { return 0; }
    auto GetHeight() const -> int override { return 0; }

    FrameMemoryDomain requested_domain = FrameMemoryDomain::HostVisible;
    int               frames_ready     = 0;
  } sink;
  const auto       input = LoadExportInput("raw/street/_DSC0155.NEF");
  PipelineExecutor executor(ExecutorRole::Interactive);
  executor.SetAcceleratorBackendPreference(AcceleratorBackendPreference::Vulkan);
  PipelineApplyRequest request;
  request.role                         = ExecutorRole::Interactive;
  request.geometry.resolution.max_edge = 1024;
  request.sink                         = &sink;
  std::unique_lock lock(executor.GetRenderLock());
  const auto       snapshot = PipelineGraphSnapshot::Preview(
      input.document->Freeze(), 1, PipelineLineageId::Next(), transaction_chain_hash_t{});
  try {
    (void)executor.Apply(*snapshot, input.encoded, request);
    FAIL() << "a Vulkan render into a sink without a Vulkan frame image did not fail";
  } catch (const std::runtime_error& error) {
    EXPECT_NE(std::string(error.what()).find("Vulkan RGBA32F frame image"), std::string::npos)
        << error.what();
  }
  EXPECT_EQ(sink.requested_domain, FrameMemoryDomain::VulkanDevice);
  EXPECT_EQ(sink.frames_ready, 0);
}

// A slider step renders the photo again with the Develop result from the cache. The stages after
// Develop reuse their transient slabs: taking new device memory from the driver for each step cost
// the editor preview about 8 ms, while Windows cleared the memory (#1269).
TEST_F(VulkanExportTest, PreviewThatReusesTheDevelopCreatesNoBuffer) {
  auto input = LoadExportInput("raw/street/_DSC0155.NEF");
  ApplyEdits(*input.document);
  VulkanRenderer       renderer(ExecutorRole::Interactive);
  PipelineApplyRequest request;
  request.role                         = ExecutorRole::Interactive;
  request.decode_res                   = DecodeRes::FULL;
  request.geometry.resolution.max_edge = 1024;
  request.geometry.resolution.quality  = RenderQuality::Preview;
  request.require_host_output          = true;
  const auto lineage                   = PipelineLineageId::Next();
  const auto render                    = [&] {
    const auto snapshot = PipelineGraphSnapshot::Preview(input.document->Freeze(), 1, lineage,
                                                                            transaction_chain_hash_t{});
    (void)renderer.Render(*snapshot, input.encoded, request);
  };
  render();
  ASSERT_GT(renderer.Resources().transient_slab_count, 0U);

  input.document->PrimaryGrade()
      ->FindAdjustmentByType(type_ids::Exposure())
      ->LoadJson({{"exposure_ev", -0.3}});
  auto& backend = renderer.Device().Workspace().Device();
  backend.ResetCounters();
  const auto before = renderer.Stats().pass;
  render();
  const auto after = renderer.Stats().pass;
  ASSERT_EQ(after.sensor_develop_execute, before.sensor_develop_execute);
  ASSERT_GT(after.sensor_develop_skip, before.sensor_develop_skip);
  EXPECT_EQ(backend.BufferCreateCount(), 0U);
}

TEST_F(VulkanExportTest, DevelopRewriteGivesBackTheOldDevelopResultFirst) {
  // #1271: a Develop that replaces its result needs the memory of the old one for its own
  // full-resolution images, so the old result goes before the first allocation of the rewrite.
  auto input = LoadExportInput("raw/street/_DSC0155.NEF");
  VulkanRenderer       renderer(ExecutorRole::Interactive);
  PipelineApplyRequest request;
  request.role                         = ExecutorRole::Interactive;
  request.decode_res                   = DecodeRes::FULL;
  request.geometry.resolution.max_edge = 1024;
  request.geometry.resolution.quality  = RenderQuality::Preview;
  request.require_host_output          = true;
  const auto lineage                   = PipelineLineageId::Next();
  const auto render                    = [&] {
    const auto snapshot = PipelineGraphSnapshot::Preview(input.document->Freeze(), 1, lineage,
                                                         transaction_chain_hash_t{});
    (void)renderer.Render(*snapshot, input.encoded, request);
  };
  auto&      images          = renderer.Device().Workspace().Images();
  const auto develop_results = [&] {
    const auto ids = images.CurrentValueIds();
    return std::count_if(ids.begin(), ids.end(), [&](const GraphValueId& id) {
      return id.producer == input.document->Develop()->Id();
    });
  };
  render();
  ASSERT_GT(develop_results(), 0);

  auto develop                   = input.document->Develop()->Params().Params();
  develop.highlights_reconstruct = !develop.highlights_reconstruct;
  input.document->Develop()->Params().ReplaceParams(develop);
  auto& backend = renderer.Device().Workspace().Device();
  backend.FailNextUpload();
  EXPECT_THROW(render(), std::runtime_error);
  renderer.Device().WaitIdle();
  EXPECT_EQ(develop_results(), 0) << "the failed rewrite found the old result already given back";

  const auto before = renderer.Stats().pass;
  render();
  EXPECT_EQ(renderer.Stats().pass.sensor_develop_execute, before.sensor_develop_execute + 1U);
  EXPECT_GT(develop_results(), 0);
}

}  // namespace
}  // namespace alcedo
