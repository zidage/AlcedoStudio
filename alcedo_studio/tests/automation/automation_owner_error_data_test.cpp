//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// #1299: the error answer of the headless host and the GUI session names the category of the
// error record of the owner message; alcedo-cli prints it after the error name.

#include <gtest/gtest.h>

#include <QJsonObject>
#include <QString>

#include "ui/alcedo_main/automation/automation_command_support.hpp"

namespace alcedo::automation {
namespace {

TEST(AutomationOwnerErrorDataTest, BackendErrorMessageGivesItsCategoryAndScope) {
  const QString message = QStringLiteral(
      "Render failed: vkQueueSubmit (pipeline queue) failed: VK_ERROR_DEVICE_LOST (-4)");
  const QJsonObject data = AutomationOwnerErrorData(message);
  EXPECT_EQ(data.value("reason").toString(), message);
  EXPECT_EQ(data.value("category").toString(), QStringLiteral("device_lost"));
  EXPECT_EQ(data.value("scope").toString(), QStringLiteral("backend"));
  EXPECT_FALSE(data.value("retry_possible").toBool());
  EXPECT_FALSE(data.contains("ai_denoise_error"));
}

TEST(AutomationOwnerErrorDataTest, OutOfDeviceMemoryAllowsRetry) {
  const QJsonObject data = AutomationOwnerErrorData(
      QStringLiteral("vmaCreateImage failed: VK_ERROR_OUT_OF_DEVICE_MEMORY (-2)"));
  EXPECT_EQ(data.value("category").toString(), QStringLiteral("out_of_device_memory"));
  EXPECT_EQ(data.value("scope").toString(), QStringLiteral("function"));
  EXPECT_TRUE(data.value("retry_possible").toBool());
}

TEST(AutomationOwnerErrorDataTest, AiDenoiseMessageKeepsItsKindAndGetsItsCategory) {
  const QJsonObject data = AutomationOwnerErrorData(
      QStringLiteral("AI Denoise error (model_not_installed): the graph file is absent"));
  EXPECT_EQ(data.value("category").toString(), QStringLiteral("ai_denoise_model_not_installed"));
  EXPECT_EQ(data.value("ai_denoise_error").toObject().value("kind").toString(),
            QStringLiteral("model_not_installed"));
}

TEST(AutomationOwnerErrorDataTest, OtherOwnerMessageIsUnclassified) {
  const QJsonObject data = AutomationOwnerErrorData(QStringLiteral("no project is open"));
  EXPECT_EQ(data.value("category").toString(), QStringLiteral("unclassified"));
  EXPECT_EQ(data.value("scope").toString(), QStringLiteral("function"));
}

}  // namespace
}  // namespace alcedo::automation
