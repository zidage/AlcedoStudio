//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The Vulkan start override of "Use <backend> and Restart" (#1300): the start rule with the
// override, its storage, and the conditions that end it.

#include "ui/editor_rhi/editor_backend_start_override.hpp"

#include <gtest/gtest.h>

#include <QSettings>
#include <QTemporaryDir>
#include <optional>
#include <string>
#include <utility>

#include "ui/editor_rhi/editor_backend.hpp"

namespace alcedo::editor_rhi {
namespace {

constexpr auto kDriver     = "NVIDIA GeForce RTX 3080 [10de:2206] 32.0.15.6094";
constexpr auto kNewDriver  = "NVIDIA GeForce RTX 3080 [10de:2206] 32.0.15.6614";
constexpr auto kAppVersion = "0.3.8";

auto DeviceLostOverride() -> VulkanStartOverride {
  return VulkanStartOverride{"device_lost", "vkQueueSubmit failed: VK_ERROR_DEVICE_LOST (-4)",
                             kDriver, kAppVersion};
}

// The backend of a start without --editor-backend whose Vulkan choice has a fallback, or nullopt
// when this build has no such start.
auto VulkanStartWithFallback() -> std::optional<EditorBackendStartChoice> {
#if defined(_WIN32)
  const auto choice = ChooseEditorBackendForStart(std::nullopt, std::nullopt, false);
#else
  const auto choice = ChooseEditorBackendForStart(std::nullopt, EditorBackend::Vulkan, false);
#endif
  if (!choice.has_value() || choice->backend != EditorBackend::Vulkan ||
      !choice->vulkan_fallback.has_value()) {
    return std::nullopt;
  }
  return choice;
}

class StartOverrideSettingsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(dir_.isValid());
    settings_.emplace(dir_.filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
  }

  // The start of the GUI host, the headless host, and alcedo-cli sessions: resolve the override,
  // then choose the backend.
  auto Start(const std::string& driver, const std::string& app_version,
             std::optional<EditorBackend> command_line = std::nullopt)
      -> std::pair<VulkanStartOverrideResolution, std::optional<EditorBackendStartChoice>> {
    auto resolution = ResolveVulkanStartOverride(*settings_, driver, app_version);
#if defined(_WIN32)
    const std::optional<EditorBackend> saved = std::nullopt;
#else
    const std::optional<EditorBackend> saved = EditorBackend::Vulkan;
#endif
    auto choice = ChooseEditorBackendForStart(
        command_line, command_line.has_value() ? std::nullopt : saved,
        resolution.state == VulkanStartOverrideState::Active);
    return {std::move(resolution), choice};
  }

  QTemporaryDir            dir_;
  std::optional<QSettings> settings_;
};

TEST(VulkanStartOverrideRuleTest, StateFollowsDriverAndApplicationVersion) {
  EXPECT_EQ(EvaluateVulkanStartOverride(std::nullopt, kDriver, kAppVersion),
            VulkanStartOverrideState::None);
  EXPECT_EQ(EvaluateVulkanStartOverride(DeviceLostOverride(), kDriver, kAppVersion),
            VulkanStartOverrideState::Active);
  EXPECT_EQ(EvaluateVulkanStartOverride(DeviceLostOverride(), kNewDriver, kAppVersion),
            VulkanStartOverrideState::EndedByDriver);
  EXPECT_EQ(EvaluateVulkanStartOverride(DeviceLostOverride(), kDriver, "0.3.9"),
            VulkanStartOverrideState::EndedByAppVersion);
  // A new driver and a new version: the driver is named.
  EXPECT_EQ(EvaluateVulkanStartOverride(DeviceLostOverride(), kNewDriver, "0.3.9"),
            VulkanStartOverrideState::EndedByDriver);
}

TEST(VulkanStartOverrideRuleTest, ActiveOverrideStartsTheFallbackBackend) {
  const auto vulkan_start = VulkanStartWithFallback();
  if (!vulkan_start.has_value()) {
    GTEST_SKIP() << "No Vulkan start with a fallback backend in this build.";
  }
#if defined(_WIN32)
  const std::optional<EditorBackend> saved = std::nullopt;
#else
  const std::optional<EditorBackend> saved = EditorBackend::Vulkan;
#endif
  const auto choice = ChooseEditorBackendForStart(std::nullopt, saved, true);
  ASSERT_TRUE(choice.has_value());
  EXPECT_EQ(choice->backend, *vulkan_start->vulkan_fallback);
  EXPECT_EQ(choice->source, EditorBackendSource::StartOverride);
  EXPECT_FALSE(choice->vulkan_fallback.has_value());
#if defined(_WIN32) && defined(HAVE_CUDA) && defined(HAVE_OPENCL)
  // The saved fallback of Settings (#1284) is the backend of the override.
  const auto saved_cuda = ChooseEditorBackendForStart(std::nullopt, EditorBackend::Cuda, true);
  ASSERT_TRUE(saved_cuda.has_value());
  EXPECT_EQ(saved_cuda->backend, EditorBackend::Cuda);
  EXPECT_EQ(saved_cuda->source, EditorBackendSource::StartOverride);
#endif
}

// --editor-backend is used as given, with and without an override.
TEST(VulkanStartOverrideRuleTest, CommandLineBackendIsUsedAsGivenWithAndWithoutOverride) {
  for (const bool override_active : {false, true}) {
    for (const EditorBackend given : {EditorBackend::Vulkan, EditorBackend::OpenCl,
                                      EditorBackend::Cuda, EditorBackend::Metal}) {
      const auto choice = ChooseEditorBackendForStart(given, EditorBackend::OpenCl, override_active);
      ASSERT_TRUE(choice.has_value());
      EXPECT_EQ(choice->backend, given);
      EXPECT_EQ(choice->source, EditorBackendSource::CommandLine);
      EXPECT_FALSE(choice->vulkan_fallback.has_value());
    }
  }
}

TEST(VulkanStartOverrideRuleTest, OtherBackendIsTheFallbackOfAVulkanSession) {
  EXPECT_EQ(OtherBackendForSession(EditorBackend::Vulkan, std::nullopt),
            VulkanFallbackBackend(std::nullopt));
  EXPECT_FALSE(OtherBackendForSession(EditorBackend::OpenCl, std::nullopt).has_value());
  EXPECT_FALSE(OtherBackendForSession(EditorBackend::Metal, EditorBackend::Vulkan).has_value());
  EXPECT_FALSE(OtherBackendForSession(EditorBackend::Cuda, std::nullopt).has_value());
}

TEST_F(StartOverrideSettingsTest, StoredOverrideRoundTrips) {
  EXPECT_FALSE(ReadVulkanStartOverride(*settings_).has_value());
  WriteVulkanStartOverride(*settings_, DeviceLostOverride());
  const auto stored = ReadVulkanStartOverride(*settings_);
  ASSERT_TRUE(stored.has_value());
  EXPECT_EQ(stored->category, "device_lost");
  EXPECT_EQ(stored->detail, DeviceLostOverride().detail);
  EXPECT_EQ(stored->driver_identity, kDriver);
  EXPECT_EQ(stored->app_version, kAppVersion);
  // The Settings choice of the fallback is another key; the override does not touch it.
  EXPECT_FALSE(settings_->contains(QStringLiteral("gpu/acceleratorBackend")));
}

TEST_F(StartOverrideSettingsTest, ActiveOverrideStaysAndStartsTheFallback) {
  WriteVulkanStartOverride(*settings_, DeviceLostOverride());
  for (int start = 0; start < 2; ++start) {
    const auto [resolution, choice] = Start(kDriver, kAppVersion);
    EXPECT_EQ(resolution.state, VulkanStartOverrideState::Active);
    EXPECT_TRUE(ReadVulkanStartOverride(*settings_).has_value());
    ASSERT_TRUE(choice.has_value());
    if (VulkanStartWithFallback().has_value()) {
      EXPECT_EQ(choice->source, EditorBackendSource::StartOverride);
      EXPECT_NE(choice->backend, EditorBackend::Vulkan);
    }
  }
}

TEST_F(StartOverrideSettingsTest, NewDriverEndsTheOverride) {
  WriteVulkanStartOverride(*settings_, DeviceLostOverride());
  const auto [resolution, choice] = Start(kNewDriver, kAppVersion);
  EXPECT_EQ(resolution.state, VulkanStartOverrideState::EndedByDriver);
  ASSERT_TRUE(resolution.override_value.has_value());
  EXPECT_EQ(resolution.override_value->category, "device_lost");
  EXPECT_FALSE(ReadVulkanStartOverride(*settings_).has_value());
  ASSERT_TRUE(choice.has_value());
  EXPECT_NE(choice->source, EditorBackendSource::StartOverride);
  const std::string line = VulkanStartOverrideLogLine(resolution);
  EXPECT_NE(line.find("state=ended_by_driver"), std::string::npos);
  EXPECT_NE(line.find("category=device_lost"), std::string::npos);
  EXPECT_NE(line.find(kNewDriver), std::string::npos);
}

TEST_F(StartOverrideSettingsTest, NewApplicationVersionEndsTheOverride) {
  WriteVulkanStartOverride(*settings_, DeviceLostOverride());
  const auto [resolution, choice] = Start(kDriver, "0.3.9");
  EXPECT_EQ(resolution.state, VulkanStartOverrideState::EndedByAppVersion);
  EXPECT_FALSE(ReadVulkanStartOverride(*settings_).has_value());
  ASSERT_TRUE(choice.has_value());
  EXPECT_NE(choice->source, EditorBackendSource::StartOverride);
  EXPECT_NE(VulkanStartOverrideLogLine(resolution).find("state=ended_by_app_version"),
            std::string::npos);
}

TEST_F(StartOverrideSettingsTest, TryVulkanAgainEndsTheOverride) {
  WriteVulkanStartOverride(*settings_, DeviceLostOverride());
  ClearVulkanStartOverride(*settings_);
  const auto [resolution, choice] = Start(kDriver, kAppVersion);
  EXPECT_EQ(resolution.state, VulkanStartOverrideState::None);
  EXPECT_TRUE(VulkanStartOverrideLogLine(resolution).empty());
  ASSERT_TRUE(choice.has_value());
  EXPECT_NE(choice->source, EditorBackendSource::StartOverride);
  if (VulkanStartWithFallback().has_value()) {
    EXPECT_EQ(choice->backend, EditorBackend::Vulkan);
  }
}

TEST_F(StartOverrideSettingsTest, CommandLineStartKeepsAnActiveOverride) {
  WriteVulkanStartOverride(*settings_, DeviceLostOverride());
  const auto [resolution, choice] = Start(kDriver, kAppVersion, EditorBackend::Vulkan);
  EXPECT_EQ(resolution.state, VulkanStartOverrideState::Active);
  ASSERT_TRUE(choice.has_value());
  EXPECT_EQ(choice->backend, EditorBackend::Vulkan);
  EXPECT_EQ(choice->source, EditorBackendSource::CommandLine);
  // The next start without the option uses the override again.
  EXPECT_TRUE(ReadVulkanStartOverride(*settings_).has_value());
}

TEST(GpuDriverIdentityTest, IdentityIsStableWithinOneProcess) {
  EXPECT_EQ(CurrentGpuDriverIdentity(), CurrentGpuDriverIdentity());
  EXPECT_FALSE(CurrentApplicationVersion().empty());
}

}  // namespace
}  // namespace alcedo::editor_rhi
