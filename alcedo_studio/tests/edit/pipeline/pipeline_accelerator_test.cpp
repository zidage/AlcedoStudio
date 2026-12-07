//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// Resolve rule of the Vulkan accelerator preference (#1036, Vulkan plan phase VK0).

#include "edit/pipeline/pipeline_accelerator.hpp"

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>

#ifdef HAVE_VULKAN
#include "vulkan/vulkan_context.hpp"
#endif

namespace alcedo {
namespace {

// The build compiles Vulkan only (#1413): the tests that name no backend render on Vulkan. A build
// with a deprecated backend keeps that backend as the test default. #488 removes the test default.
TEST(PipelineAcceleratorTest, TestDefaultResolvesToVulkanWhenNoOtherBackendIsCompiled) {
#if defined(HAVE_CUDA) || defined(HAVE_OPENCL) || defined(HAVE_METAL)
  GTEST_SKIP() << "This build compiles a deprecated backend; the test default prefers it.";
#elif !defined(HAVE_VULKAN)
  GTEST_SKIP() << "This build has no Vulkan (ALCEDO_ENABLE_VULKAN=OFF).";
#else
  EXPECT_EQ(ResolveAcceleratorBackend(AcceleratorBackendPreference::TestDefault),
            GpuBackendKind::Vulkan);
  EXPECT_TRUE(vulkan::VulkanContext::IsCreated());
#endif
}

TEST(PipelineAcceleratorTest, VulkanPreferenceThrowsWhenTheBuildHasNoVulkan) {
#if defined(HAVE_VULKAN)
  GTEST_SKIP() << "This build has Vulkan (ALCEDO_ENABLE_VULKAN=ON).";
#else
  EXPECT_FALSE(IsCompiledGpuBackend(GpuBackendKind::Vulkan));
  try {
    (void)ResolveAcceleratorBackend(AcceleratorBackendPreference::Vulkan);
    FAIL() << "ResolveAcceleratorBackend(Vulkan) did not throw.";
  } catch (const std::runtime_error& error) {
    EXPECT_EQ(std::string(error.what()), "Vulkan accelerator backend is not compiled.");
  }
#endif
}

// macOS renders with Metal or Vulkan (user decision 2026-11-30, #1036 phase VK24).
TEST(PipelineAcceleratorTest, CudaAndOpenClPreferencesAreUnavailableOnMacOs) {
#if !defined(__APPLE__)
  GTEST_SKIP() << "macOS rule.";
#else
  for (const auto preference :
       {AcceleratorBackendPreference::CUDA, AcceleratorBackendPreference::OpenCL}) {
    try {
      (void)ResolveAcceleratorBackend(preference);
      FAIL() << "ResolveAcceleratorBackend(" << AcceleratorBackendPreferenceToString(preference)
             << ") did not throw on macOS.";
    } catch (const std::runtime_error& error) {
      EXPECT_EQ(std::string(error.what()),
                "Requested accelerator backend is unavailable: " +
                    std::string(AcceleratorBackendPreferenceToString(preference)) + ".");
    }
  }
#endif
}

TEST(PipelineAcceleratorTest, VulkanPreferenceResolvesToVulkanAndCreatesTheContext) {
#if !defined(HAVE_VULKAN)
  GTEST_SKIP() << "This build has no Vulkan (ALCEDO_ENABLE_VULKAN=OFF).";
#else
  ASSERT_FALSE(vulkan::VulkanContext::IsCreated());

  EXPECT_EQ(ResolveAcceleratorBackend(AcceleratorBackendPreference::Vulkan),
            GpuBackendKind::Vulkan);
  EXPECT_TRUE(vulkan::VulkanContext::IsCreated());
  // A second resolve uses the context of the process.
  const vulkan::VulkanContext* context = &vulkan::VulkanContext::Instance();
  EXPECT_EQ(ResolveAcceleratorBackend(AcceleratorBackendPreference::Vulkan),
            GpuBackendKind::Vulkan);
  EXPECT_EQ(&vulkan::VulkanContext::Instance(), context);

  EXPECT_TRUE(IsCompiledGpuBackend(GpuBackendKind::Vulkan));
  // The Vulkan renderer of PipelineExecutor exists from phase VK17.
  EXPECT_TRUE(IsImplementedMergedPipelineBackend(GpuBackendKind::Vulkan));
  EXPECT_TRUE(IsImplementedGeometryOperatorBackend(GpuBackendKind::Vulkan));
  vulkan::VulkanContext::Destroy();
#endif
}

TEST(PipelineAcceleratorTest, VulkanPreferenceNameIsLowerCaseVulkan) {
  EXPECT_EQ(AcceleratorBackendPreferenceToString(AcceleratorBackendPreference::Vulkan), "vulkan");
}

}  // namespace
}  // namespace alcedo
