//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <string_view>

#include "image/gpu_backend.hpp"

namespace alcedo {

enum class AcceleratorBackendPreference {
  CPU,
  /// Test only, to be removed (#488). The value of a `PipelineExecutor` or a service that a test
  /// creates without a backend: OpenCL, then CUDA on Windows; Metal on macOS. The application
  /// never selects it: the start passes the backend of the editor (Settings or
  /// `editor_rhi::DefaultEditorBackendForPlatform`) to every executor. It never resolves to
  /// Vulkan, so the tests that name no backend keep their OpenCL renders.
  TestDefault,
  /// Deprecated (#1036, VK19); archive phase VK23.
  CUDA,
  /// Deprecated (#1036, VK19): the start fallback of Vulkan in this release; archive phase VK22.
  OpenCL,
  Metal,
  /// The Windows default of the application from VK19 (#1036).
  Vulkan,
};

/// Resolves @p preference to the backend of this process. An explicit preference that is not
/// available throws with the reason. For `Vulkan` the call creates the `VulkanContext` of the
/// process when it does not exist (options from the environment, `ALCEDO_VULKAN_DEVICE`) and
/// passes its exception to the caller.
auto ResolveAcceleratorBackend(AcceleratorBackendPreference preference) -> GpuBackendKind;
auto IsCompiledGpuBackend(GpuBackendKind backend) -> bool;
auto IsImplementedMergedPipelineBackend(GpuBackendKind backend) -> bool;
auto IsImplementedGeometryOperatorBackend(GpuBackendKind backend) -> bool;
auto AcceleratorBackendPreferenceToString(AcceleratorBackendPreference preference)
    -> std::string_view;

}  // namespace alcedo
