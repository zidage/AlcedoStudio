//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include <gtest/gtest.h>

#include <QSettings>
#include <QTemporaryDir>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "ui/editor_rhi/editor_backend.hpp"
#include "ui/editor_rhi/frame_presentation_lease.hpp"
#include "ui/editor_rhi/harness_fixtures.hpp"
#include "ui/editor_rhi/native_resource_counters.hpp"

namespace alcedo::editor_rhi {
namespace {

TEST(EditorBackendParseTest, ParsesEqualsAndSeparateForms) {
  {
    char       arg0[] = "EditorRhiHarness";
    char       arg1[] = "--editor-backend=cuda";
    char*      argv[] = {arg0, arg1};
    const auto result = ParseEditorBackendArgs(2, argv);
    ASSERT_TRUE(result.present);
    ASSERT_TRUE(result.backend.has_value());
    EXPECT_EQ(*result.backend, EditorBackend::Cuda);
    EXPECT_TRUE(result.error.empty());
  }
  {
    char       arg0[] = "EditorRhiHarness";
    char       arg1[] = "--editor-backend";
    char       arg2[] = "opencl";
    char*      argv[] = {arg0, arg1, arg2};
    const auto result = ParseEditorBackendArgs(3, argv);
    ASSERT_TRUE(result.backend.has_value());
    EXPECT_EQ(*result.backend, EditorBackend::OpenCl);
  }
  {
    char       arg0[] = "EditorRhiHarness";
    char       arg1[] = "--editor-backend=metal";
    char*      argv[] = {arg0, arg1};
    const auto result = ParseEditorBackendArgs(2, argv);
    ASSERT_TRUE(result.backend.has_value());
    EXPECT_EQ(*result.backend, EditorBackend::Metal);
  }
  {
    // Phase VK18 of #1036: the Vulkan pairing (Vulkan pipeline + Qt Quick Vulkan).
    char       arg0[] = "EditorRhiHarness";
    char       arg1[] = "--editor-backend=Vulkan";
    char*      argv[] = {arg0, arg1};
    const auto result = ParseEditorBackendArgs(2, argv);
    ASSERT_TRUE(result.backend.has_value());
    EXPECT_EQ(*result.backend, EditorBackend::Vulkan);
    EXPECT_STREQ(ToString(*result.backend), "vulkan");
  }
}

TEST(EditorBackendParseTest, RejectsUnknownBackendToken) {
  char       arg0[] = "EditorRhiHarness";
  char       arg1[] = "--editor-backend=webgpu";
  char*      argv[] = {arg0, arg1};
  const auto result = ParseEditorBackendArgs(2, argv);
  EXPECT_TRUE(result.present);
  EXPECT_FALSE(result.backend.has_value());
  EXPECT_FALSE(result.error.empty());
}

// The Vulkan editor is a backend of Windows and macOS builds with ALCEDO_ENABLE_VULKAN (macOS:
// user decision 2026-11-30, phase VK24).
TEST(EditorBackendParseTest, VulkanIsAvailableInWindowsAndMacOsVulkanBuilds) {
#if defined(_WIN32) || defined(__APPLE__)
  EXPECT_TRUE(IsBackendSupportedOnThisPlatform(EditorBackend::Vulkan));
#else
  EXPECT_FALSE(IsBackendSupportedOnThisPlatform(EditorBackend::Vulkan));
#endif
#if (defined(_WIN32) || defined(__APPLE__)) && defined(HAVE_VULKAN)
  EXPECT_TRUE(IsBackendAvailableInThisBuild(EditorBackend::Vulkan));
#else
  EXPECT_FALSE(IsBackendAvailableInThisBuild(EditorBackend::Vulkan));
#endif
}

TEST(FramePresentationLeaseTest, VulkanLeaseNamesTheDisplayImageAndThePipelineTarget) {
#if defined(__APPLE__)
  // Qt Quick on Metal imports the Metal texture of the frame image (phase VK24).
  EXPECT_EQ(LeaseHandleKindForBackend(EditorBackend::Vulkan), LeaseNativeHandleKind::MetalTexture);
#else
  EXPECT_EQ(LeaseHandleKindForBackend(EditorBackend::Vulkan), LeaseNativeHandleKind::VulkanImage);
#endif
  EXPECT_EQ(LeaseWritableKindForBackend(EditorBackend::Vulkan),
            LeaseWritableResourceKind::VulkanImage);
  EXPECT_STREQ(ToString(LeaseNativeHandleKind::VulkanImage), "vulkan_image");
  EXPECT_STREQ(ToString(LeaseWritableResourceKind::VulkanImage), "vulkan_image");
}

TEST(EditorBackendParseTest, GraphicsApiNamesMatchStartupSelection) {
  EXPECT_STREQ(QtGraphicsApiName(EditorBackend::Cuda), "Direct3D11");
  EXPECT_STREQ(QtGraphicsApiName(EditorBackend::OpenCl), "OpenGL");
  EXPECT_STREQ(QtGraphicsApiName(EditorBackend::Metal), "Metal");
#if defined(__APPLE__)
  // The Qt of macOS has no Vulkan: Qt Quick displays the Vulkan frames with Metal (phase VK24).
  EXPECT_STREQ(QtGraphicsApiName(EditorBackend::Vulkan), "Metal");
#else
  EXPECT_STREQ(QtGraphicsApiName(EditorBackend::Vulkan), "Vulkan");
#endif
}

// Vulkan is the Windows default from VK19 (user decision 2026-11-29, #1036).
TEST(EditorBackendDefaultTest, WindowsDefaultIsVulkanWhenBuilt) {
#if defined(_WIN32) && defined(HAVE_VULKAN)
  EXPECT_EQ(DefaultEditorBackendForPlatform(), EditorBackend::Vulkan);
#elif defined(_WIN32) && defined(HAVE_OPENCL)
  EXPECT_EQ(DefaultEditorBackendForPlatform(), EditorBackend::OpenCl);
#elif defined(__APPLE__) && defined(HAVE_METAL)
  EXPECT_EQ(DefaultEditorBackendForPlatform(), EditorBackend::Metal);
#else
  GTEST_SKIP() << "No GPU backend default in this build.";
#endif
}

// This release falls back from Vulkan to OpenCL (Metal on macOS) for a saved or default choice; a
// command line choice reports the Vulkan error.
TEST(EditorBackendDefaultTest, VulkanFallsBackToOpenClExceptForTheCommandLine) {
  EXPECT_FALSE(VulkanFallbackBackend(EditorBackendSource::CommandLine).has_value());
#if defined(_WIN32) && defined(HAVE_OPENCL)
  EXPECT_EQ(VulkanFallbackBackend(EditorBackendSource::Settings), EditorBackend::OpenCl);
  EXPECT_EQ(VulkanFallbackBackend(EditorBackendSource::Default), EditorBackend::OpenCl);
#elif defined(__APPLE__) && defined(HAVE_METAL)
  EXPECT_EQ(VulkanFallbackBackend(EditorBackendSource::Settings), EditorBackend::Metal);
  EXPECT_EQ(VulkanFallbackBackend(EditorBackendSource::Default), EditorBackend::Metal);
#else
  EXPECT_FALSE(VulkanFallbackBackend(EditorBackendSource::Settings).has_value());
  EXPECT_FALSE(VulkanFallbackBackend(EditorBackendSource::Default).has_value());
#endif
}

TEST(EditorBackendDefaultTest, RecordedVulkanFallbackReasonIsReadable) {
  RecordVulkanFallback("no Vulkan 1.3 device");
  EXPECT_EQ(VulkanFallbackReason(), "no Vulkan 1.3 device");
  RecordVulkanFallback({});
  EXPECT_TRUE(VulkanFallbackReason().empty());
}

// Releases before VK19 wrote "opencl" as the first-start default; it moves to "vulkan". An
// explicit CUDA choice and every other value stay.
TEST(EditorBackendDefaultTest, StoredOpenClMovesToVulkanAndOtherValuesStay) {
#if defined(_WIN32) && defined(HAVE_VULKAN)
  EXPECT_EQ(StoredBackendAfterVulkanDefault("opencl"), "vulkan");
  EXPECT_EQ(StoredBackendAfterVulkanDefault(" OpenCL "), "vulkan");
#else
  EXPECT_EQ(StoredBackendAfterVulkanDefault("opencl"), "opencl");
#endif
  EXPECT_EQ(StoredBackendAfterVulkanDefault("cuda"), "cuda");
  EXPECT_EQ(StoredBackendAfterVulkanDefault("vulkan"), "vulkan");
  EXPECT_EQ(StoredBackendAfterVulkanDefault("auto"), "auto");
  EXPECT_EQ(StoredBackendAfterVulkanDefault(""), "");
}

TEST(EditorBackendDefaultTest, SavedOpenClMovesOnceAndALaterOpenClChoiceStays) {
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  QSettings settings(directory.filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
  constexpr const char* kKey = "gpu/acceleratorBackend";
  settings.setValue(QLatin1String(kKey), QStringLiteral("opencl"));

  const QString first = ReadSavedBackendWithVulkanDefault(settings, kKey);
#if defined(_WIN32) && defined(HAVE_VULKAN)
  EXPECT_EQ(first, QStringLiteral("vulkan"));
  EXPECT_EQ(settings.value(QLatin1String(kKey)).toString(), QStringLiteral("vulkan"));
  EXPECT_TRUE(settings.value(QLatin1String(kVulkanDefaultAppliedSettingsKey)).toBool());

  // The user selects OpenCL in Settings after the move: the value stays.
  settings.setValue(QLatin1String(kKey), QStringLiteral("opencl"));
  EXPECT_EQ(ReadSavedBackendWithVulkanDefault(settings, kKey), QStringLiteral("opencl"));
  EXPECT_EQ(settings.value(QLatin1String(kKey)).toString(), QStringLiteral("opencl"));
#else
  EXPECT_EQ(first, QStringLiteral("opencl"));
  EXPECT_FALSE(settings.contains(QLatin1String(kVulkanDefaultAppliedSettingsKey)));
#endif
}

TEST(EditorBackendActiveTest, SetActiveEditorBackendIsReadable) {
  SetActiveEditorBackend(EditorBackend::OpenCl);
  EXPECT_TRUE(HasActiveEditorBackend());
  EXPECT_EQ(ActiveEditorBackend(), EditorBackend::OpenCl);
  SetActiveEditorBackend(EditorBackend::Cuda);
  EXPECT_EQ(ActiveEditorBackend(), EditorBackend::Cuda);
}

TEST(HarnessFixturesTest, GradientIsDeterministicAndNormalized) {
  const auto a = MakeFp32Gradient(4, 3);
  const auto b = MakeFp32Gradient(4, 3);
  ASSERT_EQ(a.pixels.size(), 12u);
  EXPECT_EQ(a.pixels.size(), b.pixels.size());
  EXPECT_EQ(std::memcmp(a.data(), b.data(), a.byte_size()), 0);
  EXPECT_FLOAT_EQ(a.pixels.front().r, 0.0f);
  EXPECT_FLOAT_EQ(a.pixels.front().g, 0.0f);
  EXPECT_FLOAT_EQ(a.pixels.back().a, 1.0f);
  EXPECT_NEAR(a.pixels.back().r, 1.0f, 1e-6f);
  EXPECT_NEAR(a.pixels.back().g, 1.0f, 1e-6f);
}

TEST(HarnessFixturesTest, CheckerboardAndOddSizedAndRoi) {
  const auto checker = MakeCheckerboard(16, 16, 8);
  EXPECT_EQ(checker.width, 16);
  EXPECT_FLOAT_EQ(checker.pixels.front().r, 0.9f);

  const auto odd = MakeOddSized(62, 46);
  EXPECT_EQ(odd.width % 2, 1);
  EXPECT_EQ(odd.height % 2, 1);

  const auto  roi = MakeRoiPatch(32, 32, 8, 8, 4, 4, {1.0f, 0.0f, 0.0f, 1.0f});
  const auto& p   = roi.pixels[static_cast<std::size_t>(8) * 32 + 8];
  EXPECT_FLOAT_EQ(p.r, 1.0f);
  EXPECT_FLOAT_EQ(p.g, 0.0f);
}

TEST(HarnessFixturesTest, MaxAbsPixelErrorWithinTolerance) {
  const auto         expected = MakeFixture(HarnessFixtureKind::Fp32Gradient);
  std::vector<float> actual(expected.byte_size() / sizeof(float));
  std::memcpy(actual.data(), expected.data(), expected.byte_size());
  actual[0] += kHarnessPixelAbsTolerance * 0.5f;
  const float err = MaxAbsPixelError(expected, actual.data(), expected.width, expected.height,
                                     expected.row_bytes());
  EXPECT_GE(err, 0.0f);
  EXPECT_LE(err, kHarnessPixelAbsTolerance);
}

TEST(FramePresentationLeaseTest, MetalLeaseSchemaIsDefinedWithoutImplementationClaim) {
  MetalSharedTextureLeasePayload metal{};
  metal.mtl_texture      = 0x1;
  metal.width            = 64;
  metal.height           = 48;
  metal.mtl_pixel_format = 0;

  WritableTargetLease lease;
  lease.backend           = EditorBackend::Metal;
  lease.handle_kind       = LeaseHandleKindForBackend(EditorBackend::Metal);
  lease.writable_kind     = LeaseWritableKindForBackend(EditorBackend::Metal);
  lease.dimensions        = {metal.width, metal.height};
  lease.generation        = {1, 1, 1, 42};
  lease.native_handle     = metal.mtl_texture;
  lease.writable_resource = metal.mtl_texture;
  lease.lifetime_token    = std::make_shared<LeaseLifetimeToken>();
  EXPECT_EQ(lease.handle_kind, LeaseNativeHandleKind::MetalTexture);
  EXPECT_TRUE(lease.valid());
  const std::string desc = DescribeLease(lease);
  EXPECT_NE(desc.find("metal"), std::string::npos);
}

TEST(NativeResourceCountersTest, LiveTotalTracksCreateDestroy) {
  auto& counters = NativeResourceCounters::Instance();
  counters.ResetForTest();
  EXPECT_EQ(counters.LiveTotal(), 0);
  counters.OnCreateSharedTexture();
  counters.OnCreateImportedQRhiTexture();
  EXPECT_EQ(counters.LiveTotal(), 2);
  counters.OnDestroySharedTexture();
  counters.OnDestroyImportedQRhiTexture();
  EXPECT_EQ(counters.LiveTotal(), 0);
}

TEST(HarnessFixturesTest, SmallRealRawFixturePathIsStable) {
  const auto path = SmallRealRawFixtureRelativePath();
  EXPECT_FALSE(path.empty());
  EXPECT_NE(path.find(".ARW"), std::string::npos);
}

}  // namespace
}  // namespace alcedo::editor_rhi
