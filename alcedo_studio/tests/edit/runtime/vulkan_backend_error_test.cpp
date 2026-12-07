//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The Vulkan fatal conditions of a render and their error records (#1301): a kernel folder without
// one module, the test switch of each other condition, and the second try of a render that is out
// of device memory.

#ifndef HAVE_VULKAN
#error "VulkanBackendErrorTest needs HAVE_VULKAN"
#endif

#include <gtest/gtest.h>
#include <libraw/libraw.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "../graph/test_camera_profile.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/runtime/executor_role.hpp"
#include "edit/runtime/pipeline_apply_request.hpp"
#include "edit/runtime/vulkan/vulkan_renderer.hpp"
#include "image/image_buffer.hpp"
#include "image/metadata_extractor.hpp"
#include "utils/diagnostics/error_record.hpp"
#include "vulkan/vulkan_context.hpp"
#include "vulkan/vulkan_kernel_inventory.hpp"
#include "vulkan/vulkan_test_fault.hpp"
#include "vulkan_workspace_test_support.hpp"

namespace alcedo {
namespace {

auto ReadBytes(const std::filesystem::path& path) -> std::vector<std::uint8_t> {
  std::ifstream stream(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

/// The encoded Bayer RAW and a Default document with the camera profile of the file.
struct RenderInput {
  std::shared_ptr<ImageBuffer>      encoded;
  std::shared_ptr<PipelineDocument> document;
};

auto LoadBayerInput() -> RenderInput {
  // The smallest Bayer RAW of the CI fixtures (git LFS), so the CI runner has it.
  const auto path = std::filesystem::path(TEST_IMG_PATH) / "ci_rawfiles" /
                    "Tag @ryanbreitkreutz - Free files from @signatureeditscoDSC00830.ARW";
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

/// A preview of the editor: full decode, 1024 px long edge, host pixels.
auto PreviewRequest(DecodeRes decode_res) -> PipelineApplyRequest {
  PipelineApplyRequest request;
  request.role                         = ExecutorRole::Interactive;
  request.decode_res                   = decode_res;
  request.geometry.resolution.max_edge = decode_res == DecodeRes::EIGHTH ? 256 : 1024;
  request.geometry.resolution.quality  = RenderQuality::Preview;
  request.require_host_output          = true;
  return request;
}

auto Render(VulkanRenderer& renderer, const RenderInput& input, const PipelineApplyRequest& request)
    -> std::shared_ptr<ImageBuffer> {
  const auto snapshot = PipelineGraphSnapshot::Preview(
      input.document->Freeze(), 1, PipelineLineageId::Next(), transaction_chain_hash_t{});
  return renderer.Render(*snapshot, input.encoded, request);
}

/// The error record of the render error of @p request, as the editor and the thumbnail path read
/// it from the error text. Fails the test when the render succeeds.
auto RecordOfFailedRender(VulkanRenderer& renderer, const RenderInput& input,
                          const PipelineApplyRequest& request) -> ErrorRecord {
  try {
    (void)Render(renderer, input, request);
  } catch (const std::exception& error) {
    return ErrorRecordFromMessage(std::string("Render failed: ") + error.what(),
                                  ErrorScope::Photo);
  }
  ADD_FAILURE() << "the render succeeded";
  return {};
}

class VulkanBackendErrorTest : public vulkan_workspace_test::VulkanWorkspaceFixture {
 protected:
  void TearDown() override {
    vulkan::ClearVulkanTestFault();
    VulkanWorkspaceFixture::TearDown();
  }
};

TEST_F(VulkanBackendErrorTest, PipelineThatDoesNotCompileGivesItsBackendRecord) {
  const auto     input = LoadBayerInput();
  VulkanRenderer renderer(ExecutorRole::Interactive);
  vulkan::SetVulkanTestFault(ErrorCategory::PipelineCompileFailed);
  const auto record = RecordOfFailedRender(renderer, input, PreviewRequest(DecodeRes::FULL));
  EXPECT_EQ(record.category, ErrorCategory::PipelineCompileFailed) << record.detail;
  EXPECT_EQ(record.scope, ErrorScope::Backend);
  EXPECT_EQ(record.actions,
            (std::vector{ErrorAction::Quit, ErrorAction::CopyDetails}));
}

TEST_F(VulkanBackendErrorTest, LostDeviceGivesItsBackendRecord) {
  const auto     input = LoadBayerInput();
  VulkanRenderer renderer(ExecutorRole::Interactive);
  vulkan::SetVulkanTestFault(ErrorCategory::DeviceLost);
  const auto record = RecordOfFailedRender(renderer, input, PreviewRequest(DecodeRes::FULL));
  EXPECT_EQ(record.category, ErrorCategory::DeviceLost) << record.detail;
  EXPECT_EQ(record.scope, ErrorScope::Backend);
}

TEST_F(VulkanBackendErrorTest, OutOfDeviceMemoryOnceRendersAfterTheCacheRelease) {
  const auto     input = LoadBayerInput();
  VulkanRenderer renderer(ExecutorRole::Interactive);
  // The first allocation of the render fails; the second try renders.
  vulkan::SetVulkanTestFault(ErrorCategory::OutOfDeviceMemory, 1);
  const auto pixels = Render(renderer, input, PreviewRequest(DecodeRes::FULL));
  ASSERT_NE(pixels, nullptr);
  EXPECT_TRUE(pixels->cpu_data_valid_);
  EXPECT_FALSE(vulkan::ConsumeVulkanTestFault(ErrorCategory::OutOfDeviceMemory))
      << "the render made no allocation, so the fault did not fire";
}

TEST_F(VulkanBackendErrorTest, FullSizeRenderOutOfDeviceMemoryTwiceGivesAFunctionRecordWithRetry) {
  const auto     input = LoadBayerInput();
  VulkanRenderer renderer(ExecutorRole::Interactive);
  vulkan::SetVulkanTestFault(ErrorCategory::OutOfDeviceMemory);
  const auto record = RecordOfFailedRender(renderer, input, PreviewRequest(DecodeRes::FULL));
  EXPECT_EQ(record.category, ErrorCategory::OutOfDeviceMemory) << record.detail;
  EXPECT_EQ(record.scope, ErrorScope::Function);
  EXPECT_TRUE(record.retry_possible);
  EXPECT_EQ(record.actions, (std::vector{ErrorAction::Retry, ErrorAction::CopyDetails}));
}

TEST_F(VulkanBackendErrorTest, SmallestPreviewOutOfDeviceMemoryTwiceGivesABackendRecord) {
  const auto     input = LoadBayerInput();
  VulkanRenderer renderer(ExecutorRole::Interactive);
  vulkan::SetVulkanTestFault(ErrorCategory::OutOfDeviceMemory);
  const auto record = RecordOfFailedRender(renderer, input, PreviewRequest(DecodeRes::EIGHTH));
  EXPECT_EQ(record.category, ErrorCategory::OutOfDeviceMemory) << record.detail;
  EXPECT_EQ(record.scope, ErrorScope::Backend);
  EXPECT_FALSE(record.retry_possible);
}

// A kernel folder without one module: the inventory lists the kernels of the demosaic_lmmse group
// (the Bayer default of Vulkan), and its module file is absent (a package without its shaders).
class VulkanMissingKernelTest : public vulkan::test_support::VulkanContextTestBase {
 protected:
  void SetUp() override {
    VulkanContextTestBase::SetUp();
    const auto build_folder = vulkan::VulkanKernelFolderCandidatesOfThisProcess().build_folder;
    for (const auto& entry : std::filesystem::directory_iterator(build_folder)) {
      const auto extension = entry.path().extension();
      if (extension == ".spv" || extension == std::string(vulkan::kKernelInventorySuffix)) {
        std::filesystem::copy_file(entry.path(), folder_.Path() / entry.path().filename(),
                                   std::filesystem::copy_options::overwrite_existing);
      }
    }
    ASSERT_TRUE(std::filesystem::remove(folder_.Path() / "demosaic_lmmse.spv"));
    auto options           = vulkan::test_support::OptionsOfThisRun();
    options.kernel_folders = vulkan::VulkanKernelFolderCandidates{{}, folder_.Path()};
    vulkan::VulkanContext::Create(options);
  }

  vulkan::test_support::TemporaryFolder folder_{"missing_kernel_module"};
};

TEST_F(VulkanMissingKernelTest, RenderGivesTheKernelMissingBackendRecord) {
  const auto     input = LoadBayerInput();
  VulkanRenderer renderer(ExecutorRole::Interactive);
  const auto record = RecordOfFailedRender(renderer, input, PreviewRequest(DecodeRes::FULL));
  EXPECT_EQ(record.category, ErrorCategory::KernelMissing) << record.detail;
  EXPECT_EQ(record.scope, ErrorScope::Backend);
  EXPECT_NE(record.detail.find("demosaic_lmmse.spv"), std::string::npos) << record.detail;
}

}  // namespace
}  // namespace alcedo
