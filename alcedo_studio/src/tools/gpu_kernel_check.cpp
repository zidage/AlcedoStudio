// Copyright 2026 Yurun Zi
// SPDX-License-Identifier: GPL-3.0-only
// Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QString>
#include <QStringList>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef HAVE_OPENCL
#include "opencl/opencl_backend_program_registry.hpp"
#include "opencl/opencl_context.hpp"
#include "opencl/opencl_program_library.hpp"
#endif
#ifdef HAVE_VULKAN
#include <QElapsedTimer>
#include <QThread>
#include <algorithm>
#include <cstdio>

#include "vulkan/vulkan_context.hpp"
#include "vulkan/vulkan_kernel_catalog.hpp"
#include "vulkan_develop_check.hpp"
#endif
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <crtdbg.h>
#include <cstdlib>
#endif
#ifdef HAVE_METAL
#include <alcedo/metal/Metal.hpp>

#include "metal/compute_pipeline_cache.hpp"
#include "metal/metal_context.hpp"
#endif

namespace {

void Require(bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

// The installer writes these hashes from the build inputs, not from the copied files.
// This also detects stale libraries and changes in CPack staging or archive extraction.
auto VerifyAssets(const QString& root) -> QStringList {
  QFile manifest(root + "/runtime-assets.sha256");
  Require(manifest.open(QIODevice::ReadOnly), "Cannot read " + manifest.fileName().toStdString());
  QStringList paths;
  while (!manifest.atEnd()) {
    const auto line = manifest.readLine().trimmed();
    Require(line.size() > 66 && line.mid(64, 2) == "  ", "Invalid GPU asset checksum entry");
    const auto relative = QString::fromUtf8(line.mid(66));
    Require(!QDir::isAbsolutePath(relative) && !relative.split('/').contains(".."),
            "Invalid GPU asset path: " + relative.toStdString());
    Require(!paths.contains(relative), "Duplicate GPU asset: " + relative.toStdString());
    QFile file(QDir(root).filePath(relative));
    Require(file.open(QIODevice::ReadOnly), "Missing GPU asset: " + file.fileName().toStdString());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    Require(hash.addData(&file), "Cannot hash GPU asset: " + file.fileName().toStdString());
    Require(hash.result().toHex() == line.left(64),
            "GPU asset differs from build input: " + file.fileName().toStdString());
    paths.push_back(relative);
  }
  Require(!paths.empty(), "GPU asset checksum list is empty");
  return paths;
}

#ifdef HAVE_OPENCL
void VerifyOpenCl(const QString& bin) {
  const auto root   = bin + "/opencl";
  const auto assets = VerifyAssets(root);
  alcedo::RegisterOpenClBackendPrograms();
  auto&      library = alcedo::OpenClProgramLibrary::Instance();
  const auto names   = library.RegisteredProgramNames();
  Require(!names.empty(), "No OpenCL programs are registered");
  const auto source_root = std::filesystem::path(ALCEDO_OPENCL_SHADER_SOURCE_ROOT);
  for (const auto& name : names) {
    const auto sources = library.RegisteredSourcePaths(name);
    Require(!sources.empty(), "OpenCL program has no sources: " + name);
    for (const auto& source : sources) {
      const auto relative = source.lexically_relative(source_root);
      Require(!relative.empty() && !relative.is_absolute() && *relative.begin() != "..",
              "OpenCL source is outside the source root: " + name);
      Require(assets.contains(QString::fromStdString(relative.generic_string())),
              "OpenCL source is absent from the package inventory: " + relative.generic_string());
    }
  }
  library.SetBuildTraceSink([](std::string_view message) { std::cout << message << std::endl; });
  auto& context = alcedo::OpenClContext::Instance();
  context.Initialize();
  const auto& device = context.Capabilities();
  std::cout << "OpenCL device=" << device.name << " driver=" << device.driver_version << std::endl;
  std::size_t kernel_count = 0;
  for (const auto& name : names) {
    const auto program = library.GetProgram(name);
    cl_uint    count   = 0;
    auto       error   = clCreateKernelsInProgram(program, 0, nullptr, &count);
    Require(error == CL_SUCCESS && count > 0,
            "Cannot enumerate kernels in " + name + ": OpenCL error " + std::to_string(error));
    std::vector<cl_kernel> kernels(count, nullptr);
    error = clCreateKernelsInProgram(program, count, kernels.data(), nullptr);
    for (auto kernel : kernels) {
      if (kernel != nullptr) {
        clReleaseKernel(kernel);
      }
    }
    Require(error == CL_SUCCESS,
            "Cannot create kernels in " + name + ": OpenCL error " + std::to_string(error));
    kernel_count += count;
    std::cout << "OpenCL program=" << name << " kernels=" << count << std::endl;
  }
  std::cout << "gpu.kernels.ok=opencl programs=" << names.size() << " kernels=" << kernel_count
            << std::endl;
}
#endif

#ifdef HAVE_VULKAN
// The test switch of the Vulkan start check (#1302): ALCEDO_VULKAN_START_CHECK_TEST_FAULT=crash
// ends the process with an access violation after the device is created, hang waits without an
// end there, and wrong_image changes the read-back image of the Develop check.
void RunStartCheckTestFault() {
  const QString fault = qEnvironmentVariable("ALCEDO_VULKAN_START_CHECK_TEST_FAULT");
  if (fault == QLatin1String("crash")) {
    std::cout << "test fault: crash" << std::endl;
    volatile int* address = nullptr;
    *address              = 1;
  }
  if (fault == QLatin1String("hang")) {
    std::cout << "test fault: hang" << std::endl;
    for (;;) {
      QThread::sleep(1);
    }
  }
}

// The driver version of `VkPhysicalDeviceProperties::driverVersion` in the form of the vendor:
// NVIDIA 10.8.8.6 bits, Intel on Windows 18.14 bits, others the Vulkan version form.
auto FormatVulkanDriverVersion(uint32_t vendor_id, uint32_t version) -> std::string {
  constexpr uint32_t kNvidia = 0x10DE;
  constexpr uint32_t kIntel  = 0x8086;
  char               text[48];
  if (vendor_id == kNvidia) {
    std::snprintf(text, sizeof(text), "%u.%u.%u.%u", (version >> 22) & 0x3ffU,
                  (version >> 14) & 0xffU, (version >> 6) & 0xffU, version & 0x3fU);
#ifdef _WIN32
  } else if (vendor_id == kIntel) {
    std::snprintf(text, sizeof(text), "%u.%u", version >> 14, version & 0x3fffU);
#endif
  } else {
    std::snprintf(text, sizeof(text), "%u.%u.%u", VK_API_VERSION_MAJOR(version),
                  VK_API_VERSION_MINOR(version), VK_API_VERSION_PATCH(version));
  }
  return text;
}

// Creates the pipeline of each kernel of the kernel folder that the application uses: the
// packaged folder next to the executable when it has an asset list, else the build folder. Then
// renders the built-in Bayer image through the Develop pass (the Vulkan start check, #1302).
// @p pipeline_cache_folder: the folder of the pipeline cache file of the application (#1289);
// empty for none. VulkanContext::Destroy writes the file.
void VerifyVulkan(const QString& bin, const QString& pipeline_cache_folder) {
  namespace vk        = alcedo::vulkan;
  QElapsedTimer timer;
  timer.start();
  const auto packaged = bin + "/vulkan";
  if (QFile::exists(packaged + "/runtime-assets.sha256")) {
    (void)VerifyAssets(packaged);
  }
  if (!pipeline_cache_folder.isEmpty()) {
    vk::VulkanInitializationOptions::SetProcessPipelineCacheFolder(
        std::filesystem::path(pipeline_cache_folder.toStdU16String()));
  }
  const uint64_t validation_errors_before = vk::VulkanContext::ValidationErrorCount();
  auto& context     = vk::VulkanContext::Create(vk::VulkanInitializationOptions::FromEnvironment());
  auto& modules     = context.ShaderModules();
  const auto folder = modules.Folder();
  const auto& capabilities = context.Capabilities();
  // A copy: VulkanContext::Destroy below ends the capabilities of the context.
  const std::string device_name = capabilities.name;
  const std::string driver =
      FormatVulkanDriverVersion(capabilities.vendor_id, capabilities.driver_version);
  std::cout << "Vulkan device=" << capabilities.name << " driver=" << driver
            << " api=" << vk::FormatVulkanApiVersion(capabilities.api_version)
            << " kernels=" << folder.folder.string() << std::endl;
  RunStartCheckTestFault();

  const auto names = modules.KernelNames();
  Require(!names.empty(), "No Vulkan kernels in " + folder.folder.string());
  const auto catalog = vk::VulkanKernelCatalog();
  for (const auto& descriptor : catalog) {
    Require(std::find(names.begin(), names.end(), descriptor.kernel) != names.end(),
            "Vulkan kernel is absent from the kernel inventory: " + descriptor.kernel);
  }
  for (const auto& name : names) {
    Require(std::any_of(catalog.begin(), catalog.end(),
                        [&name](const auto& descriptor) { return descriptor.kernel == name; }),
            "Vulkan kernel has no descriptor in VulkanKernelCatalog: " + name);
  }
  for (const auto& descriptor : catalog) {
    (void)context.ComputePipelines().Pipeline(descriptor);
    std::cout << "Vulkan kernel=" << descriptor.kernel << std::endl;
  }
  std::cout << "gpu.kernels.ok=vulkan kernels=" << catalog.size() << std::endl;
  const std::string develop = alcedo::gpu_check::RunVulkanDevelopCheck();
  std::cout << "Vulkan develop=lmmse+highlights " << develop << std::endl;
  vk::VulkanContext::Destroy();
  Require(vk::VulkanContext::ValidationErrorCount() == validation_errors_before,
          "The Vulkan validation layer reported errors");
  // The last line: the Vulkan start check of the application reads the device and the driver.
  std::cout << "gpu.start_check.ok=vulkan device=\"" << device_name << "\" driver=\""
            << driver << "\" ms=" << timer.elapsed() << std::endl;
}
#endif

#ifdef _WIN32
// A crash ends the process with its exception code instead of an error dialog that waits for the
// user: the Vulkan start check of the application runs this program without a window (#1302).
void EndProcessOnCrashWithoutDialog() {
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
  _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
  _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
  _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
}
#endif

#ifdef HAVE_METAL
void VerifyMetal(const QString& bin) {
  auto       pool   = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
  const auto root   = QDir(bin).filePath("../Resources/metallib");
  const auto assets = VerifyAssets(root);
  auto*      device = alcedo::MetalContext::Instance().Device();
  Require(device != nullptr, "Metal device is unavailable");
  std::cout << "Metal device=" << device->name()->utf8String() << std::endl;
  std::size_t kernel_count = 0;
  for (const auto& asset : assets) {
    Require(asset.endsWith(".metallib"), "Unexpected Metal asset: " + asset.toStdString());
    const auto path    = QDir(root).filePath(asset).toStdString();
    NS::Error* error   = nullptr;
    auto       library = NS::TransferPtr(
        device->newLibrary(NS::String::string(path.c_str(), NS::UTF8StringEncoding), &error));
    Require(static_cast<bool>(library),
            "Cannot load " + path +
                (error ? ": " + std::string(error->localizedDescription()->utf8String()) : ""));
    auto* functions = library->functionNames();
    Require(functions != nullptr && functions->count() > 0, "No Metal functions in " + path);
    for (NS::UInteger i = 0; i < functions->count(); ++i) {
      const auto* name = functions->object<NS::String>(i);
      std::cout << "Metal library=" << asset.toStdString() << " function=" << name->utf8String()
                << std::endl;
      (void)alcedo::metal::ComputePipelineCache::Instance().GetPipelineState(
          path.c_str(), name->utf8String(), name->utf8String());
      ++kernel_count;
    }
  }
  std::cout << "gpu.kernels.ok=metal libraries=" << assets.size() << " kernels=" << kernel_count
            << std::endl;
}
#endif

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
  EndProcessOnCrashWithoutDialog();
#endif
  QCoreApplication app(argc, argv);
  try {
    const auto args = app.arguments();
#ifdef HAVE_VULKAN
    // --vulkan --pipeline-cache-folder <folder>: the Vulkan start check of the application (#1302).
    if (args.size() == 4 && args[1] == "--vulkan" && args[2] == "--pipeline-cache-folder") {
      VerifyVulkan(app.applicationDirPath(), args[3]);
      return 0;
    }
#endif
    Require(args.size() == 2,
            "Usage: alcedo-gpu-check --opencl|--metal|--vulkan [--pipeline-cache-folder <folder>]");
#ifdef HAVE_OPENCL
    if (args[1] == "--opencl") {
      VerifyOpenCl(app.applicationDirPath());
      return 0;
    }
#endif
#ifdef HAVE_VULKAN
    if (args[1] == "--vulkan") {
      VerifyVulkan(app.applicationDirPath(), QString());
      return 0;
    }
#endif
#ifdef HAVE_METAL
    if (args[1] == "--metal") {
      VerifyMetal(app.applicationDirPath());
      return 0;
    }
#endif
    throw std::runtime_error("Requested GPU backend is not built: " + args[1].toStdString());
  } catch (const std::exception& error) {
    std::cerr << "GPU kernel verification failed: " << error.what() << std::endl;
    return 1;
  }
}
