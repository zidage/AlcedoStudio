//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The Vulkan session marker of the GUI start (#1303): a marker present at the start, a marker
// removed after the first editor frame, a marker removed at a clean exit, and a new GPU driver or
// application version.

#include "ui/editor_rhi/vulkan_session_marker.hpp"

#include <gtest/gtest.h>

#include <QSettings>
#include <QTemporaryDir>
#include <optional>
#include <string>

#include "ui/editor_rhi/editor_backend.hpp"
#include "ui/editor_rhi/editor_backend_start_override.hpp"

namespace alcedo::editor_rhi {
namespace {

constexpr auto kDriver     = "NVIDIA GeForce RTX 3080 [10de:2206] 32.0.15.6094";
constexpr auto kNewDriver  = "NVIDIA GeForce RTX 3080 [10de:2206] 32.0.15.6614";
constexpr auto kAppVersion = "0.3.8";
constexpr auto kNewVersion = "0.3.9";

auto           Marker(const std::string& driver = kDriver, const std::string& version = kAppVersion)
    -> VulkanSessionMarker {
  return VulkanSessionMarker{driver, version, "2026-12-01T09:30:00Z", 4242};
}

#if defined(_WIN32)
const std::optional<EditorBackend> kSaved = std::nullopt;
#else
const std::optional<EditorBackend> kSaved = EditorBackend::Vulkan;
#endif

class VulkanSessionMarkerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(temp_dir.isValid());
    settings.emplace(temp_dir.filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    const auto choice = ChooseEditorBackendForStart(std::nullopt, kSaved, false);
    if (!choice.has_value() || choice->backend != EditorBackend::Vulkan ||
        !choice->vulkan_fallback.has_value()) {
      GTEST_SKIP() << "this build has no Vulkan start with a fallback backend";
    }
  }

  void TearDown() override { SetEditorFrameShownHandler(nullptr); }

  // The GUI start: resolve the start override, choose the backend, then resolve the marker. A start
  // that stays on Vulkan writes its own marker.
  struct StartResult {
    VulkanSessionMarkerResolution marker;
    EditorBackend                 backend = EditorBackend::Vulkan;
    EditorBackendSource           source  = EditorBackendSource::Default;
  };
  auto Start(const std::string& driver, const std::string& version,
             std::optional<EditorBackend> command_line = std::nullopt) -> StartResult {
    const auto override_state = ResolveVulkanStartOverride(*settings, driver, version).state;
    const auto choice =
        ChooseEditorBackendForStart(command_line, command_line.has_value() ? std::nullopt : kSaved,
                                    override_state == VulkanStartOverrideState::Active);
    EXPECT_TRUE(choice.has_value());
    StartResult result;
    result.marker  = ResolveVulkanSessionMarker(*settings, *choice, driver, version);
    result.backend = choice->backend;
    result.source  = choice->source;
    if (result.marker.action == VulkanSessionMarkerAction::UseFallback) {
      result.backend = *choice->vulkan_fallback;
    }
    if (result.backend == EditorBackend::Vulkan) {
      WriteVulkanSessionMarker(*settings, VulkanSessionMarkerForThisProcess(driver, version));
    }
    return result;
  }

  QTemporaryDir            temp_dir;
  std::optional<QSettings> settings;
};

TEST(VulkanSessionMarkerRuleTest, StateFollowsDriverAndApplicationVersion) {
  EXPECT_EQ(EvaluateVulkanSessionMarker(std::nullopt, kDriver, kAppVersion),
            VulkanSessionMarkerState::None);
  EXPECT_EQ(EvaluateVulkanSessionMarker(Marker(), kDriver, kAppVersion),
            VulkanSessionMarkerState::Crashed);
  EXPECT_EQ(EvaluateVulkanSessionMarker(Marker(), kNewDriver, kAppVersion),
            VulkanSessionMarkerState::EndedByDriver);
  EXPECT_EQ(EvaluateVulkanSessionMarker(Marker(), kDriver, kNewVersion),
            VulkanSessionMarkerState::EndedByAppVersion);
  // A driver change is checked first.
  EXPECT_EQ(EvaluateVulkanSessionMarker(Marker(), kNewDriver, kNewVersion),
            VulkanSessionMarkerState::EndedByDriver);
}

TEST(VulkanSessionMarkerRuleTest, DetailNamesTheSessionAndTheDriver) {
  const std::string detail = PreviousSessionCrashedDetail(Marker());
  EXPECT_NE(detail.find("2026-12-01T09:30:00Z"), std::string::npos);
  EXPECT_NE(detail.find("process 4242"), std::string::npos);
  EXPECT_NE(detail.find(kDriver), std::string::npos);
  EXPECT_NE(detail.find(kAppVersion), std::string::npos);
}

TEST_F(VulkanSessionMarkerTest, StorageRoundTrips) {
  EXPECT_FALSE(ReadVulkanSessionMarker(*settings).has_value());
  WriteVulkanSessionMarker(*settings, Marker());
  const auto stored = ReadVulkanSessionMarker(*settings);
  ASSERT_TRUE(stored.has_value());
  EXPECT_EQ(stored->driver_identity, kDriver);
  EXPECT_EQ(stored->app_version, kAppVersion);
  EXPECT_EQ(stored->started_at, "2026-12-01T09:30:00Z");
  EXPECT_EQ(stored->process_id, 4242U);
  ClearVulkanSessionMarker(*settings);
  EXPECT_FALSE(ReadVulkanSessionMarker(*settings).has_value());
}

// A start that finds the marker uses the fallback backend and writes the start override, so the
// starts after it stay on the fallback backend until "Try Vulkan Again".
TEST_F(VulkanSessionMarkerTest, MarkerPresentStartsOnTheFallbackBackend) {
  const StartResult crashed_session = Start(kDriver, kAppVersion);
  ASSERT_EQ(crashed_session.marker.action, VulkanSessionMarkerAction::None);
  ASSERT_EQ(crashed_session.backend, EditorBackend::Vulkan);
  ASSERT_TRUE(ReadVulkanSessionMarker(*settings).has_value());
  // The process ends here without a frame and without a clean exit.

  const StartResult next = Start(kDriver, kAppVersion);
  EXPECT_EQ(next.marker.state, VulkanSessionMarkerState::Crashed);
  EXPECT_EQ(next.marker.action, VulkanSessionMarkerAction::UseFallback);
  EXPECT_NE(next.backend, EditorBackend::Vulkan);
  EXPECT_FALSE(ReadVulkanSessionMarker(*settings).has_value());
  const auto stored_override = ReadVulkanStartOverride(*settings);
  ASSERT_TRUE(stored_override.has_value());
  EXPECT_EQ(stored_override->category, "previous_session_crashed");
  EXPECT_EQ(stored_override->driver_identity, kDriver);
  EXPECT_EQ(stored_override->app_version, kAppVersion);
  ASSERT_TRUE(next.marker.written_override.has_value());
  EXPECT_EQ(stored_override->detail, next.marker.written_override->detail);

  const StartResult after = Start(kDriver, kAppVersion);
  EXPECT_EQ(after.marker.action, VulkanSessionMarkerAction::None);
  EXPECT_EQ(after.source, EditorBackendSource::StartOverride);
  EXPECT_NE(after.backend, EditorBackend::Vulkan);

  // "Try Vulkan Again" removes the override: the next start is on Vulkan with a new marker.
  ClearVulkanStartOverride(*settings);
  const StartResult again = Start(kDriver, kAppVersion);
  EXPECT_EQ(again.backend, EditorBackend::Vulkan);
  EXPECT_TRUE(ReadVulkanSessionMarker(*settings).has_value());
}

TEST_F(VulkanSessionMarkerTest, FirstFrameRemovesTheMarker) {
  ASSERT_EQ(Start(kDriver, kAppVersion).backend, EditorBackend::Vulkan);
  int handler_runs = 0;
  SetEditorFrameShownHandler([this, &handler_runs]() {
    ++handler_runs;
    ClearVulkanSessionMarker(*settings);
  });
  NoteEditorFrameShown();
  EXPECT_FALSE(ReadVulkanSessionMarker(*settings).has_value());
  // The handler runs for the first frame only.
  NoteEditorFrameShown();
  EXPECT_EQ(handler_runs, 1);

  // A crash after the first frame is not a start condition: the next start is on Vulkan.
  const StartResult next = Start(kDriver, kAppVersion);
  EXPECT_EQ(next.marker.action, VulkanSessionMarkerAction::None);
  EXPECT_EQ(next.backend, EditorBackend::Vulkan);
  EXPECT_FALSE(ReadVulkanStartOverride(*settings).has_value());
}

TEST_F(VulkanSessionMarkerTest, CleanExitWithoutAPhotoRemovesTheMarker) {
  ASSERT_EQ(Start(kDriver, kAppVersion).backend, EditorBackend::Vulkan);
  // A failed exit and a session that opened a photo without a frame keep the marker.
  EXPECT_FALSE(ClearVulkanSessionMarkerAtExit(*settings, 1, false));
  EXPECT_FALSE(ClearVulkanSessionMarkerAtExit(*settings, 0, true));
  EXPECT_TRUE(ReadVulkanSessionMarker(*settings).has_value());

  EXPECT_TRUE(ClearVulkanSessionMarkerAtExit(*settings, 0, false));
  EXPECT_FALSE(ReadVulkanSessionMarker(*settings).has_value());
  EXPECT_FALSE(ClearVulkanSessionMarkerAtExit(*settings, 0, false));

  const StartResult next = Start(kDriver, kAppVersion);
  EXPECT_EQ(next.marker.action, VulkanSessionMarkerAction::None);
  EXPECT_EQ(next.backend, EditorBackend::Vulkan);
}

TEST_F(VulkanSessionMarkerTest, NewDriverOrVersionEndsTheMarker) {
  WriteVulkanSessionMarker(*settings, Marker());
  const StartResult new_driver = Start(kNewDriver, kAppVersion);
  EXPECT_EQ(new_driver.marker.state, VulkanSessionMarkerState::EndedByDriver);
  EXPECT_EQ(new_driver.marker.action, VulkanSessionMarkerAction::Removed);
  EXPECT_EQ(new_driver.backend, EditorBackend::Vulkan);
  EXPECT_FALSE(ReadVulkanStartOverride(*settings).has_value());

  ClearVulkanSessionMarker(*settings);
  WriteVulkanSessionMarker(*settings, Marker());
  const StartResult new_version = Start(kDriver, kNewVersion);
  EXPECT_EQ(new_version.marker.state, VulkanSessionMarkerState::EndedByAppVersion);
  EXPECT_EQ(new_version.marker.action, VulkanSessionMarkerAction::Removed);
  EXPECT_EQ(new_version.backend, EditorBackend::Vulkan);
  EXPECT_FALSE(ReadVulkanStartOverride(*settings).has_value());
}

// --editor-backend is used as given: the marker stays for the next start without it.
TEST_F(VulkanSessionMarkerTest, CommandLineStartKeepsTheMarker) {
  WriteVulkanSessionMarker(*settings, Marker());
  const auto other = VulkanFallbackBackend(kSaved);
  ASSERT_TRUE(other.has_value());
  const StartResult command_line = Start(kDriver, kAppVersion, *other);
  EXPECT_EQ(command_line.marker.action, VulkanSessionMarkerAction::Kept);
  EXPECT_EQ(command_line.backend, *other);
  EXPECT_TRUE(ReadVulkanSessionMarker(*settings).has_value());
  EXPECT_FALSE(ReadVulkanStartOverride(*settings).has_value());

  const StartResult next = Start(kDriver, kAppVersion);
  EXPECT_EQ(next.marker.action, VulkanSessionMarkerAction::UseFallback);
}

// A start on the fallback backend of an active override is not a Vulkan start: it removes the
// marker, so "Try Vulkan Again" does not find it later.
TEST_F(VulkanSessionMarkerTest, StartOnAnActiveOverrideRemovesTheMarker) {
  WriteVulkanStartOverride(*settings,
                           VulkanStartOverride{"device_lost", "lost", kDriver, kAppVersion});
  WriteVulkanSessionMarker(*settings, Marker());
  const StartResult start = Start(kDriver, kAppVersion);
  EXPECT_EQ(start.marker.action, VulkanSessionMarkerAction::Removed);
  EXPECT_EQ(start.source, EditorBackendSource::StartOverride);
  EXPECT_FALSE(ReadVulkanSessionMarker(*settings).has_value());
  const auto stored_override = ReadVulkanStartOverride(*settings);
  ASSERT_TRUE(stored_override.has_value());
  EXPECT_EQ(stored_override->category, "device_lost");
}

TEST_F(VulkanSessionMarkerTest, LogLineNamesStateAndAction) {
  EXPECT_TRUE(
      VulkanSessionMarkerLogLine(VulkanSessionMarkerResolution{}, kDriver, kAppVersion).empty());
  WriteVulkanSessionMarker(*settings, Marker());
  const StartResult start = Start(kDriver, kAppVersion);
  const std::string line  = VulkanSessionMarkerLogLine(start.marker, kDriver, kAppVersion);
  EXPECT_EQ(line.rfind("editor.backend.session_marker state=crashed action=use_fallback "
                       "started_at=2026-12-01T09:30:00Z pid=4242",
                       0),
            0U);
}

}  // namespace
}  // namespace alcedo::editor_rhi
