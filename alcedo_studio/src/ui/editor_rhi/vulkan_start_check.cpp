//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/vulkan_start_check.hpp"

#include <QSettings>
#include <QStandardPaths>
#include <QString>

#include <cstdio>
#include <string>

#include "ui/editor_rhi/editor_backend_start_override.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <thread>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
extern char** environ;
#endif

namespace alcedo::editor_rhi {
namespace {

constexpr auto kGroup             = "gpu/vulkanStartCheck";
constexpr auto kDriverIdentityKey = "gpu/vulkanStartCheck/driverIdentity";
constexpr auto kAppVersionKey     = "gpu/vulkanStartCheck/appVersion";
constexpr auto kDeviceKey         = "gpu/vulkanStartCheck/device";
constexpr auto kDriverKey         = "gpu/vulkanStartCheck/driver";
constexpr auto kElapsedKey        = "gpu/vulkanStartCheck/elapsedMs";

constexpr std::string_view kPassLinePrefix = "gpu.start_check.ok=vulkan";
constexpr std::string_view kDeviceLinePrefix = "Vulkan device=";

auto ReadString(QSettings& settings, const char* key) -> std::string {
  return settings.value(QLatin1String(key)).toString().toStdString();
}

// The value of `name="value"` in @p line; empty when absent.
auto QuotedField(std::string_view line, std::string_view name) -> std::string {
  const std::string key = std::string(name) + "=\"";
  const auto        begin = line.find(key);
  if (begin == std::string_view::npos) {
    return {};
  }
  const auto value_begin = begin + key.size();
  const auto end         = line.find('"', value_begin);
  if (end == std::string_view::npos) {
    return {};
  }
  return std::string(line.substr(value_begin, end - value_begin));
}

// The lines of @p text, without line ends.
auto Lines(std::string_view text) -> std::vector<std::string_view> {
  std::vector<std::string_view> lines;
  std::size_t                   begin = 0;
  while (begin < text.size()) {
    auto end = text.find('\n', begin);
    if (end == std::string_view::npos) {
      end = text.size();
    }
    auto line = text.substr(begin, end - begin);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    lines.push_back(line);
    begin = end + 1;
  }
  return lines;
}

// The device and the driver of the `Vulkan device=<name> driver=<version> api=...` line.
void ReadDeviceLine(std::string_view output, std::string& device, std::string& driver) {
  for (const auto line : Lines(output)) {
    if (line.rfind(kDeviceLinePrefix, 0) != 0) {
      continue;
    }
    const auto rest       = line.substr(kDeviceLinePrefix.size());
    const auto driver_pos = rest.find(" driver=");
    if (driver_pos == std::string_view::npos) {
      continue;
    }
    device               = std::string(rest.substr(0, driver_pos));
    const auto value     = rest.substr(driver_pos + 8);
    driver               = std::string(value.substr(0, value.find(' ')));
  }
}

auto FormatSeconds(std::int64_t ms) -> std::string {
  char text[32];
  std::snprintf(text, sizeof(text), "%.1f s", static_cast<double>(ms) / 1000.0);
  return text;
}

auto FormatExitCode(std::uint32_t code) -> std::string {
  char text[32];
#if defined(_WIN32)
  // An NTSTATUS error code (0xC0000005 an access violation) is the exit code of a crash.
  if ((code & 0xC0000000U) == 0xC0000000U) {
    std::snprintf(text, sizeof(text), "exception 0x%08X", code);
    return text;
  }
#endif
  std::snprintf(text, sizeof(text), "exit code %u", code);
  return text;
}

#if defined(_WIN32)
// One argument of a command line in the form that CommandLineToArgvW and the C runtime read.
auto QuoteWindowsArgument(const std::wstring& argument) -> std::wstring {
  if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
    return argument;
  }
  std::wstring quoted = L"\"";
  for (auto it = argument.begin();; ++it) {
    std::size_t backslashes = 0;
    while (it != argument.end() && *it == L'\\') {
      ++it;
      ++backslashes;
    }
    if (it == argument.end()) {
      quoted.append(backslashes * 2, L'\\');
      break;
    }
    if (*it == L'"') {
      quoted.append(backslashes * 2 + 1, L'\\');
    } else {
      quoted.append(backslashes, L'\\');
    }
    quoted.push_back(*it);
  }
  quoted.push_back(L'"');
  return quoted;
}

auto LastErrorText(const char* operation) -> std::string {
  return std::string(operation) + " failed: Windows error " + std::to_string(GetLastError());
}

// Reads the whole file of @p handle from its start.
auto ReadFromStart(HANDLE handle) -> std::string {
  LARGE_INTEGER zero{};
  if (!SetFilePointerEx(handle, zero, nullptr, FILE_BEGIN)) {
    return {};
  }
  std::string output;
  char        buffer[4096];
  DWORD       read = 0;
  while (ReadFile(handle, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
    output.append(buffer, read);
  }
  return output;
}
#endif

}  // namespace

auto RunChildProcess(const std::filesystem::path& program, const std::vector<std::string>& arguments,
                     std::chrono::milliseconds time_limit) -> ChildProcessRun {
  ChildProcessRun run;
  const auto      started = std::chrono::steady_clock::now();
  const auto      elapsed = [&started] {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                 started)
        .count();
  };
#if defined(_WIN32)
  // The output file: one inheritable handle for the standard output and the standard error, so the
  // file keeps the order of the writes. The file is removed when the last handle closes.
  wchar_t temp_folder[MAX_PATH + 1];
  wchar_t temp_file[MAX_PATH + 1];
  if (GetTempPathW(MAX_PATH + 1, temp_folder) == 0 ||
      GetTempFileNameW(temp_folder, L"avk", 0, temp_file) == 0) {
    run.start_error = LastErrorText("GetTempFileNameW");
    return run;
  }
  SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  HANDLE              output = CreateFileW(
      temp_file, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
      &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  if (output == INVALID_HANDLE_VALUE) {
    run.start_error = LastErrorText("CreateFileW");
    return run;
  }

  // Only the output handle is inherited.
  SIZE_T attribute_bytes = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_bytes);
  std::vector<unsigned char> attribute_storage(attribute_bytes);
  auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_storage.data());
  HANDLE inherited[] = {output};
  if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attribute_bytes) ||
      !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                                 sizeof(inherited), nullptr, nullptr)) {
    run.start_error = LastErrorText("UpdateProcThreadAttribute");
    CloseHandle(output);
    return run;
  }

  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb         = sizeof(startup);
  startup.StartupInfo.dwFlags    = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput  = nullptr;
  startup.StartupInfo.hStdOutput = output;
  startup.StartupInfo.hStdError  = output;
  startup.lpAttributeList        = attributes;

  std::wstring command_line = QuoteWindowsArgument(program.wstring());
  for (const std::string& argument : arguments) {
    command_line += L' ';
    command_line += QuoteWindowsArgument(QString::fromStdString(argument).toStdWString());
  }

  // The job ends the child when this process ends, also at a crash of this process.
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (job != nullptr) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
  }

  PROCESS_INFORMATION process{};
  const BOOL          created = CreateProcessW(
      program.c_str(), command_line.data(), nullptr, nullptr, TRUE,
      CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
      &startup.StartupInfo, &process);
  DeleteProcThreadAttributeList(attributes);
  if (!created) {
    run.start_error = LastErrorText("CreateProcessW");
    if (job != nullptr) {
      CloseHandle(job);
    }
    CloseHandle(output);
    return run;
  }
  if (job != nullptr) {
    AssignProcessToJobObject(job, process.hProcess);
  }
  ResumeThread(process.hThread);
  CloseHandle(process.hThread);

  const DWORD wait = WaitForSingleObject(process.hProcess, static_cast<DWORD>(time_limit.count()));
  if (wait == WAIT_OBJECT_0) {
    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    run.end       = ChildProcessRun::End::Exited;
    run.exit_code = code;
  } else {
    TerminateProcess(process.hProcess, 1);
    WaitForSingleObject(process.hProcess, 5000);
    run.end = ChildProcessRun::End::TimeLimit;
  }
  run.elapsed_ms = elapsed();
  CloseHandle(process.hProcess);
  if (job != nullptr) {
    CloseHandle(job);
  }
  run.output = ReadFromStart(output);
  CloseHandle(output);
#else
  // The output file: removed from its folder at once; the open descriptors keep it.
  std::string temp = (std::filesystem::temp_directory_path() / "alcedo-vulkan-check-XXXXXX").string();
  const int   output = mkstemp(temp.data());
  if (output < 0) {
    run.start_error = std::string("mkstemp failed: ") + std::strerror(errno);
    return run;
  }
  unlink(temp.c_str());

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_adddup2(&actions, output, 1);
  posix_spawn_file_actions_adddup2(&actions, output, 2);
  std::vector<std::string> argument_storage;
  argument_storage.push_back(program.string());
  argument_storage.insert(argument_storage.end(), arguments.begin(), arguments.end());
  std::vector<char*> argv;
  for (std::string& argument : argument_storage) {
    argv.push_back(argument.data());
  }
  argv.push_back(nullptr);
  pid_t     pid    = 0;
  const int result = posix_spawn(&pid, argument_storage.front().c_str(), &actions, nullptr,
                                 argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  if (result != 0) {
    run.start_error = std::string("posix_spawn failed: ") + std::strerror(result);
    close(output);
    return run;
  }

  int  status = 0;
  bool ended  = false;
  while (!ended) {
    const pid_t waited = waitpid(pid, &status, WNOHANG);
    if (waited == pid) {
      ended = true;
      break;
    }
    if (waited < 0 && errno != EINTR) {
      break;
    }
    if (elapsed() >= time_limit.count()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  if (!ended) {
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    run.end = ChildProcessRun::End::TimeLimit;
  } else if (WIFSIGNALED(status)) {
    run.end    = ChildProcessRun::End::Signaled;
    run.signal = WTERMSIG(status);
  } else {
    run.end       = ChildProcessRun::End::Exited;
    run.exit_code = static_cast<std::uint32_t>(WEXITSTATUS(status));
  }
  run.elapsed_ms = elapsed();
  lseek(output, 0, SEEK_SET);
  char    buffer[4096];
  ssize_t read_bytes = 0;
  while ((read_bytes = read(output, buffer, sizeof(buffer))) > 0) {
    run.output.append(buffer, static_cast<std::size_t>(read_bytes));
  }
  close(output);
#endif
  if (run.output.size() > kChildOutputLimit) {
    run.output.erase(0, run.output.size() - kChildOutputLimit);
  }
  return run;
}

auto ReadVulkanStartCheckPass(QSettings& settings) -> std::optional<VulkanStartCheckPass> {
  VulkanStartCheckPass value;
  value.driver_identity = ReadString(settings, kDriverIdentityKey);
  value.app_version     = ReadString(settings, kAppVersionKey);
  if (value.app_version.empty()) {
    return std::nullopt;
  }
  value.device     = ReadString(settings, kDeviceKey);
  value.driver     = ReadString(settings, kDriverKey);
  value.elapsed_ms = settings.value(QLatin1String(kElapsedKey)).toLongLong();
  return value;
}

void WriteVulkanStartCheckPass(QSettings& settings, const VulkanStartCheckPass& value) {
  settings.setValue(QLatin1String(kDriverIdentityKey),
                    QString::fromStdString(value.driver_identity));
  settings.setValue(QLatin1String(kAppVersionKey), QString::fromStdString(value.app_version));
  settings.setValue(QLatin1String(kDeviceKey), QString::fromStdString(value.device));
  settings.setValue(QLatin1String(kDriverKey), QString::fromStdString(value.driver));
  settings.setValue(QLatin1String(kElapsedKey), static_cast<qlonglong>(value.elapsed_ms));
  settings.sync();
}

void ClearVulkanStartCheckPass(QSettings& settings) {
  settings.remove(QLatin1String(kGroup));
  settings.sync();
}

auto IsVulkanStartCheckPassSaved(const std::optional<VulkanStartCheckPass>& stored,
                                 std::string_view driver_identity, std::string_view app_version)
    -> bool {
  return stored.has_value() && stored->driver_identity == driver_identity &&
         stored->app_version == app_version;
}

auto VulkanStartCheckApplies(const EditorBackendStartChoice& choice) -> bool {
  return choice.backend == EditorBackend::Vulkan && choice.vulkan_fallback.has_value();
}

auto EvaluateVulkanStartCheckRun(const ChildProcessRun& run, const std::filesystem::path& program,
                                 std::chrono::milliseconds time_limit) -> VulkanStartCheckResult {
  VulkanStartCheckResult result;
  result.elapsed_ms = run.elapsed_ms;
  ReadDeviceLine(run.output, result.device, result.driver);
  std::string_view pass_line;
  for (const auto line : Lines(run.output)) {
    if (line.rfind(kPassLinePrefix, 0) == 0) {
      pass_line = line;
    }
  }

  switch (run.end) {
    case ChildProcessRun::End::NotStarted:
      result.reason = "the check program cannot start: " + run.start_error;
      break;
    case ChildProcessRun::End::TimeLimit:
      result.reason =
          "the check did not end within the time limit of " + FormatSeconds(time_limit.count());
      break;
    case ChildProcessRun::End::Signaled:
      result.reason = "the check ended with signal " + std::to_string(run.signal);
      break;
    case ChildProcessRun::End::Exited:
      if (run.exit_code != 0) {
        result.reason = "the check ended with " + FormatExitCode(run.exit_code);
      } else if (pass_line.empty()) {
        result.reason = "the check ended without its result line";
      }
      break;
  }
  if (result.reason.empty()) {
    result.state = VulkanStartCheckResult::State::Passed;
    if (const std::string device = QuotedField(pass_line, "device"); !device.empty()) {
      result.device = device;
    }
    if (const std::string driver = QuotedField(pass_line, "driver"); !driver.empty()) {
      result.driver = driver;
    }
    return result;
  }
  result.state  = VulkanStartCheckResult::State::Failed;
  result.detail = "Vulkan start check failed: " + result.reason + " (" + program.string() +
                  " --vulkan, " + FormatSeconds(run.elapsed_ms) + ")";
  if (!run.output.empty()) {
    result.detail += "\n\n" + run.output;
  }
  return result;
}

auto VulkanPipelineCacheFolder() -> std::filesystem::path {
  const QString cache_folder = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
  if (cache_folder.isEmpty()) {
    return {};
  }
  return std::filesystem::path(cache_folder.toStdU16String()) / "vulkan_pipelines";
}

auto VulkanStartCheckProgram() -> std::filesystem::path {
  std::filesystem::path executable;
#if defined(_WIN32)
  std::wstring buffer(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length =
        GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0) {
      return {};
    }
    if (length < buffer.size()) {
      buffer.resize(length);
      break;
    }
    buffer.resize(buffer.size() * 2);
  }
  executable = buffer;
#elif defined(__APPLE__)
  std::uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string buffer(size, '\0');
  if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
    return {};
  }
  executable = std::filesystem::path(buffer.c_str());
#else
  std::error_code error;
  executable = std::filesystem::read_symlink("/proc/self/exe", error);
  if (error) {
    return {};
  }
#endif
#if defined(_WIN32)
  return executable.parent_path() / "alcedo-gpu-check.exe";
#else
  return executable.parent_path() / "alcedo-gpu-check";
#endif
}

auto RunVulkanStartCheck(QSettings& settings, const VulkanStartCheckOptions& options,
                         const std::string& driver_identity, const std::string& app_version)
    -> VulkanStartCheckResult {
  if (const auto stored = ReadVulkanStartCheckPass(settings);
      IsVulkanStartCheckPassSaved(stored, driver_identity, app_version)) {
    VulkanStartCheckResult result;
    result.state      = VulkanStartCheckResult::State::Saved;
    result.device     = stored->device;
    result.driver     = stored->driver;
    result.elapsed_ms = 0;
    return result;
  }

  std::vector<std::string> arguments = {"--vulkan"};
  if (!options.pipeline_cache_folder.empty()) {
    arguments.push_back("--pipeline-cache-folder");
    arguments.push_back(QString::fromStdU16String(options.pipeline_cache_folder.u16string())
                            .toStdString());
  }
  ChildProcessRun run;
  std::error_code exists_error;
  if (options.program.empty() || !std::filesystem::exists(options.program, exists_error)) {
    run.start_error = "the program is missing: " + options.program.string();
  } else {
    run = RunChildProcess(options.program, arguments, options.time_limit);
  }
  VulkanStartCheckResult result = EvaluateVulkanStartCheckRun(run, options.program,
                                                              options.time_limit);
  if (result.state == VulkanStartCheckResult::State::Passed) {
    VulkanStartCheckPass pass;
    pass.driver_identity = driver_identity;
    pass.app_version     = app_version;
    pass.device          = result.device;
    pass.driver          = result.driver;
    pass.elapsed_ms      = result.elapsed_ms;
    WriteVulkanStartCheckPass(settings, pass);
  } else {
    ClearVulkanStartCheckPass(settings);
    VulkanStartOverride value;
    value.category        = "start_check_failed";
    value.detail          = result.detail;
    value.driver_identity = driver_identity;
    value.app_version     = app_version;
    WriteVulkanStartOverride(settings, value);
  }
  return result;
}

auto RunVulkanStartCheckForStart(QSettings& settings) -> VulkanStartCheckResult {
  VulkanStartCheckOptions options;
  options.program               = VulkanStartCheckProgram();
  options.pipeline_cache_folder = VulkanPipelineCacheFolder();
  return RunVulkanStartCheck(settings, options, CurrentGpuDriverIdentity(),
                             CurrentApplicationVersion());
}

auto VulkanStartCheckLogLine(const VulkanStartCheckResult& result,
                             std::string_view               driver_identity) -> std::string {
  const char* state = "failed";
  switch (result.state) {
    case VulkanStartCheckResult::State::Saved:
      state = "saved";
      break;
    case VulkanStartCheckResult::State::Passed:
      state = "passed";
      break;
    case VulkanStartCheckResult::State::Failed:
      state = "failed";
      break;
  }
  std::string line = std::string("vulkan.start_check result=") + state + " gpu=\"" +
                     (result.device.empty() ? std::string(driver_identity) : result.device) +
                     "\" driver=\"" + result.driver + "\" ms=" + std::to_string(result.elapsed_ms);
  if (result.state == VulkanStartCheckResult::State::Failed) {
    line += " reason=\"" + result.reason + "\"";
  }
  return line;
}

}  // namespace alcedo::editor_rhi
