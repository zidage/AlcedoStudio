//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The Vulkan start check in a child process (#1302): the evaluation of a child run, the saved
// pass, a failure that stores nothing (#1409), the removal of the start override of older
// versions, and the child run itself with a shell child. The checks with alcedo-gpu-check on the
// GPU are in VulkanStartCheckGpuTest.

#include "ui/editor_rhi/vulkan_start_check.hpp"

#include <gtest/gtest.h>

#include <QSettings>
#include <QTemporaryDir>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>

#include "ui/editor_rhi/gpu_driver_identity.hpp"
#include "utils/diagnostics/error_record.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace altraw::editor_rhi {
namespace {

using namespace std::chrono_literals;

constexpr auto kDriver     = "NVIDIA GeForce RTX 3080 [10de:2206] 32.0.15.6094";
constexpr auto kNewDriver  = "NVIDIA GeForce RTX 3080 [10de:2206] 32.0.15.6614";
constexpr auto kAppVersion = "0.3.8";

constexpr auto kPassOutput =
    "Vulkan device=NVIDIA GeForce RTX 3080 Laptop GPU driver=566.36.0.0 api=1.4.303 kernels=x\n"
    "gpu.kernels.ok=vulkan kernels=120\n"
    "gpu.start_check.ok=vulkan device=\"NVIDIA GeForce RTX 3080 Laptop GPU\" "
    "driver=\"566.36.0.0\" ms=812\n";

auto Exited(std::uint32_t code, std::string output) -> ChildProcessRun {
  ChildProcessRun run;
  run.end        = ChildProcessRun::End::Exited;
  run.exit_code  = code;
  run.elapsed_ms = 900;
  run.output     = std::move(output);
  return run;
}

auto Evaluate(const ChildProcessRun& run) -> VulkanStartCheckResult {
  return EvaluateVulkanStartCheckRun(run, "alcedo-gpu-check", kVulkanStartCheckTimeLimit);
}

TEST(VulkanStartCheckRunTest, ExitZeroWithTheResultLinePasses) {
  const auto result = Evaluate(Exited(0, kPassOutput));
  EXPECT_EQ(result.state, VulkanStartCheckResult::State::Passed);
  EXPECT_EQ(result.device, "NVIDIA GeForce RTX 3080 Laptop GPU");
  EXPECT_EQ(result.driver, "566.36.0.0");
  EXPECT_EQ(result.elapsed_ms, 900);
  EXPECT_TRUE(result.detail.empty());
}

TEST(VulkanStartCheckRunTest, ExitZeroWithoutTheResultLineFails) {
  const auto result = Evaluate(Exited(0, "Vulkan device=Intel(R) Iris(R) Xe Graphics driver=101.6083 "
                                         "api=1.3.289 kernels=x\n"));
  EXPECT_EQ(result.state, VulkanStartCheckResult::State::Failed);
  EXPECT_EQ(result.reason, "the check ended without its result line");
  // The device line names the GPU of the failure.
  EXPECT_EQ(result.device, "Intel(R) Iris(R) Xe Graphics");
  EXPECT_EQ(result.driver, "101.6083");
}

// The Develop means are a record of the log: a pass with means far from the expected values is a
// pass, and the log line names the means.
TEST(VulkanStartCheckRunTest, DevelopMeansAreLoggedAndDoNotFailThePass) {
  const std::string output =
      std::string("Vulkan device=AMD Radeon RX 580 driver=2.0.279 api=1.3.260 kernels=x\n") +
      "Vulkan develop=lmmse+highlights ramp_mean=0.1,0.2,0.1 expected=0.2,0.27,0.2 nonfinite=3\n" +
      "gpu.start_check.ok=vulkan device=\"AMD Radeon RX 580\" driver=\"2.0.279\" ms=4100\n";
  const auto result = Evaluate(Exited(0, output));
  EXPECT_EQ(result.state, VulkanStartCheckResult::State::Passed);
  EXPECT_EQ(result.develop,
            "lmmse+highlights ramp_mean=0.1,0.2,0.1 expected=0.2,0.27,0.2 nonfinite=3");
  EXPECT_EQ(VulkanStartCheckLogLine(result, kDriver),
            "vulkan.start_check result=passed gpu=\"AMD Radeon RX 580\" driver=\"2.0.279\" "
            "ms=900 develop=\"lmmse+highlights ramp_mean=0.1,0.2,0.1 expected=0.2,0.27,0.2 "
            "nonfinite=3\"");
}

TEST(VulkanStartCheckRunTest, FailedChildGivesTheExitCodeAndTheOutput) {
  const std::string output =
      "GPU kernel verification failed: The Develop of the start check image has no output\n";
  const auto result = Evaluate(Exited(1, output));
  EXPECT_EQ(result.state, VulkanStartCheckResult::State::Failed);
  EXPECT_EQ(result.reason, "the check ended with exit code 1");
  EXPECT_NE(result.detail.find("Vulkan start check failed: the check ended with exit code 1"),
            std::string::npos);
  EXPECT_NE(result.detail.find(output), std::string::npos) << "the detail has the child output";
}

#if defined(_WIN32)
TEST(VulkanStartCheckRunTest, CrashGivesTheExceptionCode) {
  const auto result = Evaluate(Exited(0xC0000005U, "test fault: crash\n"));
  EXPECT_EQ(result.state, VulkanStartCheckResult::State::Failed);
  EXPECT_EQ(result.reason, "the check ended with exception 0xC0000005");
}
#endif

TEST(VulkanStartCheckRunTest, TimeLimitAndSignalAndStartFailureFail) {
  ChildProcessRun hang;
  hang.end        = ChildProcessRun::End::TimeLimit;
  hang.elapsed_ms = 30000;
  EXPECT_EQ(Evaluate(hang).reason, "the check did not end within the time limit of 30.0 s");

  ChildProcessRun signaled;
  signaled.end    = ChildProcessRun::End::Signaled;
  signaled.signal = 11;
  EXPECT_EQ(Evaluate(signaled).reason, "the check ended with signal 11");

  ChildProcessRun missing;
  missing.start_error = "the program is missing: alcedo-gpu-check";
  const auto result   = Evaluate(missing);
  EXPECT_EQ(result.state, VulkanStartCheckResult::State::Failed);
  EXPECT_EQ(result.reason,
            "the check program cannot start: the program is missing: alcedo-gpu-check");
}

TEST(VulkanStartCheckRuleTest, APassHoldsForItsDriverAndApplicationVersion) {
  const VulkanStartCheckPass pass{kDriver, kAppVersion, "RTX 3080", "566.36.0.0", 812};
  EXPECT_TRUE(IsVulkanStartCheckPassSaved(pass, kDriver, kAppVersion));
  EXPECT_FALSE(IsVulkanStartCheckPassSaved(pass, kNewDriver, kAppVersion));
  EXPECT_FALSE(IsVulkanStartCheckPassSaved(pass, kDriver, "0.3.9"));
  EXPECT_FALSE(IsVulkanStartCheckPassSaved(std::nullopt, kDriver, kAppVersion));
}

TEST(VulkanStartCheckRuleTest, LogLineNamesGpuDriverTimeAndResult) {
  auto result = Evaluate(Exited(0, kPassOutput));
  EXPECT_EQ(VulkanStartCheckLogLine(result, kDriver),
            "vulkan.start_check result=passed gpu=\"NVIDIA GeForce RTX 3080 Laptop GPU\" "
            "driver=\"566.36.0.0\" ms=900");
  ChildProcessRun hang;
  hang.end        = ChildProcessRun::End::TimeLimit;
  hang.elapsed_ms = 30001;
  // A child without its device line: the driver identity names the GPU.
  EXPECT_EQ(VulkanStartCheckLogLine(Evaluate(hang), kDriver),
            std::string("vulkan.start_check result=failed gpu=\"") + kDriver +
                "\" driver=\"\" ms=30001 reason=\"the check did not end within the time limit of "
                "30.0 s\"");
}

class VulkanStartCheckSettingsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(dir_.isValid());
    settings_.emplace(dir_.filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
  }

  auto MissingProgram() const -> VulkanStartCheckOptions {
    VulkanStartCheckOptions options;
    options.program = std::filesystem::path(dir_.filePath(QStringLiteral("no-check")).toStdU16String());
    return options;
  }

  QTemporaryDir            dir_;
  std::optional<QSettings> settings_;
};

TEST_F(VulkanStartCheckSettingsTest, PassRoundTripsAndClears) {
  const VulkanStartCheckPass pass{kDriver, kAppVersion, "RTX 3080", "566.36.0.0", 812};
  WriteVulkanStartCheckPass(*settings_, pass);
  const auto stored = ReadVulkanStartCheckPass(*settings_);
  ASSERT_TRUE(stored.has_value());
  EXPECT_EQ(stored->driver_identity, kDriver);
  EXPECT_EQ(stored->app_version, kAppVersion);
  EXPECT_EQ(stored->device, "RTX 3080");
  EXPECT_EQ(stored->driver, "566.36.0.0");
  EXPECT_EQ(stored->elapsed_ms, 812);
  ClearVulkanStartCheckPass(*settings_);
  EXPECT_FALSE(ReadVulkanStartCheckPass(*settings_).has_value());
}

TEST_F(VulkanStartCheckSettingsTest, SavedPassStartsNoChild) {
  WriteVulkanStartCheckPass(*settings_,
                            VulkanStartCheckPass{kDriver, kAppVersion, "RTX 3080", "566.36", 812});
  // The program does not exist: a start that ran a child would fail.
  const auto result = RunVulkanStartCheck(*settings_, MissingProgram(), kDriver, kAppVersion);
  EXPECT_EQ(result.state, VulkanStartCheckResult::State::Saved);
  EXPECT_EQ(result.device, "RTX 3080");
  EXPECT_EQ(result.elapsed_ms, 0);
  EXPECT_TRUE(settings_->allKeys().filter(QStringLiteral("vulkanStartOverride")).isEmpty());
}

// A failure gives the detail of the record start_check_failed, removes the saved pass, and stores
// nothing else (#1409): the next start runs the check again and no start moves to another backend.
TEST_F(VulkanStartCheckSettingsTest, FailureGivesTheRecordAndStoresNoOverride) {
  // A pass of the old driver; the new driver runs the check again.
  WriteVulkanStartCheckPass(*settings_,
                            VulkanStartCheckPass{kDriver, kAppVersion, "RTX 3080", "566.36", 812});
  const auto result = RunVulkanStartCheck(*settings_, MissingProgram(), kNewDriver, kAppVersion);
  ASSERT_EQ(result.state, VulkanStartCheckResult::State::Failed);
  EXPECT_NE(result.reason.find("the program is missing"), std::string::npos) << result.reason;
  EXPECT_FALSE(ReadVulkanStartCheckPass(*settings_).has_value());
  EXPECT_TRUE(settings_->allKeys().isEmpty()) << settings_->allKeys().join(u',').toStdString();

  const ErrorRecord record = MakeErrorRecord(ErrorCategory::StartCheckFailed, result.detail);
  EXPECT_EQ(record.scope, ErrorScope::Backend);
  EXPECT_FALSE(record.retry_possible);
  EXPECT_NE(record.detail.find("Vulkan start check failed: the check program cannot start"),
            std::string::npos)
      << record.detail;

  // The next start with the same values runs the check again.
  const auto again = RunVulkanStartCheck(*settings_, MissingProgram(), kNewDriver, kAppVersion);
  EXPECT_EQ(again.state, VulkanStartCheckResult::State::Failed);
}

// The start removes the start override of an older version (#1300, #1409) and leaves the other
// settings alone.
TEST_F(VulkanStartCheckSettingsTest, StartRemovesTheStartOverrideOfAnOlderVersion) {
  EXPECT_FALSE(RemoveRetiredVulkanStartOverride(*settings_));
  settings_->setValue(QStringLiteral("gpu/vulkanStartOverride/category"),
                      QStringLiteral("device_lost"));
  settings_->setValue(QStringLiteral("gpu/vulkanStartOverride/detail"), QStringLiteral("lost"));
  settings_->setValue(QStringLiteral("gpu/vulkanStartOverride/driverIdentity"),
                      QString::fromLatin1(kDriver));
  settings_->setValue(QStringLiteral("gpu/vulkanStartOverride/appVersion"),
                      QString::fromLatin1(kAppVersion));
  WriteVulkanStartCheckPass(*settings_,
                            VulkanStartCheckPass{kDriver, kAppVersion, "RTX 3080", "566.36", 812});

  EXPECT_TRUE(RemoveRetiredVulkanStartOverride(*settings_));
  EXPECT_TRUE(settings_->allKeys().filter(QStringLiteral("vulkanStartOverride")).isEmpty());
  EXPECT_TRUE(ReadVulkanStartCheckPass(*settings_).has_value());
  EXPECT_FALSE(RemoveRetiredVulkanStartOverride(*settings_));
}

// The start removes the Vulkan session marker of an older version (#1303, #1410) and leaves the
// other settings alone.
TEST_F(VulkanStartCheckSettingsTest, StartRemovesTheSessionKeysOfAnOlderVersion) {
  EXPECT_FALSE(RemoveRetiredVulkanSessionKeys(*settings_));
  settings_->setValue(QStringLiteral("gpu/vulkanSessionMarker/driverIdentity"),
                      QString::fromLatin1(kDriver));
  settings_->setValue(QStringLiteral("gpu/vulkanSessionMarker/appVersion"),
                      QString::fromLatin1(kAppVersion));
  settings_->setValue(QStringLiteral("gpu/vulkanSessionMarker/startedAt"),
                      QStringLiteral("2026-12-01T09:30:00Z"));
  settings_->setValue(QStringLiteral("gpu/vulkanSessionMarker/processId"), 4242);
  WriteVulkanStartCheckPass(*settings_,
                            VulkanStartCheckPass{kDriver, kAppVersion, "RTX 3080", "566.36", 812});

  EXPECT_TRUE(RemoveRetiredVulkanSessionKeys(*settings_));
  EXPECT_TRUE(settings_->allKeys().filter(QStringLiteral("vulkanSessionMarker")).isEmpty());
  EXPECT_TRUE(ReadVulkanStartCheckPass(*settings_).has_value());
  EXPECT_FALSE(RemoveRetiredVulkanSessionKeys(*settings_));
}

// The start removes the backend choice of Settings > Acceleration of an older version (#1417) and
// leaves the other settings alone.
TEST_F(VulkanStartCheckSettingsTest, StartRemovesTheBackendChoiceOfAnOlderVersion) {
  EXPECT_FALSE(RemoveRetiredBackendChoice(*settings_));
  settings_->setValue(QStringLiteral("gpu/acceleratorBackend"), QStringLiteral("opencl"));
  settings_->setValue(QStringLiteral("gpu/acceleratorWarningAcknowledged"), QStringLiteral("w1"));
  WriteVulkanStartCheckPass(*settings_,
                            VulkanStartCheckPass{kDriver, kAppVersion, "RTX 3080", "566.36", 812});

  EXPECT_TRUE(RemoveRetiredBackendChoice(*settings_));
  EXPECT_FALSE(settings_->contains(QStringLiteral("gpu/acceleratorBackend")));
  EXPECT_EQ(settings_->value(QStringLiteral("gpu/acceleratorWarningAcknowledged")).toString(),
            QStringLiteral("w1"));
  EXPECT_TRUE(ReadVulkanStartCheckPass(*settings_).has_value());
  EXPECT_FALSE(RemoveRetiredBackendChoice(*settings_));
}

// ---- The child run with a shell child

#if defined(_WIN32)
auto Shell() -> std::filesystem::path {
  wchar_t folder[MAX_PATH];
  const UINT length = GetSystemDirectoryW(folder, MAX_PATH);
  return std::filesystem::path(std::wstring(folder, length)) / "cmd.exe";
}
auto ShellArguments(const std::string& command) -> std::vector<std::string> {
  return {"/c", command};
}
constexpr auto kHangCommand = "ping -n 60 127.0.0.1 > nul";
#else
auto Shell() -> std::filesystem::path { return "/bin/sh"; }
auto ShellArguments(const std::string& command) -> std::vector<std::string> {
  return {"-c", command};
}
constexpr auto kHangCommand = "sleep 60";
#endif

TEST(ChildProcessRunTest, OutputAndErrorAndExitCodeAreRead) {
  const auto run = RunChildProcess(Shell(), ShellArguments("echo first&& echo second 1>&2&& exit 3"),
                                   20s);
  ASSERT_EQ(run.end, ChildProcessRun::End::Exited) << run.start_error;
  EXPECT_EQ(run.exit_code, 3U);
  const auto first  = run.output.find("first");
  const auto second = run.output.find("second");
  ASSERT_NE(first, std::string::npos) << run.output;
  ASSERT_NE(second, std::string::npos) << run.output;
  EXPECT_LT(first, second) << "the file keeps the order of the writes";
}

TEST(ChildProcessRunTest, ArgumentsWithSpacesAndQuotesArrive) {
#if defined(_WIN32)
  // cmd.exe passes the rest of its command line on: the quoting of the argument reaches it.
  const auto run = RunChildProcess(Shell(), {"/c", "echo", "a b"}, 20s);
  ASSERT_EQ(run.end, ChildProcessRun::End::Exited) << run.start_error;
  EXPECT_NE(run.output.find("\"a b\""), std::string::npos) << run.output;
#else
  const auto run = RunChildProcess(Shell(), {"-c", "printf '%s|' \"$0\" \"$1\"", "a b", "c\"d"}, 20s);
  ASSERT_EQ(run.end, ChildProcessRun::End::Exited) << run.start_error;
  EXPECT_EQ(run.output, "a b|c\"d|");
#endif
}

TEST(ChildProcessRunTest, ChildAtTheTimeLimitIsStopped) {
  const auto started = std::chrono::steady_clock::now();
  const auto run     = RunChildProcess(Shell(), ShellArguments(kHangCommand), 1500ms);
  const auto elapsed = std::chrono::steady_clock::now() - started;
  EXPECT_EQ(run.end, ChildProcessRun::End::TimeLimit);
  EXPECT_GE(run.elapsed_ms, 1500);
  EXPECT_LT(elapsed, 15s) << "the stop does not wait for the child";
}

TEST(ChildProcessRunTest, MissingProgramDoesNotStart) {
  const auto run = RunChildProcess(std::filesystem::path("no-such-dir") / "no-such-program", {},
                                   5s);
  EXPECT_EQ(run.end, ChildProcessRun::End::NotStarted);
  EXPECT_FALSE(run.start_error.empty());
}

}  // namespace
}  // namespace altraw::editor_rhi
