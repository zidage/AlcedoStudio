//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The place that receives the error records and selects their display position (#1299).

#include "ui/alcedo_main/album_backend/error_record_service.hpp"

#include <gtest/gtest.h>

#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <string>

namespace alcedo::ui {
namespace {

/// Records the service messages that the service sets.
class RecordingStatusSink final : public IUiStatusSink {
 public:
  void SetServiceMessage(const i18n::LocalizedText& message) override {
    messages.push_back(message.Render());
  }
  void        SetTaskState(const i18n::LocalizedText& /*status*/, int /*progress*/,
                           bool /*cancelVisible*/) override {}
  void        ScheduleIdleTaskStateReset(int /*delayMs*/) override {}

  QStringList messages;
};

auto ThumbnailRecord(const std::string& message) -> ErrorRecord {
  return ErrorRecordFromMessage(message, ErrorScope::Photo);
}

TEST(ErrorRecordServiceTest, FiveHundredThumbnailReportsOfOneBackendErrorShowOneDialog) {
  RecordingStatusSink status;
  ErrorRecordService  service(&status);
  QSignalSpy          dialog_changes(&service, &ErrorRecordService::BackendErrorChanged);

  for (int i = 0; i < 500; ++i) {
    const auto position = service.Report(ThumbnailRecord(
        "Thumbnail render failed: vkQueueSubmit failed: VK_ERROR_DEVICE_LOST (-4) #" +
        std::to_string(i)));
    EXPECT_EQ(position, ErrorDisplayPosition::BackendDialog);
  }

  EXPECT_EQ(dialog_changes.count(), 1);
  EXPECT_TRUE(service.backend_error_visible());
  EXPECT_EQ(service.backend_error_category(), QStringLiteral("device_lost"));
  EXPECT_TRUE(service.backend_error_detail().endsWith(QStringLiteral("#0")));
  EXPECT_FALSE(service.backend_error_title().isEmpty());
  EXPECT_EQ(service.waiting_backend_count(), 0U);
  // A backend record never reaches the service message.
  EXPECT_TRUE(status.messages.isEmpty());

  // Closed, the category does not show again in the session.
  service.dismissBackendError();
  EXPECT_FALSE(service.backend_error_visible());
  service.Report(ThumbnailRecord("vkQueueSubmit failed: VK_ERROR_DEVICE_LOST (-4)"));
  EXPECT_FALSE(service.backend_error_visible());
}

TEST(ErrorRecordServiceTest, SecondBackendCategoryWaitsForTheFirstDialog) {
  ErrorRecordService service(nullptr);
  service.Report(MakeErrorRecord(ErrorCategory::KernelMissing, "kernel"));
  service.Report(MakeErrorRecord(ErrorCategory::DeviceLost, "lost"));
  service.Report(MakeErrorRecord(ErrorCategory::KernelMissing, "kernel again"));

  ASSERT_TRUE(service.backend_error_visible());
  EXPECT_EQ(service.backend_error_category(), QStringLiteral("kernel_missing"));
  EXPECT_EQ(service.waiting_backend_count(), 1U);

  service.dismissBackendError();
  ASSERT_TRUE(service.backend_error_visible());
  EXPECT_EQ(service.backend_error_category(), QStringLiteral("device_lost"));
  EXPECT_EQ(service.backend_error_detail(), QStringLiteral("lost"));

  service.dismissBackendError();
  EXPECT_FALSE(service.backend_error_visible());
  EXPECT_EQ(service.waiting_backend_count(), 0U);
}

TEST(ErrorRecordServiceTest, FunctionRecordGoesToServiceMessageUnlessThePathShowsIt) {
  RecordingStatusSink status;
  ErrorRecordService  service(&status);
  QSignalSpy          notices(&service, &ErrorRecordService::functionErrorReported);

  const auto          out_of_memory =
      ErrorRecordFromMessage("vmaCreateImage failed: VK_ERROR_OUT_OF_DEVICE_MEMORY (-2)");
  EXPECT_EQ(service.Report(out_of_memory), ErrorDisplayPosition::TaskOrServiceMessage);
  ASSERT_EQ(status.messages.size(), 1);
  EXPECT_EQ(status.messages.front(), ErrorRecordTitle(out_of_memory).Render());
  ASSERT_EQ(notices.count(), 1);
  EXPECT_EQ(notices.front().front().toString(), status.messages.front());

  // The AI Denoise alert and the comparison view show their records themselves.
  service.Report(out_of_memory, FunctionErrorDisplay::ReportingPath);
  EXPECT_EQ(status.messages.size(), 1);
  EXPECT_EQ(notices.count(), 1);

  // An unclassified function record has no title: the message is its detail.
  service.Report(ErrorRecordFromMessage("Export target folder is read-only."));
  ASSERT_EQ(status.messages.size(), 2);
  EXPECT_EQ(status.messages.back(), QStringLiteral("Export target folder is read-only."));
  EXPECT_FALSE(service.backend_error_visible());
}

TEST(ErrorRecordServiceTest, BurstOfOneFunctionCategoryGivesOneNotice) {
  RecordingStatusSink status;
  ErrorRecordService  service(&status);
  QSignalSpy          notices(&service, &ErrorRecordService::functionErrorReported);

  for (int i = 0; i < 500; ++i) {
    service.Report(ThumbnailRecord("vmaCreateImage failed: VK_ERROR_OUT_OF_DEVICE_MEMORY (-2)"));
  }
  EXPECT_EQ(notices.count(), 1);
  EXPECT_EQ(status.messages.size(), 1);

  // Another category gives its own notice.
  service.Report(ThumbnailRecord("vkResetFences failed: VK_ERROR_UNKNOWN (-13)"));
  EXPECT_EQ(notices.count(), 2);
}

TEST(ErrorRecordServiceTest, PhotoRecordStaysOnThePhoto) {
  RecordingStatusSink status;
  ErrorRecordService  service(&status);
  QSignalSpy          notices(&service, &ErrorRecordService::functionErrorReported);

  EXPECT_EQ(service.Report(ThumbnailRecord("LibRaw: unsupported file format")),
            ErrorDisplayPosition::OnPhoto);
  EXPECT_EQ(service.Report(ErrorRecordFromMessage(
                "Develop color transform failed (singular_camera_matrix): singular camera matrix")),
            ErrorDisplayPosition::OnPhoto);
  EXPECT_TRUE(status.messages.isEmpty());
  EXPECT_EQ(notices.count(), 0);
  EXPECT_FALSE(service.backend_error_visible());
}

// Retry (#1300): a backend record with a possible retry closes and can show again; a record
// without one stays.
TEST(ErrorRecordServiceTest, RetryLetsTheCategoryShowAgain) {
  ErrorRecordService service(nullptr);
  ErrorRecord        record = MakeErrorRecord(ErrorCategory::DeviceLost, "device lost");
  service.retryBackendError();  // no dialog: no effect
  service.Report(record);
  ASSERT_TRUE(service.backend_error_visible());
  ASSERT_FALSE(service.backend_error_retry_possible());
  service.retryBackendError();
  EXPECT_TRUE(service.backend_error_visible());
  service.dismissBackendError();

  record.category       = ErrorCategory::StartCheckFailed;
  record.retry_possible = true;
  service.Report(record);
  ASSERT_TRUE(service.backend_error_visible());
  service.retryBackendError();
  EXPECT_FALSE(service.backend_error_visible());
  service.Report(record);
  EXPECT_TRUE(service.backend_error_visible());
  EXPECT_EQ(service.backend_error_category(), QStringLiteral("start_check_failed"));
}

// #1302: the record of a start that runs on the fallback backend gives the dialog Continue and
// Try Vulkan Again; a record of a Vulkan session keeps Quit and Use <backend> and Restart.
TEST(ErrorRecordServiceTest, StartFallbackRecordIsMarkedAtStart) {
  ErrorRecordService service(nullptr);
  EXPECT_FALSE(service.backend_error_at_start());
  service.Report(MakeErrorRecord(ErrorCategory::DeviceLost, "device lost"));
  EXPECT_FALSE(service.backend_error_at_start());
  service.Report(MakeErrorRecord(ErrorCategory::StartCheckFailed, "check crashed"));
  service.dismissBackendError();
  ASSERT_EQ(service.backend_error_category(), QStringLiteral("start_check_failed"));
  EXPECT_TRUE(service.backend_error_at_start());
  service.dismissBackendError();
  EXPECT_FALSE(service.backend_error_at_start());
}

// #1304: the QML form of a record has the tokens, the title of its category, the detail, and the
// retry. An unclassified record of the function scope has no title of its own and uses its detail.
TEST(ErrorRecordServiceTest, VariantHasTheTitleOfTheCategoryOrTheDetail) {
  const QVariantMap memory = ErrorRecordVariant(
      ErrorRecordFromMessage("vkAllocateMemory failed: VK_ERROR_OUT_OF_DEVICE_MEMORY (-2)"));
  EXPECT_EQ(memory.value(QStringLiteral("category")).toString(),
            QStringLiteral("out_of_device_memory"));
  EXPECT_EQ(memory.value(QStringLiteral("scope")).toString(), QStringLiteral("function"));
  EXPECT_EQ(memory.value(QStringLiteral("title")).toString(),
            QStringLiteral("The GPU is out of memory"));
  EXPECT_TRUE(memory.value(QStringLiteral("retryPossible")).toBool());

  const QVariantMap unknown = ErrorRecordVariant(ErrorRecordFromMessage("disk read failed"));
  EXPECT_EQ(unknown.value(QStringLiteral("title")).toString(), QStringLiteral("disk read failed"));
  EXPECT_EQ(unknown.value(QStringLiteral("detail")).toString(), QStringLiteral("disk read failed"));

  const QVariantMap photo =
      ErrorRecordVariant(ErrorRecordFromMessage("disk read failed", ErrorScope::Photo));
  EXPECT_EQ(photo.value(QStringLiteral("title")).toString(),
            QStringLiteral("This photo cannot be rendered"));
  EXPECT_EQ(photo.value(QStringLiteral("detail")).toString(), QStringLiteral("disk read failed"));
}

}  // namespace
}  // namespace alcedo::ui
