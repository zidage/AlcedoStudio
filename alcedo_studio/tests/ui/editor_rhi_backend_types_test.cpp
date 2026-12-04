//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include <gtest/gtest.h>

#include <cstring>
#include <optional>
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
#elif defined(__APPLE__) && defined(HAVE_VULKAN)
  EXPECT_EQ(DefaultEditorBackendForPlatform(), EditorBackend::Vulkan);
#elif defined(__APPLE__) && defined(HAVE_METAL)
  EXPECT_EQ(DefaultEditorBackendForPlatform(), EditorBackend::Metal);
#else
  GTEST_SKIP() << "No GPU backend default in this build.";
#endif
}

// The fallback of a failed Vulkan start (#1284): on Windows the saved CUDA or OpenCL choice, else
// OpenCL; on macOS Metal (VK24).
TEST(EditorBackendDefaultTest, VulkanFallbackIsTheSavedChoice) {
#if defined(_WIN32) && defined(HAVE_OPENCL) && defined(HAVE_CUDA)
  EXPECT_EQ(VulkanFallbackBackend(EditorBackend::Cuda), EditorBackend::Cuda);
  EXPECT_EQ(VulkanFallbackBackend(EditorBackend::OpenCl), EditorBackend::OpenCl);
  EXPECT_EQ(VulkanFallbackBackend(EditorBackend::Vulkan), EditorBackend::OpenCl);
  EXPECT_EQ(VulkanFallbackBackend(std::nullopt), EditorBackend::OpenCl);
#elif defined(_WIN32) && defined(HAVE_OPENCL)
  // A saved CUDA choice that this build cannot host is not a fallback.
  EXPECT_EQ(VulkanFallbackBackend(EditorBackend::Cuda), EditorBackend::OpenCl);
  EXPECT_EQ(VulkanFallbackBackend(EditorBackend::OpenCl), EditorBackend::OpenCl);
  EXPECT_EQ(VulkanFallbackBackend(std::nullopt), EditorBackend::OpenCl);
#elif defined(__APPLE__) && defined(HAVE_METAL)
  EXPECT_EQ(VulkanFallbackBackend(EditorBackend::Vulkan), EditorBackend::Metal);
  EXPECT_EQ(VulkanFallbackBackend(std::nullopt), EditorBackend::Metal);
#else
  GTEST_SKIP() << "No fallback backend in this build.";
#endif
}

// Windows with Vulkan: every start without --editor-backend uses Vulkan, and the saved choice is
// its fallback (#1284).
TEST(EditorBackendDefaultTest, WindowsStartsVulkanWithTheSavedChoiceAsFallback) {
#if defined(_WIN32) && defined(HAVE_VULKAN) && defined(HAVE_OPENCL) && defined(HAVE_CUDA)
  ASSERT_TRUE(VulkanStartsEverySession());
  struct Case {
    std::optional<EditorBackend> saved;
    EditorBackend                fallback;
  };
  const Case cases[] = {
      {std::nullopt, EditorBackend::OpenCl},
      {EditorBackend::Vulkan, EditorBackend::OpenCl},
      {EditorBackend::Cuda, EditorBackend::Cuda},
      {EditorBackend::OpenCl, EditorBackend::OpenCl},
  };
  for (const Case& c : cases) {
    const auto choice = ChooseEditorBackendForStart(std::nullopt, c.saved, false);
    ASSERT_TRUE(choice.has_value());
    EXPECT_EQ(choice->backend, EditorBackend::Vulkan);
    EXPECT_EQ(choice->source, EditorBackendSource::Default);
    EXPECT_EQ(choice->vulkan_fallback, c.fallback);
  }
#else
  GTEST_SKIP() << "Needs a Windows build with Vulkan, OpenCL, and CUDA.";
#endif
}

// A command line backend is used as given, with no fallback, also against a saved choice.
TEST(EditorBackendDefaultTest, CommandLineBackendIsUsedAsGiven) {
  for (const EditorBackend given :
       {EditorBackend::Vulkan, EditorBackend::OpenCl, EditorBackend::Cuda, EditorBackend::Metal}) {
    const auto choice = ChooseEditorBackendForStart(given, EditorBackend::OpenCl, false);
    ASSERT_TRUE(choice.has_value());
    EXPECT_EQ(choice->backend, given);
    EXPECT_EQ(choice->source, EditorBackendSource::CommandLine);
    EXPECT_FALSE(choice->vulkan_fallback.has_value());
  }
}

// ALDRT plan, decision D1: ALDRT has no Metal kernel, so macOS starts every session on Vulkan
// (MoltenVK) and the saved choice, Metal, is the start fallback, as on Windows (#1284).
TEST(EditorBackendDefaultTest, MacDefaultBackendIsVulkanAndTheStartFallbackIsMetal) {
#if defined(__APPLE__) && defined(HAVE_METAL) && defined(HAVE_VULKAN)
  EXPECT_EQ(DefaultEditorBackendForPlatform(), EditorBackend::Vulkan);
  EXPECT_TRUE(VulkanStartsEverySession());
  for (const auto saved : {std::optional<EditorBackend>{}, std::optional{EditorBackend::Metal},
                           std::optional{EditorBackend::Vulkan}}) {
    const auto choice = ChooseEditorBackendForStart(std::nullopt, saved, false);
    ASSERT_TRUE(choice.has_value());
    EXPECT_EQ(choice->backend, EditorBackend::Vulkan);
    EXPECT_EQ(choice->source, EditorBackendSource::Default);
    EXPECT_EQ(choice->vulkan_fallback, EditorBackend::Metal);
    EXPECT_EQ(EditorBackendStartCandidates(*choice),
              (std::vector<EditorBackend>{EditorBackend::Vulkan, EditorBackend::Metal}));
  }
  // "Use Metal and Restart" (#1300) starts on Metal.
  const auto overridden = ChooseEditorBackendForStart(std::nullopt, std::nullopt, true);
  ASSERT_TRUE(overridden.has_value());
  EXPECT_EQ(overridden->backend, EditorBackend::Metal);
  EXPECT_EQ(overridden->source, EditorBackendSource::StartOverride);
#else
  GTEST_SKIP() << "Needs a macOS build with Metal and Vulkan.";
#endif
}

// #1301: a Vulkan start tries Vulkan, the saved fallback, then the other fallback backend.
TEST(EditorBackendStartChainTest, VulkanStartTriesTheOtherFallbackAfterTheSavedOne) {
#if defined(_WIN32) && defined(HAVE_VULKAN) && defined(HAVE_OPENCL) && defined(HAVE_CUDA)
  const auto saved_cuda = ChooseEditorBackendForStart(std::nullopt, EditorBackend::Cuda, false);
  ASSERT_TRUE(saved_cuda.has_value());
  EXPECT_EQ(EditorBackendStartCandidates(*saved_cuda),
            (std::vector{EditorBackend::Vulkan, EditorBackend::Cuda, EditorBackend::OpenCl}));
  const auto no_saved = ChooseEditorBackendForStart(std::nullopt, std::nullopt, false);
  ASSERT_TRUE(no_saved.has_value());
  EXPECT_EQ(EditorBackendStartCandidates(*no_saved),
            (std::vector{EditorBackend::Vulkan, EditorBackend::OpenCl, EditorBackend::Cuda}));
  // The start override starts the fallback and still has the other one.
  const auto override_start = ChooseEditorBackendForStart(std::nullopt, EditorBackend::Cuda, true);
  ASSERT_TRUE(override_start.has_value());
  EXPECT_EQ(EditorBackendStartCandidates(*override_start),
            (std::vector{EditorBackend::Cuda, EditorBackend::OpenCl}));
  EXPECT_EQ(OtherFallbackBackend(EditorBackend::Cuda), EditorBackend::OpenCl);
  EXPECT_EQ(OtherFallbackBackend(EditorBackend::OpenCl), EditorBackend::Cuda);
  EXPECT_FALSE(OtherFallbackBackend(EditorBackend::Vulkan).has_value());
#else
  GTEST_SKIP() << "Needs a Windows build with Vulkan, OpenCL, and CUDA.";
#endif
}

// #1301: --editor-backend reports its own error; it has no other candidate.
TEST(EditorBackendStartChainTest, CommandLineBackendIsTheOnlyCandidate) {
  for (const EditorBackend given :
       {EditorBackend::Vulkan, EditorBackend::OpenCl, EditorBackend::Cuda, EditorBackend::Metal}) {
    const auto choice = ChooseEditorBackendForStart(given, EditorBackend::Cuda, false);
    ASSERT_TRUE(choice.has_value());
    EXPECT_EQ(EditorBackendStartCandidates(*choice), std::vector{given});
  }
}

// The acceptance case of #1301: Vulkan cannot start (ALCEDO_VULKAN_DEVICE=no-such-device), the
// saved fallback is CUDA, and CUDA cannot start: the start comes up on OpenCL.
TEST(EditorBackendStartChainTest, SavedCudaThatCannotStartGivesOpenClAfterVulkan) {
  std::vector<EditorBackend> tried;
  const auto                 result = StartFirstEditorBackend(
      {EditorBackend::Vulkan, EditorBackend::Cuda, EditorBackend::OpenCl},
      [&tried](EditorBackend backend) -> std::string {
        tried.push_back(backend);
        switch (backend) {
          case EditorBackend::Vulkan:
            return "no Vulkan device matches ALCEDO_VULKAN_DEVICE=no-such-device";
          case EditorBackend::Cuda:
            return "CUDA adapter discovery failed";
          default:
            return {};
        }
      });
  EXPECT_EQ(result.backend, EditorBackend::OpenCl);
  EXPECT_EQ(tried, (std::vector{EditorBackend::Vulkan, EditorBackend::Cuda, EditorBackend::OpenCl}));
  ASSERT_EQ(result.failures.size(), 2U);
  EXPECT_EQ(result.failures[0].backend, EditorBackend::Vulkan);
  EXPECT_EQ(result.failures[1].backend, EditorBackend::Cuda);
  EXPECT_EQ(result.failures[1].error, "CUDA adapter discovery failed");

  const auto none = StartFirstEditorBackend(
      {EditorBackend::Vulkan}, [](EditorBackend) -> std::string { return "failed"; });
  EXPECT_FALSE(none.backend.has_value());
  ASSERT_EQ(none.failures.size(), 1U);
}

// #1301: the failures that a GUI start gives the process it starts again on the next backend.
TEST(EditorBackendStartChainTest, StartFailuresRoundTripThroughTheEnvironmentText) {
  const std::vector<EditorBackendStartFailure> failures{
      {EditorBackend::Vulkan, "QVulkanInstance::create failed\tline\r\nend"},
      {EditorBackend::Cuda, "CUDA adapter discovery failed"},
  };
  const std::string text = EncodeEditorBackendStartFailures(failures);
  EXPECT_EQ(text,
            "vulkan\tQVulkanInstance::create failed line  end\ncuda\tCUDA adapter discovery "
            "failed\n");
  const auto decoded = DecodeEditorBackendStartFailures(text + "no_backend\tskipped\nmalformed\n");
  ASSERT_EQ(decoded.size(), 2U);
  EXPECT_EQ(decoded[0].backend, EditorBackend::Vulkan);
  EXPECT_EQ(decoded[0].error, "QVulkanInstance::create failed line  end");
  EXPECT_EQ(decoded[1], failures[1]);
  EXPECT_TRUE(DecodeEditorBackendStartFailures("").empty());

  EXPECT_EQ(WithoutFailedEditorBackends(
                {EditorBackend::Vulkan, EditorBackend::Cuda, EditorBackend::OpenCl}, decoded),
            std::vector{EditorBackend::OpenCl});
}

TEST(EditorBackendDefaultTest, RecordedVulkanFallbackReasonIsReadable) {
  RecordVulkanFallback("no Vulkan 1.3 device");
  EXPECT_EQ(VulkanFallbackReason(), "no Vulkan 1.3 device");
  RecordVulkanFallback({});
  EXPECT_TRUE(VulkanFallbackReason().empty());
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
