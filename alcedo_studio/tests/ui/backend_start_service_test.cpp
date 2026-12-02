//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// "Use <backend> and Restart" of the backend error dialog and "Try Vulkan Again" of Settings >
// Acceleration (#1300).

#include "ui/alcedo_main/album_backend/backend_start_service.hpp"

#include <gtest/gtest.h>

#include <QSettings>
#include <QSignalSpy>
#include <QStringList>
#include <QTemporaryDir>

#include "ui/alcedo_main/album_backend/error_record_service.hpp"
#include "ui/editor_rhi/editor_backend.hpp"
#include "ui/editor_rhi/editor_backend_start_override.hpp"
#include "utils/diagnostics/error_record.hpp"

namespace alcedo::ui {
namespace {

class BackendStartServiceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(dir_.isValid());
    // QSettings{} of the service reads an INI file in the temp directory of this test.
    previous_format_ = QSettings::defaultFormat();
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir_.path());
    QSettings{}.clear();
  }
  void TearDown() override {
    QSettings{}.clear();
    QSettings::setDefaultFormat(previous_format_);
  }

  QTemporaryDir     dir_;
  QSettings::Format previous_format_ = QSettings::NativeFormat;
};

TEST(BackendStartServiceArgumentsTest, RestartLeavesOutTheBackendAndTheTestSwitch) {
  const QStringList arguments = {
      QStringLiteral("C:/Alcedo/alcedo_main.exe"), QStringLiteral("--editor-backend"),
      QStringLiteral("vulkan"),                    QStringLiteral("--font=C:/fonts/a.ttf"),
      QStringLiteral("--editor-backend=opencl"),   QStringLiteral("--test-error-record"),
      QStringLiteral("device_lost"),               QStringLiteral("--test-error-record=kernel_missing"),
      QStringLiteral("D:/photos/project.alcd"),
  };
  EXPECT_EQ(BackendStartService::RestartArguments(arguments),
            (QStringList{QStringLiteral("--font=C:/fonts/a.ttf"),
                         QStringLiteral("D:/photos/project.alcd")}));
  EXPECT_TRUE(BackendStartService::RestartArguments({QStringLiteral("alcedo_main")}).isEmpty());
}

TEST_F(BackendStartServiceTest, UseOtherBackendWritesTheOverrideOfTheShownRecord) {
  editor_rhi::SetActiveEditorBackend(editor_rhi::EditorBackend::Vulkan);
  const auto other = editor_rhi::VulkanFallbackBackend(std::nullopt);
  if (!other.has_value()) {
    GTEST_SKIP() << "No fallback backend of Vulkan in this build.";
  }
  ErrorRecordService  records(nullptr);
  BackendStartService service(&records);
  EXPECT_EQ(service.other_backend_name(), BackendStartService::BackendDisplayName(*other));
  EXPECT_FALSE(service.override_active());
  // No backend dialog shows: nothing to write.
  EXPECT_FALSE(service.useOtherBackend());

  const ErrorRecord record =
      MakeErrorRecord(ErrorCategory::DeviceLost, "vkQueueSubmit failed: VK_ERROR_DEVICE_LOST (-4)");
  records.Report(record);
  ASSERT_TRUE(records.backend_error_visible());
  QSignalSpy override_changes(&service, &BackendStartService::OverrideChanged);
  ASSERT_TRUE(service.useOtherBackend());
  EXPECT_GE(override_changes.count(), 1);
  EXPECT_TRUE(service.override_active());
  EXPECT_EQ(service.override_reason(), ErrorRecordTitle(record).Render());
  EXPECT_FALSE(service.restart_requested());

  QSettings  settings;
  const auto stored = editor_rhi::ReadVulkanStartOverride(settings);
  ASSERT_TRUE(stored.has_value());
  EXPECT_EQ(stored->category, "device_lost");
  EXPECT_EQ(stored->detail, record.detail);
  EXPECT_EQ(stored->driver_identity, editor_rhi::CurrentGpuDriverIdentity());
  EXPECT_EQ(stored->app_version, editor_rhi::CurrentApplicationVersion());
  // The next start of this computer and this build uses the fallback backend.
  const auto resolution = editor_rhi::ResolveVulkanStartOverrideForStart(settings);
  EXPECT_EQ(resolution.state, editor_rhi::VulkanStartOverrideState::Active);

  service.requestRestart();
  EXPECT_TRUE(service.restart_requested());
}

TEST_F(BackendStartServiceTest, SessionOnAnotherBackendHasNoOtherBackend) {
  editor_rhi::SetActiveEditorBackend(editor_rhi::EditorBackend::OpenCl);
  ErrorRecordService  records(nullptr);
  BackendStartService service(&records);
  records.Report(MakeErrorRecord(ErrorCategory::KernelMissing, "kernel inventory missing"));
  ASSERT_TRUE(records.backend_error_visible());
  EXPECT_TRUE(service.other_backend_name().isEmpty());
  EXPECT_FALSE(service.useOtherBackend());
  QSettings settings;
  EXPECT_FALSE(editor_rhi::ReadVulkanStartOverride(settings).has_value());
}

TEST_F(BackendStartServiceTest, TryVulkanAgainRemovesTheOverride) {
  {
    QSettings settings;
    editor_rhi::WriteVulkanStartOverride(
        settings, editor_rhi::VulkanStartOverride{"kernel_missing", "kernel inventory missing",
                                                  editor_rhi::CurrentGpuDriverIdentity(),
                                                  editor_rhi::CurrentApplicationVersion()});
  }
  // The session runs on the fallback backend of the override.
  editor_rhi::SetActiveEditorBackend(editor_rhi::EditorBackend::OpenCl);
  BackendStartService service(nullptr);
  ASSERT_TRUE(service.override_active());
  EXPECT_EQ(service.override_reason(),
            ErrorRecordTitle(MakeErrorRecord(ErrorCategory::KernelMissing, {})).Render());
  EXPECT_FALSE(service.restart_needed());

  service.tryVulkanAgain();
  EXPECT_FALSE(service.override_active());
  EXPECT_TRUE(service.override_reason().isEmpty());
  EXPECT_TRUE(service.restart_needed());
  QSettings settings;
  EXPECT_FALSE(editor_rhi::ReadVulkanStartOverride(settings).has_value());
}

TEST_F(BackendStartServiceTest, UnknownCategoryShowsTheOriginalText) {
  {
    QSettings settings;
    editor_rhi::WriteVulkanStartOverride(
        settings, editor_rhi::VulkanStartOverride{"category_of_a_later_release", "the GPU failed",
                                                  editor_rhi::CurrentGpuDriverIdentity(),
                                                  editor_rhi::CurrentApplicationVersion()});
  }
  BackendStartService service(nullptr);
  EXPECT_EQ(service.override_reason(), QStringLiteral("the GPU failed"));
}

}  // namespace
}  // namespace alcedo::ui
