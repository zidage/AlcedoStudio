//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The Vulkan session marker of the GUI start (#1303): a marker present at the start, a marker
// removed after the first editor frame, a marker removed at a clean exit, and a new GPU driver or
// application version. Vulkan is the only start backend (#1409): a start that finds the marker of
// a crashed session reports it and stays on Vulkan.

#include "ui/editor_rhi/vulkan_session_marker.hpp"

#include <gtest/gtest.h>

#include <QSettings>
#include <QTemporaryDir>
#include <optional>
#include <string>

#include "ui/editor_rhi/editor_backend.hpp"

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

class VulkanSessionMarkerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(temp_dir.isValid());
    settings.emplace(temp_dir.filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    if (!VulkanStartsEverySession()) {
      GTEST_SKIP() << "this build has no Vulkan start";
    }
  }

  void TearDown() override { SetEditorFrameShownHandler(nullptr); }

  // The GUI start: choose the backend, then resolve the marker. A start on Vulkan writes its own
  // marker.
  struct StartResult {
    VulkanSessionMarkerResolution marker;
    EditorBackend                 backend = EditorBackend::Vulkan;
  };
  auto Start(const std::string& driver, const std::string& version,
             std::optional<EditorBackend> command_line = std::nullopt) -> StartResult {
    const auto choice = ChooseEditorBackendForStart(command_line, std::nullopt);
    EXPECT_TRUE(choice.has_value());
    StartResult result;
    result.marker  = ResolveVulkanSessionMarker(*settings, *choice, driver, version);
    result.backend = choice->backend;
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

// A start that finds the marker of a crashed session removes it and starts on Vulkan again with a
// marker of its own (#1409): no start moves to another backend.
TEST_F(VulkanSessionMarkerTest, MarkerPresentIsReportedAndTheStartStaysOnVulkan) {
  const StartResult crashed_session = Start(kDriver, kAppVersion);
  ASSERT_EQ(crashed_session.marker.action, VulkanSessionMarkerAction::None);
  ASSERT_EQ(crashed_session.backend, EditorBackend::Vulkan);
  ASSERT_TRUE(ReadVulkanSessionMarker(*settings).has_value());
  // The process ends here without a frame and without a clean exit.

  const StartResult next = Start(kDriver, kAppVersion);
  EXPECT_EQ(next.marker.state, VulkanSessionMarkerState::Crashed);
  EXPECT_EQ(next.marker.action, VulkanSessionMarkerAction::Removed);
  ASSERT_TRUE(next.marker.marker.has_value());
  EXPECT_EQ(next.backend, EditorBackend::Vulkan);
  // The next start on Vulkan writes its own marker.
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

  // A crash after the first frame is not a start condition.
  const StartResult next = Start(kDriver, kAppVersion);
  EXPECT_EQ(next.marker.action, VulkanSessionMarkerAction::None);
  EXPECT_EQ(next.backend, EditorBackend::Vulkan);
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

  ClearVulkanSessionMarker(*settings);
  WriteVulkanSessionMarker(*settings, Marker());
  const StartResult new_version = Start(kDriver, kNewVersion);
  EXPECT_EQ(new_version.marker.state, VulkanSessionMarkerState::EndedByAppVersion);
  EXPECT_EQ(new_version.marker.action, VulkanSessionMarkerAction::Removed);
  EXPECT_EQ(new_version.backend, EditorBackend::Vulkan);
}

// --editor-backend is used as given: the marker stays, and the next start without it reports it.
TEST_F(VulkanSessionMarkerTest, CommandLineStartKeepsTheMarker) {
  ClearVulkanSessionMarker(*settings);
  {
    // A stored marker of a crashed session, read by a start with --editor-backend=vulkan; the
    // marker rule runs before the start writes its own marker.
    WriteVulkanSessionMarker(*settings, Marker());
    const auto choice = ChooseEditorBackendForStart(EditorBackend::Vulkan, std::nullopt);
    ASSERT_TRUE(choice.has_value());
    const auto resolution = ResolveVulkanSessionMarker(*settings, *choice, kDriver, kAppVersion);
    EXPECT_EQ(resolution.action, VulkanSessionMarkerAction::Kept);
    EXPECT_TRUE(ReadVulkanSessionMarker(*settings).has_value());
  }

  const StartResult next = Start(kDriver, kAppVersion);
  EXPECT_EQ(next.marker.state, VulkanSessionMarkerState::Crashed);
  EXPECT_EQ(next.marker.action, VulkanSessionMarkerAction::Removed);
  EXPECT_EQ(next.backend, EditorBackend::Vulkan);
}

TEST_F(VulkanSessionMarkerTest, LogLineNamesStateAndAction) {
  EXPECT_TRUE(
      VulkanSessionMarkerLogLine(VulkanSessionMarkerResolution{}, kDriver, kAppVersion).empty());
  WriteVulkanSessionMarker(*settings, Marker());
  const StartResult start = Start(kDriver, kAppVersion);
  const std::string line  = VulkanSessionMarkerLogLine(start.marker, kDriver, kAppVersion);
  EXPECT_EQ(line.rfind("editor.backend.session_marker state=crashed action=removed "
                       "started_at=2026-12-01T09:30:00Z pid=4242",
                       0),
            0U);
}

}  // namespace
}  // namespace alcedo::editor_rhi
