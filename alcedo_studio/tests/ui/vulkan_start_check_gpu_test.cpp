//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The Vulkan start check (#1302) with alcedo-gpu-check on the GPU of this computer: a pass is
// saved and writes the pipeline cache file; the test switch that makes the child crash, hang, or
// return a wrong image gives a failure and the start override, so the start uses the fallback
// backend.

#include <gtest/gtest.h>

#include <QSettings>
#include <QTemporaryDir>
#include <QtGlobal>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>

#include "ui/editor_rhi/editor_backend_start_override.hpp"
#include "ui/editor_rhi/vulkan_start_check.hpp"
#include "utils/diagnostics/error_record.hpp"

#ifndef ALCEDO_GPU_CHECK_PATH
#error "ALCEDO_GPU_CHECK_PATH must name the alcedo-gpu-check program"
#endif

namespace alcedo::editor_rhi {
namespace {

using namespace std::chrono_literals;

constexpr auto kDriver     = "test driver identity";
constexpr auto kAppVersion = "0.3.8";

class VulkanStartCheckGpuTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(dir_.isValid());
    settings_.emplace(dir_.filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    options_.program = std::filesystem::path(QStringLiteral(ALCEDO_GPU_CHECK_PATH).toStdU16String());
    options_.pipeline_cache_folder =
        std::filesystem::path(dir_.filePath(QStringLiteral("vulkan_pipelines")).toStdU16String());
  }

  void TearDown() override { qunsetenv(kVulkanStartCheckTestFaultVariable); }

  /// A run with the test switch @p fault; expects a failure with the start override.
  auto RunWithFault(const char* fault) -> VulkanStartCheckResult {
    qputenv(kVulkanStartCheckTestFaultVariable, fault);
    const auto result = RunVulkanStartCheck(*settings_, options_, kDriver, kAppVersion);
    qunsetenv(kVulkanStartCheckTestFaultVariable);
    std::printf("%s: %s\n", fault, VulkanStartCheckLogLine(result, kDriver).c_str());
    EXPECT_EQ(result.state, VulkanStartCheckResult::State::Failed) << result.detail;
    const auto stored = ReadVulkanStartOverride(*settings_);
    EXPECT_TRUE(stored.has_value()) << fault;
    if (stored.has_value()) {
      EXPECT_EQ(stored->category, ErrorCategoryToken(ErrorCategory::StartCheckFailed));
      EXPECT_EQ(stored->detail, result.detail);
    }
    EXPECT_FALSE(ReadVulkanStartCheckPass(*settings_).has_value());
    return result;
  }

  QTemporaryDir            dir_;
  std::optional<QSettings> settings_;
  VulkanStartCheckOptions  options_;
};

TEST_F(VulkanStartCheckGpuTest, PassIsSavedAndTheSecondStartRunsNoChild) {
  const auto first = RunVulkanStartCheck(*settings_, options_, kDriver, kAppVersion);
  std::printf("first: %s\n", VulkanStartCheckLogLine(first, kDriver).c_str());
  ASSERT_EQ(first.state, VulkanStartCheckResult::State::Passed) << first.detail;
  EXPECT_FALSE(first.device.empty());
  EXPECT_FALSE(first.driver.empty());
  EXPECT_FALSE(ReadVulkanStartOverride(*settings_).has_value());

  // The check wrote the pipeline cache file of the device for the application start (#1289).
  bool cache_file = false;
  for (const auto& entry : std::filesystem::directory_iterator(options_.pipeline_cache_folder)) {
    cache_file = cache_file || (entry.is_regular_file() && entry.file_size() > 0);
  }
  EXPECT_TRUE(cache_file) << "no pipeline cache file in the folder";

  // The result line itself names the device: the device line before it does not cover a gap.
  const auto run = RunChildProcess(options_.program, {"--vulkan"}, kVulkanStartCheckTimeLimit);
  EXPECT_NE(run.output.find("gpu.start_check.ok=vulkan device=\"" + first.device + "\" driver=\"" +
                            first.driver + "\""),
            std::string::npos)
      << run.output;

  const auto second = RunVulkanStartCheck(*settings_, options_, kDriver, kAppVersion);
  std::printf("second: %s\n", VulkanStartCheckLogLine(second, kDriver).c_str());
  EXPECT_EQ(second.state, VulkanStartCheckResult::State::Saved);
  EXPECT_EQ(second.device, first.device);
  EXPECT_EQ(second.elapsed_ms, 0);
}

TEST_F(VulkanStartCheckGpuTest, CrashOfTheChildFails) {
  const auto result = RunWithFault("crash");
#if defined(_WIN32)
  EXPECT_EQ(result.reason, "the check ended with exception 0xC0000005");
#else
  EXPECT_EQ(result.reason.rfind("the check ended with signal", 0), 0U) << result.reason;
#endif
  EXPECT_NE(result.detail.find("test fault: crash"), std::string::npos) << result.detail;
}

TEST_F(VulkanStartCheckGpuTest, HangOfTheChildFailsAtTheTimeLimit) {
  options_.time_limit = 10s;
  const auto result   = RunWithFault("hang");
  EXPECT_EQ(result.reason, "the check did not end within the time limit of 10.0 s");
  EXPECT_NE(result.detail.find("test fault: hang"), std::string::npos) << result.detail;
}

TEST_F(VulkanStartCheckGpuTest, WrongImageOfTheChildFails) {
  const auto result = RunWithFault("wrong_image");
  EXPECT_EQ(result.reason, "the check ended with exit code 1");
  EXPECT_NE(result.detail.find("wrong mean"), std::string::npos) << result.detail;
}

}  // namespace
}  // namespace alcedo::editor_rhi
