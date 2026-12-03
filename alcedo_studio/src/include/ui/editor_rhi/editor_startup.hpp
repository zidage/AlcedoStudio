//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <optional>
#include <string>

#include "ui/editor_rhi/editor_backend.hpp"

#if defined(_WIN32) && defined(HAVE_CUDA)
#include "ui/editor_rhi/cuda_adapter_discovery.hpp"
#endif

#include <QQuickWindow>

class QVulkanInstance;

namespace alcedo::editor_rhi {

struct EditorStartupDiagnostics {
  EditorBackend backend = EditorBackend::Cuda;
  std::string   backend_name;
  std::string   qt_graphics_api;
  std::string   adapter_description;
  std::string   cuda_device_name;
  int           cuda_device_index = -1;
  std::string   cuda_luid;
  std::string   dxgi_luid;
  bool          opencl_gl_sharing = false;
  std::string   notes;
};

struct EditorStartupResult {
  bool                     ok = false;
  std::string              error;
  EditorStartupDiagnostics diagnostics{};
#if defined(_WIN32) && defined(HAVE_CUDA)
  std::optional<CudaAdapterInfo> cuda_adapter;
#endif
};

// Applies graphics API and platform interop setup before any QQuickWindow exists.
//
// Must be called after QGuiApplication (or QApplication) construction so Qt platform
// plugins are loaded, and before the first QQuickWindow / QQmlApplicationEngine load
// that creates a window.
//
// On CUDA: discovers CUDA LUID, finds matching DXGI adapter, records adapter for
// QQuickGraphicsDevice::fromAdapter on the first QQuickWindow.
// On OpenCL: bootstraps a shareable OpenGL context topology and initializes OpenCL
// with GL sharing when available. Linux GPUs without GL sharing use automatic
// readback for presentation. Failure to initialize a GPU is reported.
// On Metal: selects the Phase 9-qualified Metal API and shared-texture path.
[[nodiscard]] auto ApplyEditorBackendBeforeWindow(EditorBackend backend) -> EditorStartupResult;

// Creates the VulkanContext of the process with the editor display (Windows: the display device
// and the device extensions of Qt Quick; macOS: the exported MTLDevice), when it does not exist.
// Needs no QGuiApplication, so a start can call it before the application exists and still choose
// OpenGL for the OpenCL fallback (VulkanFallbackBackend). ApplyEditorBackendBeforeWindow(Vulkan)
// calls it too. Returns the error, or an empty string.
[[nodiscard]] auto PrepareVulkanEditorContext() -> std::string;

// The part of the start of @p backend that needs no QGuiApplication (#1301), so a start can choose
// the next backend while it can still set the attributes of QApplication (OpenCL needs
// Qt::AA_ShareOpenGLContexts before the application exists):
// - Vulkan: PrepareVulkanEditorContext;
// - CUDA (Windows): the CUDA adapter discovery and its DXGI adapter;
// - OpenCL and Metal: nothing; their start needs the application.
// Returns the error, or an empty string. ApplyEditorBackendBeforeWindow repeats the checks.
[[nodiscard]] auto ProbeEditorBackendBeforeApplication(EditorBackend backend) -> std::string;

// Gives every Vulkan context of this process the pipeline cache folder of the application:
// QStandardPaths::CacheLocation / vulkan_pipelines (#1289). The first render of a later start then
// reads the compiled pipelines of this device and driver from the file, also when the shader cache
// of the driver is cold. Call after main() has set the organization and application names and
// before a Vulkan context exists. Needs no QCoreApplication. No effect without HAVE_VULKAN.
void               ConfigureVulkanPipelineCacheFolder();

// Writes the pipeline cache file of the Vulkan context of the process, when the context exists and
// created a pipeline that the file does not have (#1289). Call at exit, after the renders have
// ended. A failure is a log warning. No effect without HAVE_VULKAN.
void               StoreVulkanPipelineCache();

// Apply QQuickWindow::setGraphicsApi and optional QQuickGraphicsDevice adapter binding.
// Call immediately before creating/showing the first QQuickWindow. window may be null
// when only the process-wide API is needed; adapter binding requires a QQuickWindow*.
// For CUDA, pass the startup result so fromAdapter uses the discovered LUID.
void BindEditorGraphicsToWindow(QQuickWindow* window, const EditorStartupResult& startup);

// The Qt Quick graphics API of the editor windows of @p backend (QtGraphicsApiName gives its name).
// The Vulkan editor displays with Vulkan on Windows and with Metal on macOS (phase VK24).
[[nodiscard]] auto QtGraphicsApiOf(EditorBackend backend) -> QSGRendererInterface::GraphicsApi;

#if (defined(_WIN32) || defined(__linux__)) && defined(HAVE_VULKAN)
// The QVulkanInstance of the Alcedo VkInstance that the Vulkan editor windows use. It lives for the
// process. Valid after a successful ApplyEditorBackendBeforeWindow(EditorBackend::Vulkan); tests
// create their QRhi on it and on the display device of the Vulkan context.
[[nodiscard]] auto EditorVulkanInstance() -> QVulkanInstance*;
#endif

#if defined(__APPLE__) && defined(HAVE_VULKAN) && defined(HAVE_METAL)
// The Metal device and command queue of Qt Quick in a Vulkan editor (macOS, phase VK24): the
// MTLDevice that the Vulkan context exports and a command queue of Qt Quick on it. Both live for
// the process. Null before a successful ApplyEditorBackendBeforeWindow(EditorBackend::Vulkan);
// tests create their Metal QRhi on them.
struct EditorVulkanMetalDisplay {
  void* device = nullptr;  ///< id<MTLDevice>
  void* queue  = nullptr;  ///< id<MTLCommandQueue>
};
[[nodiscard]] auto EditorVulkanMetalDisplayObjects() -> EditorVulkanMetalDisplay;
#endif

// Query OpenGL HDR swapchain format support after a window/RHI exists (Phase 9 input).
// Returns a multi-line diagnostic; does not change renderers.
[[nodiscard]] auto QueryOpenGlHdrFormatSupportDiagnostic() -> std::string;

}  // namespace alcedo::editor_rhi
