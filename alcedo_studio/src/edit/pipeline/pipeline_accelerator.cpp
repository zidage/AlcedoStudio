//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "edit/pipeline/pipeline_accelerator.hpp"

#include <string>
#include <stdexcept>

#ifdef HAVE_CUDA
#include "utils/cuda/cuda_driver_requirements.hpp"

#include <opencv2/core/cuda.hpp>
#endif

#ifdef HAVE_OPENCL
#include "opencl/opencl_runtime.hpp"
#endif

#ifdef HAVE_VULKAN
#include "vulkan/vulkan_context.hpp"
#endif

namespace alcedo {
namespace {

auto IsCudaRuntimeAvailable() -> bool {
#ifdef HAVE_CUDA
  try {
#if defined(_WIN32)
    if (!cuda::CheckDriverSupport().IsSupported()) {
      return false;
    }
#endif
    return cv::cuda::getCudaEnabledDeviceCount() > 0;
  } catch (...) {
    return false;
  }
#else
  return false;
#endif
}

auto TryOpenClRuntime() -> bool {
#ifdef HAVE_OPENCL
  return TryInitializeOpenClRuntime();
#else
  return false;
#endif
}

void PrepareExplicitOpenClRuntime() {
#ifdef HAVE_OPENCL
  InitializeOpenClRuntime();
#else
  throw std::runtime_error("OpenCL accelerator backend is not compiled.");
#endif
}

// Creates the VulkanContext of the process when it does not exist. A device without the
// requirements of the plan throws with the device name and the absent requirement.
void PrepareExplicitVulkanRuntime() {
#ifdef HAVE_VULKAN
  (void)vulkan::VulkanContext::InstanceOrCreate(
      vulkan::VulkanInitializationOptions::FromEnvironment());
#else
  throw std::runtime_error("Vulkan accelerator backend is not compiled.");
#endif
}

// TestDefault with no other compiled backend (#1413): the build compiles Vulkan only, so a test
// executor without a backend renders on Vulkan. #488 removes TestDefault.
auto TryVulkanRuntime() -> bool {
#ifdef HAVE_VULKAN
  try {
    PrepareExplicitVulkanRuntime();
    return true;
  } catch (...) {
    return false;
  }
#else
  return false;
#endif
}

[[noreturn]] void ThrowUnavailableBackend(std::string_view backend) {
  throw std::runtime_error("Requested accelerator backend is unavailable: " + std::string(backend) +
                           ".");
}

}  // namespace

auto ResolveAcceleratorBackend(AcceleratorBackendPreference preference) -> GpuBackendKind {
#if defined(__APPLE__)
  // macOS renders with Metal or with Vulkan through MoltenVK (user decision 2026-11-30, plan
  // #1036 phase VK24).
  if (preference == AcceleratorBackendPreference::CUDA ||
      preference == AcceleratorBackendPreference::OpenCL) {
    ThrowUnavailableBackend(AcceleratorBackendPreferenceToString(preference));
  }
#endif

  switch (preference) {
    case AcceleratorBackendPreference::CPU:
      return GpuBackendKind::None;

    case AcceleratorBackendPreference::CUDA:
      if (IsCudaRuntimeAvailable()) {
        return GpuBackendKind::CUDA;
      }
      ThrowUnavailableBackend("cuda");

    case AcceleratorBackendPreference::OpenCL:
      PrepareExplicitOpenClRuntime();
      return GpuBackendKind::OpenCL;

    case AcceleratorBackendPreference::Vulkan:
      PrepareExplicitVulkanRuntime();
      return GpuBackendKind::Vulkan;

    case AcceleratorBackendPreference::Metal:
#ifdef HAVE_METAL
      return GpuBackendKind::Metal;
#else
      ThrowUnavailableBackend("metal");
#endif

    case AcceleratorBackendPreference::TestDefault:
#if defined(__APPLE__)
#ifdef HAVE_METAL
      return GpuBackendKind::Metal;
#else
      return TryVulkanRuntime() ? GpuBackendKind::Vulkan : GpuBackendKind::None;
#endif
#else
      if (TryOpenClRuntime()) {
        return GpuBackendKind::OpenCL;
      }
      if (IsCudaRuntimeAvailable()) {
        return GpuBackendKind::CUDA;
      }
#ifdef HAVE_METAL
      return GpuBackendKind::Metal;
#else
      return TryVulkanRuntime() ? GpuBackendKind::Vulkan : GpuBackendKind::None;
#endif
#endif
  }

  return GpuBackendKind::None;
}

auto IsCompiledGpuBackend(GpuBackendKind backend) -> bool {
  switch (backend) {
    case GpuBackendKind::None:
      return true;
    case GpuBackendKind::CUDA:
#ifdef HAVE_CUDA
      return true;
#else
      return false;
#endif
    case GpuBackendKind::OpenCL:
#ifdef HAVE_OPENCL
      return true;
#else
      return false;
#endif
    case GpuBackendKind::Metal:
#ifdef HAVE_METAL
      return true;
#else
      return false;
#endif
    case GpuBackendKind::Vulkan:
#ifdef HAVE_VULKAN
      return true;
#else
      return false;
#endif
  }
  return false;
}

auto IsImplementedMergedPipelineBackend(GpuBackendKind backend) -> bool {
  switch (backend) {
    case GpuBackendKind::CUDA:
#ifdef HAVE_CUDA
      return true;
#else
      return false;
#endif
    case GpuBackendKind::Metal:
#ifdef HAVE_METAL
      return true;
#else
      return false;
#endif
    case GpuBackendKind::OpenCL:
#ifdef HAVE_OPENCL
      return true;
#else
      return false;
#endif
    case GpuBackendKind::Vulkan:
#ifdef HAVE_VULKAN
      return true;
#else
      return false;
#endif
    case GpuBackendKind::None:
      return false;
  }
  return false;
}

auto IsImplementedGeometryOperatorBackend(GpuBackendKind backend) -> bool {
  switch (backend) {
    case GpuBackendKind::CUDA:
#ifdef HAVE_CUDA
      return true;
#else
      return false;
#endif
    case GpuBackendKind::Metal:
#ifdef HAVE_METAL
      return true;
#else
      return false;
#endif
    case GpuBackendKind::OpenCL:
#ifdef HAVE_OPENCL
      return true;
#else
      return false;
#endif
    case GpuBackendKind::Vulkan:
#ifdef HAVE_VULKAN
      return true;
#else
      return false;
#endif
    case GpuBackendKind::None:
      return false;
  }
  return false;
}

auto AcceleratorBackendPreferenceToString(AcceleratorBackendPreference preference)
    -> std::string_view {
  switch (preference) {
    case AcceleratorBackendPreference::CPU:
      return "cpu";
    case AcceleratorBackendPreference::TestDefault:
      return "test-default";
    case AcceleratorBackendPreference::CUDA:
      return "cuda";
    case AcceleratorBackendPreference::OpenCL:
      return "opencl";
    case AcceleratorBackendPreference::Metal:
      return "metal";
    case AcceleratorBackendPreference::Vulkan:
      return "vulkan";
  }
  return "unknown";
}

}  // namespace alcedo
