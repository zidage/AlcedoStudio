//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

/// @file editor_comparison_view_qml_test.cpp
/// @brief Production EditorComparisonView.qml (the captions and divider over the photo slots of
///        the viewport, #1326 step 3) and EditorComparisonPanel.qml.

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QPointF>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStringList>
#include <QTest>
#include <QUrl>
#include <filesystem>
#include <memory>

#include "ui/alcedo_main/app_theme.hpp"

namespace alcedo::ui::test {
namespace {

auto ComparisonQmlDirectory() -> QString {
  return QString::fromStdString(
      (std::filesystem::path(ALCEDO_TEST_SRC_DIR) / "ui" / "alcedo_main" / "qml").string());
}

// The view under a host that writes the requested divider position back, as the comparison
// owner does.
constexpr auto kViewHost = R"(
import QtQuick
EditorComparisonView {
    width: 900
    height: 600
    onDividerPositionRequested: function (position) { dividerPosition = position }
}
)";

class ComparisonQmlHarness {
 public:
  ComparisonQmlHarness(const char* host_source, const char* host_file_name) {
    AppTheme::RegisterFonts();
    AppTheme::Instance().setReduceMotion(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    engine_.addImportPath(QStringLiteral("qrc:/"));
    engine_.addImportPath(ComparisonQmlDirectory());
    engine_.rootContext()->setContextProperty(QStringLiteral("appTheme"), &AppTheme::Instance());

    QQmlComponent component(&engine_);
    component.setData(QByteArray(host_source),
                      QUrl::fromLocalFile(ComparisonQmlDirectory() + "/" + host_file_name));
    root_.reset(qobject_cast<QQuickItem*>(component.create()));
    if (!root_) {
      QStringList text;
      for (const auto& error : component.errors()) {
        text.push_back(error.toString());
      }
      errors_ = text.join('\n');
      return;
    }
    root_->setParentItem(window_.contentItem());
    window_.resize(static_cast<int>(root_->width()), static_cast<int>(root_->height()));
    window_.show();
    (void)QTest::qWaitForWindowExposed(&window_);
  }

  ~ComparisonQmlHarness() { root_.reset(); }

  auto root() const -> QQuickItem* { return root_.get(); }
  auto window() -> QQuickWindow* { return &window_; }
  auto errors() const -> QString { return errors_; }

  template <typename T = QQuickItem>
  auto find(const QString& name) const -> T* {
    return root_ ? root_->findChild<T*>(name) : nullptr;
  }

 private:
  QQmlEngine                  engine_;
  QQuickWindow                window_;
  std::unique_ptr<QQuickItem> root_;
  QString                     errors_;
};

/// Window position of the center of @p item.
auto CenterInWindow(QQuickItem* item) -> QPoint {
  return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
}

}  // namespace

// Until the pair is presented, the cover hides the viewport and shows the status; a presented
// pair shows the captions and the divider over the photo slots instead.
TEST(EditorComparisonViewQmlTest, CoverHidesTheViewportUntilThePairIsPresented) {
  ComparisonQmlHarness harness(kViewHost, "EditorComparisonViewHost.qml");
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* view    = harness.root();
  auto* cover   = harness.find(QStringLiteral("editorComparisonCover"));
  auto* status  = harness.find(QStringLiteral("editorComparisonStatusText"));
  auto* divider = harness.find(QStringLiteral("editorComparisonDivider"));
  auto* first   = harness.find(QStringLiteral("editorComparisonFirstCaption"));
  ASSERT_TRUE(cover && status && divider && first);

  view->setProperty("status", QStringLiteral("loading"));
  EXPECT_TRUE(cover->isVisible());
  EXPECT_TRUE(status->isVisible());
  EXPECT_EQ(status->property("text").toString(), QStringLiteral("Rendering comparison images"));
  EXPECT_FALSE(divider->isVisible());
  EXPECT_FALSE(first->isVisible());

  view->setProperty("status", QStringLiteral("failed"));
  view->setProperty("errorText", QStringLiteral("This photo cannot be rendered"));
  EXPECT_TRUE(cover->isVisible());
  EXPECT_EQ(status->property("text").toString(), QStringLiteral("This photo cannot be rendered"));

  view->setProperty("status", QStringLiteral("ready"));
  EXPECT_FALSE(cover->isVisible());
  EXPECT_FALSE(status->isVisible());
  EXPECT_TRUE(divider->isVisible());
  EXPECT_TRUE(first->isVisible());

  // Side by side has no divider.
  view->setProperty("displayMode", QStringLiteral("complete"));
  EXPECT_FALSE(divider->isVisible());
}

// Dragging the grip requests the divider position as a fraction of the view, which is the
// fraction ViewportSlotLayout::divider_position of the viewport takes.
TEST(EditorComparisonViewQmlTest, DividerGripRequestsThePositionAsAFractionOfTheView) {
  ComparisonQmlHarness harness(kViewHost, "EditorComparisonViewHost.qml");
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto* view = harness.root();
  view->setProperty("status", QStringLiteral("ready"));
  auto* grip = harness.find(QStringLiteral("editorComparisonDividerGrip"));
  ASSERT_NE(grip, nullptr);
  QSignalSpy requests(view, SIGNAL(dividerPositionRequested(double)));

  const QPoint start = CenterInWindow(grip);
  EXPECT_EQ(start.x(), 450);
  QTest::mousePress(harness.window(), Qt::LeftButton, Qt::NoModifier, start);
  QTest::mouseMove(harness.window(), QPoint(225, start.y()));
  QTest::mouseRelease(harness.window(), Qt::LeftButton, Qt::NoModifier, QPoint(225, start.y()));
  ASSERT_FALSE(requests.isEmpty());
  EXPECT_DOUBLE_EQ(view->property("dividerPosition").toDouble(), 0.25);

  // Top/bottom: the position is a fraction of the height.
  view->setProperty("orientation", QStringLiteral("vertical"));
  view->setProperty("dividerPosition", 0.5);
  QCoreApplication::processEvents();
  const QPoint middle = CenterInWindow(grip);
  EXPECT_EQ(middle.y(), 300);
  QTest::mousePress(harness.window(), Qt::LeftButton, Qt::NoModifier, middle);
  QTest::mouseMove(harness.window(), QPoint(middle.x(), 450));
  QTest::mouseRelease(harness.window(), Qt::LeftButton, Qt::NoModifier, QPoint(middle.x(), 450));
  EXPECT_DOUBLE_EQ(view->property("dividerPosition").toDouble(), 0.75);
}

TEST(EditorComparisonViewQmlTest, PanelReportsRequestsAndDisablesSelectionWhileRendering) {
  constexpr auto kPanelHost = R"(
import QtQuick
EditorComparisonPanel {
    width: 320
    height: 640
    sourceOptions: [
        { value: "root", label: "Imported image" },
        { value: "current", label: "Current working state" },
        { value: "version:7", label: "Warm print" }
    ]
    aSourceValue: "root"
    bSourceValue: "current"
}
)";
  ComparisonQmlHarness harness(kPanelHost, "EditorComparisonPanelHost.qml");
  ASSERT_NE(harness.root(), nullptr) << harness.errors().toStdString();
  auto*      panel = harness.root();

  QSignalSpy a_requests(panel, SIGNAL(aSourceRequested(QString)));
  QSignalSpy b_requests(panel, SIGNAL(bSourceRequested(QString)));
  QSignalSpy mode_requests(panel, SIGNAL(displayModeRequested(QString)));
  QSignalSpy orientation_requests(panel, SIGNAL(orientationRequested(QString)));
  QSignalSpy swap_requests(panel, SIGNAL(swapRequested()));
  QSignalSpy retry_requests(panel, SIGNAL(retryRequested()));
  QSignalSpy close_requests(panel, SIGNAL(closeRequested()));

  auto*      combo_a = harness.find<QObject>(QStringLiteral("editorComparisonSourceACombo"));
  auto*      combo_b = harness.find<QObject>(QStringLiteral("editorComparisonSourceBCombo"));
  auto*      mode    = harness.find(QStringLiteral("editorComparisonDisplayModeSwitcher"));
  auto*      orient  = harness.find(QStringLiteral("editorComparisonOrientationSwitcher"));
  auto*      swap    = harness.find(QStringLiteral("editorComparisonSwapButton"));
  auto*      close   = harness.find(QStringLiteral("editorComparisonCloseButton"));
  auto*      retry   = harness.find(QStringLiteral("editorComparisonRetryButton"));
  auto*      status  = harness.find(QStringLiteral("editorComparisonStatusLabel"));
  auto*      info    = harness.find<QObject>(QStringLiteral("editorComparisonSensorInfoHint"));
  ASSERT_TRUE(combo_a && combo_b && mode && orient && swap && close && retry && status && info);
  // The comparison kind is not a panel choice; the sensor explanation is a hover hint.
  EXPECT_EQ(harness.find<QObject>(QStringLiteral("editorComparisonKindSwitcher")), nullptr);
  EXPECT_FALSE(info->property("text").toString().isEmpty());

  EXPECT_EQ(combo_a->property("currentIndex").toInt(), 0);
  EXPECT_EQ(combo_b->property("currentIndex").toInt(), 1);
  EXPECT_TRUE(combo_a->property("enabled").toBool());

  // View-only choices report their own request and nothing that needs new images.
  QMetaObject::invokeMethod(mode, "selected", Q_ARG(int, 0), Q_ARG(QString, "complete"));
  QMetaObject::invokeMethod(orient, "selected", Q_ARG(int, 1), Q_ARG(QString, "vertical"));
  QMetaObject::invokeMethod(swap, "clicked");
  ASSERT_EQ(mode_requests.count(), 1);
  EXPECT_EQ(mode_requests.at(0).at(0).toString(), QStringLiteral("complete"));
  ASSERT_EQ(orientation_requests.count(), 1);
  EXPECT_EQ(orientation_requests.at(0).at(0).toString(), QStringLiteral("vertical"));
  EXPECT_EQ(swap_requests.count(), 1);
  EXPECT_EQ(a_requests.count() + b_requests.count() + retry_requests.count(), 0);

  // Selecting a source reports its value.
  QMetaObject::invokeMethod(combo_b, "activated", Q_ARG(int, 2));
  ASSERT_EQ(b_requests.count(), 1);
  EXPECT_EQ(b_requests.at(0).at(0).toString(), QStringLiteral("version:7"));

  // While a pair renders, choices that need new images are disabled; the view choices and
  // Close stay available.
  panel->setProperty("status", QStringLiteral("loading"));
  EXPECT_FALSE(combo_a->property("enabled").toBool());
  EXPECT_FALSE(combo_b->property("enabled").toBool());
  EXPECT_TRUE(mode->property("enabled").toBool());
  EXPECT_TRUE(orient->property("enabled").toBool());
  EXPECT_TRUE(swap->property("enabled").toBool());
  EXPECT_TRUE(close->property("enabled").toBool());
  EXPECT_EQ(status->property("text").toString(), QStringLiteral("Rendering comparison images"));
  QMetaObject::invokeMethod(close, "clicked");
  EXPECT_EQ(close_requests.count(), 1);

  // A failure shows its error and Retry.
  panel->setProperty("status", QStringLiteral("failed"));
  panel->setProperty("errorText", QStringLiteral("Comparison image A: non-finite pixel."));
  EXPECT_TRUE(combo_a->property("enabled").toBool());
  EXPECT_TRUE(retry->isVisible());
  EXPECT_EQ(status->property("text").toString(),
            QStringLiteral("Comparison image A: non-finite pixel."));
  QMetaObject::invokeMethod(retry, "clicked");
  EXPECT_EQ(retry_requests.count(), 1);

  // HDR output: the reason replaces the controls that need images.
  panel->setProperty("hdrUnavailable", true);
  panel->setProperty("hdrReason", QStringLiteral("HDR comparison is unavailable."));
  EXPECT_FALSE(combo_a->property("enabled").toBool());
  EXPECT_FALSE(retry->isVisible());
  EXPECT_EQ(status->property("text").toString(), QStringLiteral("HDR comparison is unavailable."));
  EXPECT_TRUE(close->property("enabled").toBool());
}

}  // namespace alcedo::ui::test
