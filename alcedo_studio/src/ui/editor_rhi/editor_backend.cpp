//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/editor_backend.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <mutex>
#include <utility>

namespace alcedo::editor_rhi {
namespace {

std::atomic<int> g_active_backend{-1};

auto VulkanFallbackMutex() -> std::mutex& {
  static std::mutex mutex;
  return mutex;
}

auto VulkanFallbackReasonStorage() -> std::string& {
  static std::string reason;
  return reason;
}

std::atomic<bool> g_editor_photo_opened{false};

struct EditorFrameShownState {
  std::mutex            mutex;
  std::function<void()> handler;
};

auto FrameShownState() -> EditorFrameShownState& {
  static EditorFrameShownState state;
  return state;
}

auto ToLowerAscii(std::string_view in) -> std::string {
  std::string out;
  out.reserve(in.size());
  for (char c : in) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  return out;
}

auto FindArgValue(int argc, char** argv, std::string_view option_name)
    -> std::optional<std::string_view> {
  const std::string opt_eq = std::string(option_name) + "=";
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i] ? argv[i] : "");
    if (arg == option_name) {
      if (i + 1 < argc && argv[i + 1]) {
        return std::string_view(argv[i + 1]);
      }
      return std::nullopt;
    }
    if (arg.rfind(opt_eq, 0) == 0) {
      return arg.substr(opt_eq.size());
    }
  }
  return std::nullopt;
}

}  // namespace

auto ParseEditorBackendToken(std::string_view token) -> std::optional<EditorBackend> {
  const std::string lower = ToLowerAscii(token);
  if (lower == "cuda") {
    return EditorBackend::Cuda;
  }
  if (lower == "opencl") {
    return EditorBackend::OpenCl;
  }
  if (lower == "metal") {
    return EditorBackend::Metal;
  }
  if (lower == "vulkan") {
    return EditorBackend::Vulkan;
  }
  return std::nullopt;
}

auto ParseEditorBackendArgs(int argc, char** argv) -> EditorBackendParseResult {
  EditorBackendParseResult result;
  const auto               value = FindArgValue(argc, argv, "--editor-backend");
  if (!value.has_value()) {
    return result;
  }
  result.present = true;
  if (value->empty()) {
    result.error = "empty --editor-backend value";
    return result;
  }
  result.backend = ParseEditorBackendToken(*value);
  if (!result.backend.has_value()) {
    result.error = "invalid --editor-backend value \"" + std::string(*value) +
                   "\"; expected cuda, opencl, metal, or vulkan";
  }
  return result;
}

auto ToString(EditorBackend backend) -> const char* {
  switch (backend) {
    case EditorBackend::Cuda:
      return "cuda";
    case EditorBackend::OpenCl:
      return "opencl";
    case EditorBackend::Metal:
      return "metal";
    case EditorBackend::Vulkan:
      return "vulkan";
  }
  return "unknown";
}

auto QtGraphicsApiName(EditorBackend backend) -> const char* {
  switch (backend) {
    case EditorBackend::Cuda:
      return "Direct3D11";
    case EditorBackend::OpenCl:
      return "OpenGL";
    case EditorBackend::Metal:
      return "Metal";
    case EditorBackend::Vulkan:
#if defined(__APPLE__)
      // Qt Quick displays the frames of the Vulkan pipeline with Metal (#1036, phase VK24).
      return "Metal";
#else
      return "Vulkan";
#endif
  }
  return "unknown";
}

auto IsBackendSupportedOnThisPlatform(EditorBackend backend) -> bool {
#if defined(_WIN32)
  return backend == EditorBackend::Cuda || backend == EditorBackend::OpenCl ||
         backend == EditorBackend::Vulkan;
#elif defined(__linux__)
  // Vulkan on Linux: Qt Quick on Vulkan, as on Windows (#1036).
  return backend == EditorBackend::OpenCl || backend == EditorBackend::Vulkan;
#elif defined(__APPLE__)
  // Vulkan on macOS through MoltenVK (user decision 2026-11-30, #1036 phase VK24).
  return backend == EditorBackend::Metal || backend == EditorBackend::Vulkan;
#else
  (void)backend;
  return false;
#endif
}

auto IsBackendAvailableInThisBuild(EditorBackend backend) -> bool {
  if (!IsBackendSupportedOnThisPlatform(backend)) {
    return false;
  }
  switch (backend) {
    case EditorBackend::Cuda:
#if defined(HAVE_CUDA)
      return true;
#else
      return false;
#endif
    case EditorBackend::OpenCl:
#if defined(HAVE_OPENCL)
      return true;
#else
      return false;
#endif
    case EditorBackend::Metal:
#if defined(HAVE_METAL)
      return true;
#else
      return false;
#endif
    case EditorBackend::Vulkan:
#if defined(HAVE_VULKAN)
      return true;
#else
      return false;
#endif
  }
  return false;
}

auto DefaultEditorBackendForPlatform() -> std::optional<EditorBackend> {
  // Routing follows the user's explicit selection (CLI > QSettings). This
  // default only applies before any selection exists. Windows uses Vulkan from VK19 (user
  // decision 2026-11-29, #1036); macOS uses Vulkan through MoltenVK from ALDRT phase AL4 (user
  // decision D1 of 2026-12-03: ALDRT has no Metal kernel); Linux uses Vulkan when built, else
  // OpenCL.
#if defined(_WIN32)
#if defined(HAVE_VULKAN)
  return EditorBackend::Vulkan;
#elif defined(HAVE_OPENCL)
  return EditorBackend::OpenCl;
#elif defined(HAVE_CUDA)
  return EditorBackend::Cuda;
#else
  return std::nullopt;
#endif
#elif defined(__APPLE__)
#if defined(HAVE_VULKAN)
  return EditorBackend::Vulkan;
#elif defined(HAVE_METAL)
  return EditorBackend::Metal;
#else
  return std::nullopt;
#endif
#elif defined(__linux__)
#if defined(HAVE_VULKAN)
  return EditorBackend::Vulkan;
#elif defined(HAVE_OPENCL)
  return EditorBackend::OpenCl;
#else
  return std::nullopt;
#endif
#else
  return std::nullopt;
#endif
}

auto VulkanStartsEverySession() -> bool {
  // macOS too from ALDRT phase AL4 (decision D1): a saved Metal choice is the fallback only, since
  // a document with ALDRT, the default method, does not render on Metal.
  return IsBackendAvailableInThisBuild(EditorBackend::Vulkan);
}

auto VulkanFallbackBackend(std::optional<EditorBackend> saved) -> std::optional<EditorBackend> {
#if defined(__APPLE__)
  // A macOS Vulkan start that cannot start uses Metal (VK24, ALDRT phase AL4).
  (void)saved;
  if (IsBackendAvailableInThisBuild(EditorBackend::Metal)) {
    return EditorBackend::Metal;
  }
  return std::nullopt;
#else
  // The saved CUDA or OpenCL choice is the fallback (#1284); a saved Vulkan choice or no saved
  // value falls back to OpenCL.
  if (saved.has_value() && (*saved == EditorBackend::Cuda || *saved == EditorBackend::OpenCl) &&
      IsBackendAvailableInThisBuild(*saved)) {
    return saved;
  }
  for (const EditorBackend candidate : {EditorBackend::OpenCl, EditorBackend::Cuda}) {
    if (IsBackendAvailableInThisBuild(candidate)) {
      return candidate;
    }
  }
  return std::nullopt;
#endif
}

auto ChooseEditorBackendForStart(std::optional<EditorBackend> command_line,
                                 std::optional<EditorBackend> saved, bool vulkan_start_override)
    -> std::optional<EditorBackendStartChoice> {
  if (command_line.has_value()) {
    return EditorBackendStartChoice{*command_line, EditorBackendSource::CommandLine, std::nullopt};
  }
  EditorBackendStartChoice choice{};
  if (VulkanStartsEverySession()) {
    choice.backend = EditorBackend::Vulkan;
    choice.source  = EditorBackendSource::Default;
  } else if (saved.has_value()) {
    choice.backend = *saved;
    choice.source  = EditorBackendSource::Settings;
  } else if (const auto def = DefaultEditorBackendForPlatform()) {
    choice.backend = *def;
    choice.source  = EditorBackendSource::Default;
  } else {
    return std::nullopt;
  }
  if (choice.backend == EditorBackend::Vulkan) {
    choice.vulkan_fallback = VulkanFallbackBackend(saved);
    // "Use <backend> and Restart" (#1300): the fallback backend is the backend of the start.
    if (vulkan_start_override && choice.vulkan_fallback.has_value()) {
      choice.backend         = *choice.vulkan_fallback;
      choice.source          = EditorBackendSource::StartOverride;
      choice.vulkan_fallback = std::nullopt;
    }
  }
  return choice;
}

auto OtherFallbackBackend(EditorBackend fallback) -> std::optional<EditorBackend> {
#if defined(__APPLE__)
  (void)fallback;
  return std::nullopt;
#else
  std::optional<EditorBackend> other;
  if (fallback == EditorBackend::Cuda) {
    other = EditorBackend::OpenCl;
  } else if (fallback == EditorBackend::OpenCl) {
    other = EditorBackend::Cuda;
  }
  if (other.has_value() && !IsBackendAvailableInThisBuild(*other)) {
    return std::nullopt;
  }
  return other;
#endif
}

auto EditorBackendStartCandidates(const EditorBackendStartChoice& choice)
    -> std::vector<EditorBackend> {
  std::vector<EditorBackend> candidates{choice.backend};
  std::optional<EditorBackend> fallback;
  if (choice.backend == EditorBackend::Vulkan && choice.vulkan_fallback.has_value()) {
    fallback = choice.vulkan_fallback;
    candidates.push_back(*fallback);
  } else if (choice.source == EditorBackendSource::StartOverride) {
    fallback = choice.backend;
  }
  if (fallback.has_value()) {
    if (const auto other = OtherFallbackBackend(*fallback)) {
      candidates.push_back(*other);
    }
  }
  return candidates;
}

auto StartFirstEditorBackend(const std::vector<EditorBackend>&                 candidates,
                             const std::function<std::string(EditorBackend)>& try_start)
    -> EditorBackendStartResult {
  EditorBackendStartResult result;
  for (const EditorBackend candidate : candidates) {
    std::string error = try_start(candidate);
    if (error.empty()) {
      result.backend = candidate;
      return result;
    }
    result.failures.push_back({candidate, std::move(error)});
  }
  return result;
}

auto EncodeEditorBackendStartFailures(const std::vector<EditorBackendStartFailure>& failures)
    -> std::string {
  std::string text;
  for (const auto& failure : failures) {
    text += ToString(failure.backend);
    text += '\t';
    for (const char c : failure.error) {
      text += (c == '\t' || c == '\n' || c == '\r') ? ' ' : c;
    }
    text += '\n';
  }
  return text;
}

auto DecodeEditorBackendStartFailures(std::string_view text)
    -> std::vector<EditorBackendStartFailure> {
  std::vector<EditorBackendStartFailure> failures;
  while (!text.empty()) {
    const auto line_end = text.find('\n');
    const auto line     = text.substr(0, line_end);
    text = line_end == std::string_view::npos ? std::string_view{} : text.substr(line_end + 1);
    const auto tab      = line.find('\t');
    if (tab == std::string_view::npos) {
      continue;
    }
    if (const auto backend = ParseEditorBackendToken(line.substr(0, tab))) {
      failures.push_back({*backend, std::string(line.substr(tab + 1))});
    }
  }
  return failures;
}

auto WithoutFailedEditorBackends(std::vector<EditorBackend>                    candidates,
                                 const std::vector<EditorBackendStartFailure>& failures)
    -> std::vector<EditorBackend> {
  std::erase_if(candidates, [&failures](EditorBackend candidate) {
    return std::any_of(failures.begin(), failures.end(),
                       [candidate](const auto& failure) { return failure.backend == candidate; });
  });
  return candidates;
}

auto OtherBackendForSession(EditorBackend active, std::optional<EditorBackend> saved)
    -> std::optional<EditorBackend> {
  if (active != EditorBackend::Vulkan) {
    return std::nullopt;
  }
  return VulkanFallbackBackend(saved);
}

auto EvaluateVulkanStartOverride(const std::optional<VulkanStartOverride>& stored,
                                 std::string_view                          current_driver_identity,
                                 std::string_view current_app_version) -> VulkanStartOverrideState {
  if (!stored.has_value()) {
    return VulkanStartOverrideState::None;
  }
  if (stored->driver_identity != current_driver_identity) {
    return VulkanStartOverrideState::EndedByDriver;
  }
  if (stored->app_version != current_app_version) {
    return VulkanStartOverrideState::EndedByAppVersion;
  }
  return VulkanStartOverrideState::Active;
}

auto ToString(VulkanStartOverrideState state) -> const char* {
  switch (state) {
    case VulkanStartOverrideState::None:
      return "none";
    case VulkanStartOverrideState::Active:
      return "active";
    case VulkanStartOverrideState::EndedByDriver:
      return "ended_by_driver";
    case VulkanStartOverrideState::EndedByAppVersion:
      return "ended_by_app_version";
  }
  return "unknown";
}

void RecordVulkanFallback(std::string reason) {
  const std::lock_guard lock(VulkanFallbackMutex());
  VulkanFallbackReasonStorage() = std::move(reason);
}

auto VulkanFallbackReason() -> std::string {
  const std::lock_guard lock(VulkanFallbackMutex());
  return VulkanFallbackReasonStorage();
}

void NoteEditorPhotoOpened() { g_editor_photo_opened.store(true, std::memory_order_release); }

auto EditorPhotoOpened() -> bool { return g_editor_photo_opened.load(std::memory_order_acquire); }

void NoteEditorFrameShown() {
  std::function<void()> handler;
  {
    EditorFrameShownState& state = FrameShownState();
    const std::lock_guard  lock(state.mutex);
    handler = std::exchange(state.handler, nullptr);
  }
  if (handler) {
    handler();
  }
}

void SetEditorFrameShownHandler(std::function<void()> handler) {
  EditorFrameShownState& state = FrameShownState();
  const std::lock_guard  lock(state.mutex);
  state.handler = std::move(handler);
}

void SetActiveEditorBackend(EditorBackend backend) {
  g_active_backend.store(static_cast<int>(backend), std::memory_order_release);
}

auto ActiveEditorBackend() -> EditorBackend {
  const int value = g_active_backend.load(std::memory_order_acquire);
  if (value < 0) {
    if (const auto def = DefaultEditorBackendForPlatform()) {
      return *def;
    }
    return EditorBackend::Cuda;
  }
  return static_cast<EditorBackend>(value);
}

auto HasActiveEditorBackend() -> bool {
  return g_active_backend.load(std::memory_order_acquire) >= 0;
}

}  // namespace alcedo::editor_rhi
