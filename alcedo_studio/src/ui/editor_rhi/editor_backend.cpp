//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/editor_backend.hpp"

#include <QByteArray>
#include <QSettings>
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

auto ToLowerAscii(std::string_view in) -> std::string {
  std::string out;
  out.reserve(in.size());
  for (char c : in) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  return out;
}

/// True when the saved "opencl" of an earlier release moves to "vulkan": Windows builds with
/// Vulkan, where Vulkan is the default (VK19).
auto VulkanDefaultMovesSavedValue() -> bool {
#if defined(_WIN32)
  return IsBackendAvailableInThisBuild(EditorBackend::Vulkan);
#else
  return false;
#endif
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
  return backend == EditorBackend::OpenCl;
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
  // decision 2026-11-29, #1036); Linux uses OpenCL when built.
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
#if defined(HAVE_METAL)
  return EditorBackend::Metal;
#else
  return std::nullopt;
#endif
#elif defined(__linux__)
#if defined(HAVE_OPENCL)
  return EditorBackend::OpenCl;
#else
  return std::nullopt;
#endif
#else
  return std::nullopt;
#endif
}

auto VulkanFallbackBackend(EditorBackendSource source) -> std::optional<EditorBackend> {
  if (source == EditorBackendSource::CommandLine) {
    return std::nullopt;
  }
#if defined(__APPLE__)
  // macOS keeps Metal as its default; a saved Vulkan choice that cannot start uses it (VK24).
  constexpr EditorBackend kFallback = EditorBackend::Metal;
#else
  constexpr EditorBackend kFallback = EditorBackend::OpenCl;
#endif
  if (!IsBackendAvailableInThisBuild(kFallback)) {
    return std::nullopt;
  }
  return kFallback;
}

void RecordVulkanFallback(std::string reason) {
  const std::lock_guard lock(VulkanFallbackMutex());
  VulkanFallbackReasonStorage() = std::move(reason);
}

auto VulkanFallbackReason() -> std::string {
  const std::lock_guard lock(VulkanFallbackMutex());
  return VulkanFallbackReasonStorage();
}

auto StoredBackendAfterVulkanDefault(std::string_view stored) -> std::string {
  // The move belongs to the Windows default of VK19; macOS keeps Metal as its default.
  if (!VulkanDefaultMovesSavedValue()) {
    return std::string(stored);
  }
  std::string_view trimmed = stored;
  while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.front())) != 0) {
    trimmed.remove_prefix(1);
  }
  while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back())) != 0) {
    trimmed.remove_suffix(1);
  }
  if (ToLowerAscii(trimmed) == "opencl") {
    return ToString(EditorBackend::Vulkan);
  }
  return std::string(stored);
}

auto ReadSavedBackendWithVulkanDefault(QSettings& settings, const char* key) -> QString {
  QString stored = settings.value(QLatin1String(key)).toString();
  const auto applied_key = QLatin1String(kVulkanDefaultAppliedSettingsKey);
  if (!VulkanDefaultMovesSavedValue() || settings.value(applied_key).toBool()) {
    return stored;
  }
  const QByteArray encoded = stored.toUtf8();
  const QString    moved   = QString::fromStdString(StoredBackendAfterVulkanDefault(
      std::string_view(encoded.constData(), static_cast<std::size_t>(encoded.size()))));
  if (moved != stored) {
    settings.setValue(QLatin1String(key), moved);
  }
  settings.setValue(applied_key, true);
  settings.sync();
  return moved;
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
