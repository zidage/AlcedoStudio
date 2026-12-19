//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class QSettings;

namespace altraw::editor_rhi {

// The Vulkan start check (#1302). Before the first Vulkan start, the start runs
// `alcedo-gpu-check --vulkan` in a child process: it creates the device, compiles each pipeline,
// renders the built-in Bayer image through the Develop pass, and writes the pipeline cache file
// (#1289). The values of the render go to the log only: no tolerance ends a start. A crash of the
// child, the time limit, or an error of the child ends the start with the error record
// start_check_failed (#1409): the GUI start shows the start failure dialog and exits with a
// nonzero code, and the headless host returns the record to its caller.
//
// The child has no window: a fault of the driver in the swapchain of the window of the
// application (#1482) is after the check.
//
// A passed check is saved per GPU driver identity (CurrentGpuDriverIdentity: the GPU names and
// their driver versions) and application version under gpu/vulkanStartCheck/; a start with the
// same two values starts no child. A failed check saves nothing, so the next start runs the check
// again.

// The time limit of the child: it must hold for a slow integrated GPU with a cold driver cache.
// Intel Iris Xe (driver 101.7092) took 31.5 s for the kernels of v0.3.9 with part of the driver
// cache warm (#1614).
inline constexpr std::chrono::milliseconds kVulkanStartCheckTimeLimit{60000};

// The test switch of the child: crash or hang (alcedo-gpu-check reads it).
inline constexpr const char* kVulkanStartCheckTestFaultVariable =
    "ALCEDO_VULKAN_START_CHECK_TEST_FAULT";

// The end of one child process.
struct ChildProcessRun {
  enum class End {
    Exited,      // the process ended; exit_code (Windows: an exception code after a crash)
    Signaled,    // POSIX: a signal ended the process; signal
    TimeLimit,   // the process was stopped at the time limit
    NotStarted,  // the process could not start; start_error
  };
  End           end        = End::NotStarted;
  std::uint32_t exit_code  = 0;
  int           signal     = 0;
  std::int64_t  elapsed_ms = 0;
  // The standard output and the standard error of the process, in the order of the writes; the
  // last kChildOutputLimit bytes.
  std::string   output;
  std::string   start_error;
};

inline constexpr std::size_t kChildOutputLimit = 16 * 1024;

// Runs @p program with @p arguments without a window and waits for its end, at most
// @p time_limit; a process at the time limit is stopped. On Windows a job object ends the child
// when this process ends.
[[nodiscard]] auto RunChildProcess(const std::filesystem::path&    program,
                                   const std::vector<std::string>& arguments,
                                   std::chrono::milliseconds time_limit) -> ChildProcessRun;

// The saved passed check.
struct VulkanStartCheckPass {
  std::string  driver_identity;
  std::string  app_version;
  // The Vulkan device and its driver version, as the check printed them.
  std::string  device;
  std::string  driver;
  std::int64_t elapsed_ms = 0;
};

[[nodiscard]] auto ReadVulkanStartCheckPass(QSettings& settings)
    -> std::optional<VulkanStartCheckPass>;
void WriteVulkanStartCheckPass(QSettings& settings, const VulkanStartCheckPass& value);
void ClearVulkanStartCheckPass(QSettings& settings);

// True when @p stored is a pass for @p driver_identity and @p app_version: the start runs no child.
[[nodiscard]] auto IsVulkanStartCheckPassSaved(const std::optional<VulkanStartCheckPass>& stored,
                                               std::string_view driver_identity,
                                               std::string_view app_version) -> bool;

struct VulkanStartCheckResult {
  enum class State {
    Saved,   // a saved pass: no child
    Passed,  // the child passed
    Failed,  // the child crashed, reached the time limit, or failed a test
  };
  State        state = State::Failed;
  // The Vulkan device and its driver version; empty when the child did not print them.
  std::string  device;
  std::string  driver;
  std::int64_t elapsed_ms = 0;
  // Passed: the measured and the expected means of the Develop render of the child (the text after
  // `Vulkan develop=`); empty when the child did not print them.
  std::string  develop;
  // Failed: the reason and the output of the child, the detail of the error record.
  std::string  detail;
  // A one-line reason of a failure, for the log line.
  std::string  reason;
};

// The result of the child run @p run of @p program with the time limit @p time_limit: Passed when
// the child exited with 0 and printed its `gpu.start_check.ok=vulkan` line.
[[nodiscard]] auto EvaluateVulkanStartCheckRun(const ChildProcessRun&       run,
                                               const std::filesystem::path& program,
                                               std::chrono::milliseconds time_limit)
    -> VulkanStartCheckResult;

struct VulkanStartCheckOptions {
  // alcedo-gpu-check next to the executable of this process (VulkanStartCheckProgram()).
  std::filesystem::path     program;
  // The pipeline cache folder of the application (VulkanPipelineCacheFolder()); empty for none.
  std::filesystem::path     pipeline_cache_folder;
  std::chrono::milliseconds time_limit = kVulkanStartCheckTimeLimit;
};

// The folder of the Vulkan pipeline cache file (#1289): `vulkan_pipelines` in the cache location
// of the application. Empty when Qt has no cache location.
// @pre main() has set the organization name, the organization domain, and the application name.
[[nodiscard]] auto VulkanPipelineCacheFolder() -> std::filesystem::path;

// alcedo-gpu-check in the folder of the executable of this process.
[[nodiscard]] auto VulkanStartCheckProgram() -> std::filesystem::path;

// Runs the check unless @p settings has a pass for @p driver_identity and @p app_version. A pass is
// saved; a failure removes a saved pass and writes nothing else. The caller reports the record
// start_check_failed with the detail of the result.
[[nodiscard]] auto RunVulkanStartCheck(QSettings& settings, const VulkanStartCheckOptions& options,
                                       const std::string& driver_identity,
                                       const std::string& app_version) -> VulkanStartCheckResult;

// RunVulkanStartCheck with VulkanStartCheckProgram(), VulkanPipelineCacheFolder(),
// kVulkanStartCheckTimeLimit, CurrentGpuDriverIdentity(), and CurrentApplicationVersion().
[[nodiscard]] auto RunVulkanStartCheckForStart(QSettings& settings) -> VulkanStartCheckResult;

// `vulkan.start_check result=<saved|passed|failed> gpu="<device>" driver="<version>" ms=<time>`,
// with `develop="<means>"` after a pass that printed them and `reason="<reason>"` after a failure.
// A child that did not print its device gives the driver identity as the GPU.
[[nodiscard]] auto VulkanStartCheckLogLine(const VulkanStartCheckResult& result,
                                           std::string_view driver_identity) -> std::string;

}  // namespace altraw::editor_rhi
