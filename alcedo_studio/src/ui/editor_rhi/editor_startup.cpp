//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/editor_startup.hpp"

#include "ui/editor_rhi/vblank_update_gate.hpp"
#include "ui/editor_rhi/vulkan_start_check.hpp"

// The volk headers come before QRhi: QRhi includes the Vulkan headers with VK_NO_PROTOTYPES.
#if (defined(_WIN32) || defined(__linux__)) && defined(HAVE_VULKAN)
// clang-format off
#include "vulkan/vulkan_context.hpp"
#include "vulkan/vulkan_shader_module_registry.hpp"
#include "vulkan/vulkan_test_fault.hpp"
#include <QVulkanInstance>
// clang-format on
#elif defined(HAVE_VULKAN)
#include "vulkan/vulkan_context.hpp"
#include "vulkan/vulkan_shader_module_registry.hpp"
#endif

#include <QtGui/rhi/qrhi.h>
#if defined(__APPLE__) && defined(HAVE_VULKAN)
// The Metal device and command queue of Qt Quick in the Vulkan editor (phase VK24).
#include <alcedo/metal/Metal.hpp>
#endif
#if defined(__APPLE__) && defined(HAVE_METAL)
#include "metal/metal_context.hpp"
#endif

#include <QCoreApplication>
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QQuickGraphicsDevice>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QVersionNumber>
#include <exception>
#include <memory>
#include <sstream>

#if (defined(Q_OS_WIN) || defined(Q_OS_LINUX)) && defined(HAVE_OPENCL)
#include <QtGui/qopenglcontext_platform.h>
#if defined(Q_OS_LINUX) && defined(ALCEDO_HAS_OPENGL_GLX)
#include <GL/glx.h>
#endif
#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <GL/gl.h>
#include <windows.h>
#endif

#include "opencl/opencl_runtime.hpp"
#endif

namespace alcedo::editor_rhi {
namespace {

#if (defined(Q_OS_WIN) || defined(Q_OS_LINUX)) && defined(HAVE_OPENCL)
class OpenClGlSharingBootstrap {
 public:
  auto Initialize() -> bool {
    if (initialized_) {
      return true;
    }

    context_ = std::make_unique<QOpenGLContext>();
    if (auto* global_share_context = QOpenGLContext::globalShareContext()) {
      context_->setShareContext(global_share_context);
      context_->setFormat(global_share_context->format());
    }
    if (!context_->create()) {
      error_ = "failed to create hidden OpenGL context for OpenCL sharing";
      context_.reset();
      return false;
    }

    surface_ = std::make_unique<QOffscreenSurface>();
    surface_->setFormat(context_->format());
    surface_->create();
    if (!surface_->isValid() || !context_->makeCurrent(surface_.get())) {
      error_ = "failed to make hidden OpenGL context current for OpenCL sharing";
      surface_.reset();
      context_.reset();
      return false;
    }

    alcedo::OpenClInitializationOptions options;
#if defined(Q_OS_WIN)
    auto* native_context = context_->nativeInterface<QNativeInterface::QWGLContext>();
    HGLRC hglrc          = native_context ? native_context->nativeContext() : nullptr;
    HDC   hdc            = wglGetCurrentDC();
    if (hglrc == nullptr || hdc == nullptr) {
      error_ = "failed to resolve WGL context handles for OpenCL sharing";
      context_->doneCurrent();
      surface_.reset();
      context_.reset();
      return false;
    }
    options.gl_context_api    = alcedo::OpenClGlContextApi::Wgl;
    options.gl_context        = hglrc;
    options.gl_device_context = hdc;
#elif defined(Q_OS_LINUX)
    bool native_handles_resolved = false;
#if QT_CONFIG(egl)
    if (auto* native_context = context_->nativeInterface<QNativeInterface::QEGLContext>()) {
      const auto egl_context = native_context->nativeContext();
      const auto egl_display = native_context->display();
      if (egl_context != nullptr && egl_display != nullptr) {
        options.gl_context_api    = alcedo::OpenClGlContextApi::Egl;
        options.gl_context        = egl_context;
        options.gl_device_context = egl_display;
        native_handles_resolved   = true;
      }
    }
#endif
#if defined(ALCEDO_HAS_OPENGL_GLX) && QT_CONFIG(xcb_glx_plugin)
    if (!native_handles_resolved) {
      auto*      native_context = context_->nativeInterface<QNativeInterface::QGLXContext>();
      const auto glx_context    = native_context ? native_context->nativeContext() : nullptr;
      const auto glx_display    = glXGetCurrentDisplay();
      if (glx_context != nullptr && glx_display != nullptr) {
        options.gl_context_api    = alcedo::OpenClGlContextApi::Glx;
        options.gl_context        = reinterpret_cast<void*>(glx_context);
        options.gl_device_context = reinterpret_cast<void*>(glx_display);
        native_handles_resolved   = true;
      }
    }
#endif
    if (!native_handles_resolved) {
      error_ = "failed to resolve GLX/EGL context handles for OpenCL sharing";
      context_->doneCurrent();
      surface_.reset();
      context_.reset();
      return false;
    }
#endif
    initialized_              = alcedo::TryInitializeOpenClRuntime(options);
    context_->doneCurrent();

    if (!initialized_) {
      error_ = "TryInitializeOpenClRuntime failed with OpenGL sharing options";
      surface_.reset();
      context_.reset();
    }
    return initialized_;
  }

  void Release() {
    context_.reset();
    surface_.reset();
    initialized_ = false;
  }

  [[nodiscard]] auto error() const -> const std::string& { return error_; }

 private:
  std::unique_ptr<QOpenGLContext>    context_;
  std::unique_ptr<QOffscreenSurface> surface_;
  bool                               initialized_ = false;
  std::string                        error_;
};

// Retain the share group until Qt starts application teardown.
auto SharedOpenClGlBootstrap() -> OpenClGlSharingBootstrap& {
  static OpenClGlSharingBootstrap bootstrap;
#if defined(Q_OS_LINUX)
  // A process-static QOffscreenSurface destructor runs after Qt's thread-local
  // OpenGL state is gone. Release EGL/GLX objects from QGuiApplication teardown.
  static const bool cleanup_registered = [] {
    qAddPostRoutine([] { bootstrap.Release(); });
    return true;
  }();
  (void)cleanup_registered;
#endif
  return bootstrap;
}
#endif

}  // namespace

#if (defined(_WIN32) || defined(__linux__)) && defined(HAVE_VULKAN)
// Every editor window keeps a pointer to the instance, and the VkInstance is not destroyed before
// exit either, so the instance is never deleted.
auto EditorVulkanInstance() -> QVulkanInstance* {
  static auto* instance = new QVulkanInstance();
  return instance;
}
#endif

#if defined(__APPLE__) && defined(HAVE_VULKAN)
namespace {
// Written once on the GUI thread by ApplyEditorBackendBeforeWindow(Vulkan), before any window.
auto VulkanMetalDisplaySlot() -> EditorVulkanMetalDisplay& {
  static EditorVulkanMetalDisplay display;
  return display;
}
}  // namespace

auto EditorVulkanMetalDisplayObjects() -> EditorVulkanMetalDisplay {
  return VulkanMetalDisplaySlot();
}
#endif

auto QtGraphicsApiOf(EditorBackend backend) -> QSGRendererInterface::GraphicsApi {
  switch (backend) {
    case EditorBackend::Cuda:
      return QSGRendererInterface::Direct3D11;
    case EditorBackend::OpenCl:
      return QSGRendererInterface::OpenGL;
    case EditorBackend::Metal:
      return QSGRendererInterface::Metal;
    case EditorBackend::Vulkan:
#if defined(__APPLE__)
      // The Qt of macOS has no Vulkan (QT_FEATURE_vulkan off); Qt Quick displays with Metal and
      // samples the frame images as Metal textures (phase VK24).
      return QSGRendererInterface::Metal;
#else
      return QSGRendererInterface::Vulkan;
#endif
  }
  return QSGRendererInterface::Unknown;
}

/// ALCEDO_VULKAN_VBLANK_UPDATES=0 leaves the frame rate to the swapchain, for measurements of
/// the two pacing forms (#1263).
auto VulkanVblankUpdateGateEnabled() -> bool {
  return qEnvironmentVariable("ALCEDO_VULKAN_VBLANK_UPDATES") != QLatin1String("0");
}

#if defined(HAVE_VULKAN)
namespace {
/// Reads the kernel inventory of @p context, so that a start without readable kernels uses the
/// fallback backend (#1284). The kernel modules themselves load at their first use. Throws on an
/// inventory that cannot be read.
[[maybe_unused]] auto CheckVulkanKernelInventory(alcedo::vulkan::VulkanContext& context)
    -> std::string {
  auto& modules = context.ShaderModules();
  if (modules.KernelNames().empty()) {
    return "no Vulkan kernel inventory in the kernel folder \"" + modules.Folder().folder.string() +
           "\"";
  }
  return {};
}
}  // namespace
#endif

auto PrepareVulkanEditorContext() -> std::string {
#if (defined(_WIN32) || defined(__linux__)) && defined(HAVE_VULKAN)
  auto options                  = alcedo::vulkan::VulkanInitializationOptions::FromEnvironment();
  options.create_display_device = true;
  for (const QByteArray& name : QRhiVulkanInitParams::preferredExtensionsForImportedDevice()) {
    options.display_device_extensions.push_back(name.toStdString());
  }
  try {
    auto& context = alcedo::vulkan::VulkanContext::InstanceOrCreate(options);
    if (!context.HasDisplayDevice()) {
      return "the Vulkan context was created before the editor without a display device";
    }
    return CheckVulkanKernelInventory(context);
  } catch (const std::exception& error) {
    return error.what();
  }
#elif defined(__APPLE__) && defined(HAVE_VULKAN)
  auto options                  = alcedo::vulkan::VulkanInitializationOptions::FromEnvironment();
  options.create_display_device = true;
  try {
    auto& context = alcedo::vulkan::VulkanContext::InstanceOrCreate(options);
    if (!context.HasEditorDisplay()) {
      return "device " + context.Capabilities().name +
             " exports no MTLDevice (VK_EXT_metal_objects); the editor display needs it";
    }
    return CheckVulkanKernelInventory(context);
  } catch (const std::exception& error) {
    return error.what();
  }
#else
  return "Vulkan backend requires Windows, Linux, or macOS + HAVE_VULKAN";
#endif
}

auto ProbeEditorBackendBeforeApplication(EditorBackend backend) -> std::string {
  if (!IsBackendSupportedOnThisPlatform(backend) || !IsBackendAvailableInThisBuild(backend)) {
    // ApplyEditorBackendBeforeWindow gives the error text.
    return {};
  }
  switch (backend) {
    case EditorBackend::Vulkan:
      return PrepareVulkanEditorContext();
    case EditorBackend::Cuda: {
#if defined(_WIN32) && defined(HAVE_CUDA)
      const auto discovery = DiscoverCudaAdapters();
      if (!discovery.ok || !discovery.preferred.has_value()) {
        return discovery.error.empty() ? "CUDA adapter discovery failed" : discovery.error;
      }
      if (!FindDxgiAdapterForLuid(discovery.preferred->luid).has_value()) {
        return "CUDA preferred device LUID has no matching DXGI adapter";
      }
#endif
      return {};
    }
    case EditorBackend::OpenCl:
    case EditorBackend::Metal:
      return {};
  }
  return {};
}

void ConfigureVulkanPipelineCacheFolder() {
#if defined(HAVE_VULKAN)
  // The Vulkan start check passes the same folder to its child (#1302).
  const std::filesystem::path cache_folder = VulkanPipelineCacheFolder();
  if (cache_folder.empty()) {
    return;
  }
  alcedo::vulkan::VulkanInitializationOptions::SetProcessPipelineCacheFolder(cache_folder);
#endif
}

void StoreVulkanPipelineCache() {
#if defined(HAVE_VULKAN)
  if (alcedo::vulkan::VulkanContext::IsCreated()) {
    alcedo::vulkan::VulkanContext::Instance().StorePipelineCache();
  }
#endif
}

auto ApplyEditorBackendBeforeWindow(EditorBackend backend) -> EditorStartupResult {
  EditorStartupResult result;
  result.diagnostics.backend         = backend;
  result.diagnostics.backend_name    = ToString(backend);
  result.diagnostics.qt_graphics_api = QtGraphicsApiName(backend);

  if (!IsBackendSupportedOnThisPlatform(backend)) {
    result.error =
        std::string("editor backend ") + ToString(backend) + " is not supported on this platform";
    return result;
  }
  if (!IsBackendAvailableInThisBuild(backend)) {
    result.error = std::string("editor backend ") + ToString(backend) +
                   " is not available in this build (missing compile feature)";
    return result;
  }

  switch (backend) {
    case EditorBackend::Cuda: {
#if defined(_WIN32) && defined(HAVE_CUDA)
      QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D11);

      const auto discovery = DiscoverCudaAdapters();
      if (!discovery.ok || !discovery.preferred.has_value()) {
        result.error = discovery.error.empty() ? "CUDA adapter discovery failed" : discovery.error;
        return result;
      }
      result.cuda_adapter = discovery.preferred;

      const auto dxgi     = FindDxgiAdapterForLuid(discovery.preferred->luid);
      if (!dxgi.has_value()) {
        result.error = "CUDA preferred device LUID has no matching DXGI adapter";
        return result;
      }

      result.diagnostics.cuda_device_index   = discovery.preferred->device_index;
      result.diagnostics.cuda_device_name    = discovery.preferred->name;
      result.diagnostics.cuda_luid           = DescribeLuid(discovery.preferred->luid);
      result.diagnostics.dxgi_luid           = DescribeLuid(dxgi->luid);
      result.diagnostics.adapter_description = dxgi->description;
      result.diagnostics.notes =
          "CUDA/D3D11 adapter LUID matched before first QQuickWindow; "
          "bind via QQuickGraphicsDevice::fromAdapter on the window";
      result.ok = true;
      SetActiveEditorBackend(backend);
      return result;
#else
      result.error = "CUDA backend requires Windows + HAVE_CUDA";
      return result;
#endif
    }
    case EditorBackend::OpenCl: {
#if (defined(Q_OS_WIN) || defined(Q_OS_LINUX)) && defined(HAVE_OPENCL)
      // The composition root must enable sharing before constructing the
      // application. Reapplying this attribute here is too late and produces a
      // misleading Qt warning even when the pre-application setup was correct.
      if (!QCoreApplication::testAttribute(Qt::AA_ShareOpenGLContexts)) {
        result.error = "OpenCL backend requires Qt::AA_ShareOpenGLContexts before QGuiApplication";
        return result;
      }
      QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);

      auto& bootstrap = SharedOpenClGlBootstrap();
      if (bootstrap.Initialize()) {
        result.diagnostics.opencl_gl_sharing = true;
        result.diagnostics.notes =
            "OpenCL initialized with OpenGL sharing; Qt Quick uses OpenGL render loop";
        result.ok = true;
        SetActiveEditorBackend(backend);
        return result;
      }

#if defined(Q_OS_LINUX)
      // A Linux device may expose OpenCL but not the platform-specific
      // GL-sharing extension (or the current Qt session may not expose native
      // handles). Keep the OpenCL compute pipeline usable in that case: it
      // downloads the final image and submits a host frame for the Qt Quick
      // upload path.
      try {
        alcedo::InitializeOpenClRuntime();
        result.diagnostics.notes =
            "OpenCL initialized without GL sharing; final frames use OpenCL readback to "
            "Qt Quick OpenGL host upload";
        result.ok = true;
        SetActiveEditorBackend(backend);
        return result;
      } catch (const std::exception& error) {
        result.error = std::string("OpenCL GPU initialization failed: ") + error.what();
      }
#else
      result.error =
          bootstrap.error().empty() ? "OpenCL/OpenGL sharing bootstrap failed" : bootstrap.error();
#endif
      return result;
#else
      result.error = "OpenCL backend requires Windows/Linux + HAVE_OPENCL";
      return result;
#endif
    }
    case EditorBackend::Vulkan: {
#if (defined(_WIN32) || defined(__linux__)) && defined(HAVE_VULKAN)
      QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
      if (VulkanVblankUpdateGateEnabled()) {
        PrepareVblankUpdateGate();
      }
      if (const std::string error = PrepareVulkanEditorContext(); !error.empty()) {
        result.error = "Vulkan editor startup failed: " + error;
        return result;
      }
      if (alcedo::vulkan::ConsumeVulkanTestFault(ErrorCategory::DeviceCreateFailed)) {
        // The test switch of #1301: a device start that fails after the context check.
        result.error =
            "QVulkanInstance::create failed for the Vulkan instance of Alcedo (test fault "
            "ALCEDO_VULKAN_TEST_FAULT=device_create_failed)";
        return result;
      }
      try {
        auto&            context  = alcedo::vulkan::VulkanContext::Instance();
        QVulkanInstance* instance = EditorVulkanInstance();
        if (!instance->isValid()) {
          QByteArrayList extensions;
          for (const auto& name : context.InstanceExtensions()) {
            extensions.push_back(QByteArray::fromStdString(name));
          }
          instance->setVkInstance(context.VulkanInstance());
          instance->setExtensions(extensions);
          instance->setApiVersion(QVersionNumber(1, 3));
          if (!instance->create()) {
            result.error = "QVulkanInstance::create failed for the Vulkan instance of Alcedo";
            return result;
          }
        }
        result.diagnostics.adapter_description = context.Capabilities().name;
      } catch (const std::exception& error) {
        result.error = std::string("Vulkan editor startup failed: ") + error.what();
        return result;
      }
      result.diagnostics.notes =
          "Vulkan pipeline device and display device on one physical device; Qt Quick uses the "
          "display device through fromDeviceObjects";
      result.ok = true;
      SetActiveEditorBackend(backend);
      return result;
#elif defined(__APPLE__) && defined(HAVE_VULKAN)
      QQuickWindow::setGraphicsApi(QSGRendererInterface::Metal);
      if (const std::string error = PrepareVulkanEditorContext(); !error.empty()) {
        result.error = "Vulkan editor startup failed: " + error;
        return result;
      }
      try {
        auto& context = alcedo::vulkan::VulkanContext::Instance();
        auto& display = VulkanMetalDisplaySlot();
        if (display.queue == nullptr) {
          // Qt Quick gets a command queue of its own: the pipeline queue of MoltenVK would order
          // every display frame after the running render.
          auto*              device = static_cast<MTL::Device*>(context.MetalDevice());
          MTL::CommandQueue* queue  = device->newCommandQueue();
          if (queue == nullptr) {
            result.error = "Vulkan editor startup failed: no Metal command queue on " +
                           context.Capabilities().name;
            return result;
          }
          display.device = device;
          display.queue  = queue;
        }
        result.diagnostics.adapter_description = context.Capabilities().name;
      } catch (const std::exception& error) {
        result.error = std::string("Vulkan editor startup failed: ") + error.what();
        return result;
      }
      result.diagnostics.notes =
          "Vulkan pipeline device (MoltenVK); Qt Quick renders with Metal on its MTLDevice and "
          "samples the frame images as Metal textures";
      result.ok = true;
      SetActiveEditorBackend(backend);
      return result;
#else
      result.error =
          "Vulkan backend requires Windows, Linux, or macOS + HAVE_VULKAN";
      return result;
#endif
    }
    case EditorBackend::Metal: {
#if defined(__APPLE__) && defined(HAVE_METAL)
      QQuickWindow::setGraphicsApi(QSGRendererInterface::Metal);
      (void)alcedo::MetalContext::Instance();
      result.diagnostics.notes =
          "Metal API selected; Qt Quick presents from the process MetalContext device";
      result.ok = true;
      SetActiveEditorBackend(backend);
      return result;
#else
      result.error = "Metal backend requires macOS + HAVE_METAL";
      return result;
#endif
    }
  }

  result.error = "unknown editor backend";
  return result;
}

void BindEditorGraphicsToWindow(QQuickWindow* window, const EditorStartupResult& startup) {
  if (!window || !startup.ok) {
    return;
  }
#if (defined(_WIN32) || defined(__linux__)) && defined(HAVE_VULKAN)
  if (startup.diagnostics.backend == EditorBackend::Vulkan) {
    // Qt Quick renders on the display device of the Vulkan context (decision B5).
    const auto& context = alcedo::vulkan::VulkanContext::Instance();
    window->setVulkanInstance(EditorVulkanInstance());
    window->setGraphicsDevice(QQuickGraphicsDevice::fromDeviceObjects(
        context.PhysicalDevice(), context.DisplayQueue().device,
        static_cast<int>(context.DisplayQueue().family_index),
        static_cast<int>(context.DisplayQueue().queue_index)));
    if (VulkanVblankUpdateGateEnabled()) {
      InstallVblankUpdateGate(window);
    }
  }
#endif
#if defined(_WIN32) && defined(HAVE_CUDA)
  if (startup.diagnostics.backend == EditorBackend::Cuda && startup.cuda_adapter.has_value()) {
    const LUID& luid = startup.cuda_adapter->luid;
    window->setGraphicsDevice(QQuickGraphicsDevice::fromAdapter(
        static_cast<quint32>(luid.LowPart), static_cast<qint32>(luid.HighPart)));
  }
#endif
#if defined(__APPLE__) && defined(HAVE_VULKAN)
  if (startup.diagnostics.backend == EditorBackend::Vulkan) {
    // Qt Quick renders with Metal on the MTLDevice of the Vulkan context (phase VK24).
    const auto display = EditorVulkanMetalDisplayObjects();
    if (display.device != nullptr && display.queue != nullptr) {
      window->setGraphicsDevice(QQuickGraphicsDevice::fromDeviceAndCommandQueue(
          reinterpret_cast<MTLDevice*>(display.device),
          reinterpret_cast<MTLCommandQueue*>(display.queue)));
    }
  }
#endif
#if defined(__APPLE__) && defined(HAVE_METAL)
  if (startup.diagnostics.backend == EditorBackend::Metal) {
    auto& context = alcedo::MetalContext::Instance();
    if (context.Device() != nullptr && context.Queue() != nullptr) {
      window->setGraphicsDevice(QQuickGraphicsDevice::fromDeviceAndCommandQueue(
          reinterpret_cast<MTLDevice*>(context.Device()),
          reinterpret_cast<MTLCommandQueue*>(context.Queue())));
    }
  }
#endif
}

auto QueryOpenGlHdrFormatSupportDiagnostic() -> std::string {
  std::ostringstream oss;
  oss << "OpenGL HDR format support probe (Phase 9 input, not a renderer switch):\n";

  QRhiGles2InitParams gl_params;
  gl_params.format = QSurfaceFormat::defaultFormat();
  QOffscreenSurface surface;
  surface.setFormat(gl_params.format);
  surface.create();
  if (!surface.isValid()) {
    oss << "  status=unavailable reason=offscreen_surface_invalid\n";
    return oss.str();
  }
  gl_params.fallbackSurface = &surface;

  std::unique_ptr<QRhi> rhi(QRhi::create(QRhi::OpenGLES2, &gl_params));
  if (!rhi) {
    oss << "  status=unavailable reason=failed_to_create_opengl_qrhi\n";
    return oss.str();
  }

  const bool rgba16f = rhi->isTextureFormatSupported(QRhiTexture::RGBA16F);
  auto       report  = [&](QRhiSwapChain::Format format, const char* name) {
    bool format_ok = false;
    if (QRhiSwapChain* sc = rhi->newSwapChain()) {
      format_ok = sc->isFormatSupported(format);
      delete sc;
    }
    oss << "  format=" << name << " isFormatSupported=" << (format_ok ? "true" : "false")
        << " rgba16f_texture=" << (rgba16f ? "true" : "false") << "\n";
  };

  report(QRhiSwapChain::SDR, "SDR");
  report(QRhiSwapChain::HDRExtendedSrgbLinear, "HDRExtendedSrgbLinear");
  report(QRhiSwapChain::HDR10, "HDR10");
  report(QRhiSwapChain::HDRExtendedDisplayP3Linear, "HDRExtendedDisplayP3Linear");
  oss << "  note=record_on_representative_NVIDIA_AMD_HDR_and_SDR_displays\n";
  return oss.str();
}

}  // namespace alcedo::editor_rhi
