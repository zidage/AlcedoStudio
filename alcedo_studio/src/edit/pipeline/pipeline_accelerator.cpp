//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "edit/pipeline/pipeline_accelerator.hpp"

#include <stdexcept>

#ifdef HAVE_VULKAN
#include "vulkan/vulkan_context.hpp"
#endif

namespace alcedo {
namespace {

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

// TestDefault (#1413): a test executor without a backend renders on Vulkan. #488 removes
// TestDefault.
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

auto IsCompiledVulkan() -> bool {
#ifdef HAVE_VULKAN
  return true;
#else
  return false;
#endif
}

}  // namespace

auto ResolveAcceleratorBackend(AcceleratorBackendPreference preference) -> GpuBackendKind {
  switch (preference) {
    case AcceleratorBackendPreference::None:
      return GpuBackendKind::None;
    case AcceleratorBackendPreference::Vulkan:
      PrepareExplicitVulkanRuntime();
      return GpuBackendKind::Vulkan;
    case AcceleratorBackendPreference::TestDefault:
      return TryVulkanRuntime() ? GpuBackendKind::Vulkan : GpuBackendKind::None;
  }
  return GpuBackendKind::None;
}

auto IsCompiledGpuBackend(GpuBackendKind backend) -> bool {
  switch (backend) {
    case GpuBackendKind::None:
      return true;
    case GpuBackendKind::Vulkan:
      return IsCompiledVulkan();
  }
  return false;
}

auto IsImplementedMergedPipelineBackend(GpuBackendKind backend) -> bool {
  return backend == GpuBackendKind::Vulkan && IsCompiledVulkan();
}

auto IsImplementedGeometryOperatorBackend(GpuBackendKind backend) -> bool {
  return backend == GpuBackendKind::Vulkan && IsCompiledVulkan();
}

auto AcceleratorBackendPreferenceToString(AcceleratorBackendPreference preference)
    -> std::string_view {
  switch (preference) {
    case AcceleratorBackendPreference::None:
      return "none";
    case AcceleratorBackendPreference::TestDefault:
      return "test-default";
    case AcceleratorBackendPreference::Vulkan:
      return "vulkan";
  }
  return "unknown";
}

}  // namespace alcedo
