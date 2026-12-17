//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <gtest/gtest.h>

#include <QEventLoop>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlError>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqml.h>
#include <chrono>
#include <filesystem>
#include <functional>
#include <initializer_list>

#include "ui/alcedo_main/app_theme.hpp"

namespace alcedo::ui::test {

/// Stand-in for the ShortcutRegistry singleton of Alcedo.Main: no command has keys.
class ShortcutRegistryStub final : public QObject {
  Q_OBJECT

 public:
  Q_INVOKABLE QStringList shortcutKeyCaps(const QString&) const { return {}; }

 signals:
  void commandBindingChanged(const QString& command_id);
};

namespace {

auto SrcQmlDir() -> QString {
  return QString::fromStdString(
      (std::filesystem::path(ALCEDO_TEST_SRC_DIR) / "ui" / "alcedo_main" / "qml").string());
}

/// IconActionButton.qml shows KeyCapCombo.qml, which imports Alcedo.Main for ShortcutRegistry.
/// The harnesses set no command id, so a registry without keys is enough.
void RegisterAlcedoMainModule() {
  static const bool registered = [] {
    qmlRegisterSingletonType<ShortcutRegistryStub>(
        "Alcedo.Main", 1, 0, "ShortcutRegistry",
        [](QQmlEngine*, QJSEngine*) -> QObject* { return new ShortcutRegistryStub; });
    return true;
  }();
  (void)registered;
}

void ProcessEvents(int ms) {
  QEventLoop loop;
  QTimer::singleShot(ms, &loop, &QEventLoop::quit);
  loop.exec();
}

auto WaitUntil(const std::function<bool()>& pred, int timeoutMs) -> bool {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred()) {
      return true;
    }
    ProcessEvents(20);
  }
  return pred();
}

auto Row(const QString& label, int count) -> QVariantMap {
  return QVariantMap{{QStringLiteral("label"), label}, {QStringLiteral("count"), count}};
}

constexpr char kGraphHarness[] = R"(
import QtQuick
import QtQuick.Controls

ApplicationWindow {
    id: root
    objectName: "dateCommitGraphHarness"
    width: 268
    height: 820
    visible: true
    color: appTheme.bgCanvasColor
    property var dateModel: []
    property string selectedDate: ""
    property int folderId: 0
    property string lastClicked: ""
    property var graphItem: host.item

    Loader {
        id: host
        objectName: "dateCommitGraphLoader"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        source: graphSourceUrl
        onLoaded: {
            if (!item)
                return
            item.model = Qt.binding(function() { return root.dateModel })
            item.selectedLabel = Qt.binding(function() { return root.selectedDate })
            item.folderKey = Qt.binding(function() { return root.folderId })
            item.dayClicked.connect(function(label) { root.lastClicked = label })
        }
    }
}
)";

constexpr char kSectionHarness[] = R"(
import QtQuick
import QtQuick.Controls

ApplicationWindow {
    id: root
    objectName: "dateFilterSectionHarness"
    width: 268
    height: 820
    visible: true
    color: appTheme.bgCanvasColor
    property var dateModel: []
    property string selectedDate: ""
    property int folderId: 0
    property string lastClicked: ""
    property var sectionItem: host.item

    Loader {
        id: host
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        source: sectionSourceUrl
        onLoaded: {
            if (!item)
                return
            item.title = "By Capture Date"
            item.model = Qt.binding(function() { return root.dateModel })
            item.selectedLabel = Qt.binding(function() { return root.selectedDate })
            item.folderKey = Qt.binding(function() { return root.folderId })
            item.dayClicked.connect(function(label) { root.lastClicked = label })
        }
    }
}
)";

struct GraphHarness {
  QQmlApplicationEngine engine;
  QQuickWindow*         window = nullptr;
  QQuickItem*           graph  = nullptr;
  QStringList           warnings;

  GraphHarness() {
    QObject::connect(&engine, &QQmlEngine::warnings, [this](const QList<QQmlError>& ws) {
      for (const auto& w : ws) {
        warnings << w.toString();
      }
    });
    AppTheme::Instance().setReduceMotion(true);
    engine.addImportPath(QStringLiteral("qrc:/"));
    engine.addImportPath(SrcQmlDir());
    RegisterAlcedoMainModule();
    engine.rootContext()->setContextProperty(QStringLiteral("appTheme"), &AppTheme::Instance());
    engine.rootContext()->setContextProperty(
        QStringLiteral("graphSourceUrl"),
        QUrl::fromLocalFile(SrcQmlDir() + QStringLiteral("/DateCommitGraph.qml")));
    engine.loadData(QByteArray{kGraphHarness},
                    QUrl(QStringLiteral("file:///DateCommitGraphHarness.qml")));
    window = qobject_cast<QQuickWindow*>(engine.rootObjects().value(0, nullptr));
    if (window != nullptr) {
      window->show();
      (void)QTest::qWaitForWindowExposed(window);
      (void)WaitUntil([this] {
        graph = window->findChild<QQuickItem*>(QStringLiteral("dateCommitGraph"));
        return graph != nullptr;
      }, 2000);
      graph = window->findChild<QQuickItem*>(QStringLiteral("dateCommitGraph"));
    }
  }

  void setModel(const QVariantList& rows) {
    window->setProperty("dateModel", rows);
    ProcessEvents(40);
  }

  void setSelected(const QString& label) {
    window->setProperty("selectedDate", label);
    ProcessEvents(20);
  }

  void setFolder(int folder_id) {
    window->setProperty("folderId", folder_id);
    ProcessEvents(20);
  }

  auto inspect(const QString& label) -> QVariantMap {
    if (graph == nullptr) {
      return {};
    }
    const QString expr =
        QStringLiteral("inspectCell(\"%1\")").arg(label);
    QQmlExpression qml_expr(qmlContext(graph), graph, expr);
    (void)qml_expr.evaluate();
    ProcessEvents(10);
    return graph->property("lastCellInfo").toMap();
  }
};

struct SectionHarness {
  QQmlApplicationEngine engine;
  QQuickWindow*         window  = nullptr;
  QQuickItem*           section = nullptr;
  QStringList           warnings;

  SectionHarness() {
    QObject::connect(&engine, &QQmlEngine::warnings, [this](const QList<QQmlError>& ws) {
      for (const auto& w : ws) {
        warnings << w.toString();
      }
    });
    AppTheme::Instance().setReduceMotion(true);
    engine.addImportPath(QStringLiteral("qrc:/"));
    engine.addImportPath(SrcQmlDir());
    RegisterAlcedoMainModule();
    engine.rootContext()->setContextProperty(QStringLiteral("appTheme"), &AppTheme::Instance());
    engine.rootContext()->setContextProperty(
        QStringLiteral("sectionSourceUrl"),
        QUrl::fromLocalFile(SrcQmlDir() + QStringLiteral("/DateFilterSection.qml")));
    engine.loadData(QByteArray{kSectionHarness},
                    QUrl(QStringLiteral("file:///DateFilterSectionHarness.qml")));
    window = qobject_cast<QQuickWindow*>(engine.rootObjects().value(0, nullptr));
    if (window != nullptr) {
      window->show();
      (void)QTest::qWaitForWindowExposed(window);
      (void)WaitUntil([this] {
        section = window->findChild<QQuickItem*>(QStringLiteral("dateFilterSection"));
        return section != nullptr;
      }, 2000);
      section = window->findChild<QQuickItem*>(QStringLiteral("dateFilterSection"));
    }
  }
};

}  // namespace

TEST(DateCommitGraphQmlTest, TokensMatchAppTheme) {
  auto& theme = AppTheme::Instance();
  EXPECT_EQ(theme.dateGraphCellMinSize(), 10);
  EXPECT_EQ(theme.dateGraphCellGap(), 3);
  EXPECT_EQ(theme.dateGraphCellRadius(), 2);
  // The activity ramp is neutral (issue #589): gray levels that grow toward textColor and stay
  // below it, so the textColor outline of the selected day reads on the darkest cell.
  const QColor ramp[] = {theme.dateGraphLevel1Color(), theme.dateGraphLevel2Color(),
                         theme.dateGraphLevel3Color(), theme.dateGraphLevel4Color()};
  for (const auto& level : ramp) {
    EXPECT_EQ(level.red(), level.green());
    EXPECT_EQ(level.green(), level.blue());
  }
  for (int i = 1; i < 4; ++i) {
    EXPECT_GT(ramp[i].lightness(), ramp[i - 1].lightness());
  }
  EXPECT_LT(ramp[3].lightness(), theme.textColor().lightness());
}

TEST(DateCommitGraphQmlTest, RollingWindowEndsOnLatestPhotoAndHasYearOfDays) {
  GraphHarness h;
  ASSERT_NE(h.window, nullptr) << h.warnings.join(QLatin1Char('\n')).toStdString();
  ASSERT_NE(h.graph, nullptr) << h.warnings.join(QLatin1Char('\n')).toStdString();

  h.setModel(QVariantList{Row(QStringLiteral("(unknown)"), 3), Row(QStringLiteral("2024-02-29"), 1),
                          Row(QStringLiteral("2026-05-25"), 4)});

  EXPECT_EQ(h.graph->property("latestDate").toString(), QStringLiteral("2026-05-25"));
  EXPECT_EQ(h.graph->property("selectedYearKey").toString(), QStringLiteral("rolling"));
  EXPECT_EQ(h.graph->property("startDate").toString(), QStringLiteral("2025-05-26"));
  EXPECT_EQ(h.graph->property("endDate").toString(), QStringLiteral("2026-05-25"));
  EXPECT_EQ(h.graph->property("dayCount").toInt(), 365);
  EXPECT_EQ(h.graph->property("histogramSize").toInt(), 2);
}

TEST(DateCommitGraphQmlTest, CalendarLeapYearExposesEveryDay) {
  GraphHarness h;
  ASSERT_NE(h.graph, nullptr) << h.warnings.join(QLatin1Char('\n')).toStdString();

  h.setModel(QVariantList{Row(QStringLiteral("2024-02-29"), 2),
                          Row(QStringLiteral("2026-05-25"), 4)});
  ASSERT_TRUE(h.graph->setProperty("selectedYearKey", QStringLiteral("2024")));
  ProcessEvents(20);

  EXPECT_EQ(h.graph->property("selectedYearKey").toString(), QStringLiteral("2024"));
  EXPECT_EQ(h.graph->property("startDate").toString(), QStringLiteral("2024-01-01"));
  EXPECT_EQ(h.graph->property("endDate").toString(), QStringLiteral("2024-12-31"));
  EXPECT_EQ(h.graph->property("dayCount").toInt(), 366);
  const auto leap = h.inspect(QStringLiteral("2024-02-29"));
  EXPECT_TRUE(leap.value(QStringLiteral("found")).toBool());
  EXPECT_EQ(leap.value(QStringLiteral("count")).toInt(), 2);
}

TEST(DateCommitGraphQmlTest, ClickingOccupiedDayEmitsIsoLabel) {
  GraphHarness h;
  ASSERT_NE(h.graph, nullptr) << h.warnings.join(QLatin1Char('\n')).toStdString();
  ASSERT_NE(h.window, nullptr);

  h.setModel(QVariantList{Row(QStringLiteral("2026-05-25"), 5)});
  auto* grid = h.window->findChild<QQuickItem*>(QStringLiteral("dateCommitGraphGrid"));
  ASSERT_NE(grid, nullptr);
  const auto info = h.inspect(QStringLiteral("2026-05-25"));
  ASSERT_TRUE(info.value(QStringLiteral("found")).toBool());

  QSignalSpy spy(h.graph, SIGNAL(dayClicked(QString)));
  const QPointF local(info.value(QStringLiteral("x")).toReal(),
                      info.value(QStringLiteral("y")).toReal());
  QTest::mouseClick(h.window, Qt::LeftButton, Qt::NoModifier, grid->mapToScene(local).toPoint());
  ProcessEvents(40);

  EXPECT_GE(spy.count(), 1);
  if (spy.count() > 0) {
    EXPECT_EQ(spy.takeFirst().at(0).toString(), QStringLiteral("2026-05-25"));
  }
  EXPECT_EQ(h.window->property("lastClicked").toString(), QStringLiteral("2026-05-25"));
}

TEST(DateCommitGraphQmlTest, DateFilterShrinkDoesNotDropCachedHistogram) {
  GraphHarness h;
  ASSERT_NE(h.graph, nullptr) << h.warnings.join(QLatin1Char('\n')).toStdString();

  h.setModel(QVariantList{Row(QStringLiteral("2025-01-02"), 1),
                          Row(QStringLiteral("2026-05-25"), 4)});
  EXPECT_EQ(h.graph->property("histogramSize").toInt(), 2);

  h.setSelected(QStringLiteral("2026-05-25"));
  h.setModel(QVariantList{Row(QStringLiteral("2026-05-25"), 4)});
  EXPECT_EQ(h.graph->property("histogramSize").toInt(), 2);
  EXPECT_EQ(h.graph->property("latestDate").toString(), QStringLiteral("2026-05-25"));
}

TEST(DateCommitGraphQmlTest, StatsRefreshBeforeSelectionKeepsYearHeatmap) {
  GraphHarness h;
  ASSERT_NE(h.graph, nullptr) << h.warnings.join(QLatin1Char('\n')).toStdString();

  h.setModel(QVariantList{Row(QStringLiteral("2025-06-01"), 1),
                          Row(QStringLiteral("2026-05-25"), 4)});
  EXPECT_EQ(h.graph->property("histogramSize").toInt(), 2);
  EXPECT_EQ(h.graph->property("dayCount").toInt(), 365);

  // StatsEngine emits StatsChanged (shrunk buckets) before StatsFilterChanged.
  h.setModel(QVariantList{Row(QStringLiteral("2026-05-25"), 4)});
  EXPECT_EQ(h.graph->property("histogramSize").toInt(), 2);
  EXPECT_EQ(h.graph->property("latestDate").toString(), QStringLiteral("2026-05-25"));
  EXPECT_EQ(h.graph->property("dayCount").toInt(), 365);
  EXPECT_TRUE(h.inspect(QStringLiteral("2025-06-01")).value(QStringLiteral("found")).toBool());
  EXPECT_EQ(h.inspect(QStringLiteral("2025-06-01")).value(QStringLiteral("count")).toInt(), 1);

  h.setSelected(QStringLiteral("2026-05-25"));
  EXPECT_EQ(h.graph->property("histogramSize").toInt(), 2);
}

TEST(DateCommitGraphQmlTest, FolderChangeRebuildsHistogramWhileDateFilterIsActive) {
  GraphHarness h;
  ASSERT_NE(h.graph, nullptr) << h.warnings.join(QLatin1Char('\n')).toStdString();

  h.setModel(QVariantList{Row(QStringLiteral("2025-01-02"), 1),
                          Row(QStringLiteral("2026-05-25"), 4)});
  h.setSelected(QStringLiteral("2026-05-25"));
  h.setModel(QVariantList{Row(QStringLiteral("2023-08-10"), 2)});
  h.setFolder(7);

  EXPECT_EQ(h.graph->property("histogramSize").toInt(), 1);
  EXPECT_EQ(h.graph->property("latestDate").toString(), QStringLiteral("2023-08-10"));
  EXPECT_EQ(h.graph->property("endDate").toString(), QStringLiteral("2023-08-10"));
}

TEST(DateCommitGraphQmlTest, OccupiedPeakDayUsesLevelFourToken) {
  GraphHarness h;
  ASSERT_NE(h.graph, nullptr) << h.warnings.join(QLatin1Char('\n')).toStdString();
  ASSERT_NE(h.window, nullptr);

  h.setModel(QVariantList{Row(QStringLiteral("2026-05-25"), 8)});
  const auto info = h.inspect(QStringLiteral("2026-05-25"));
  ASSERT_TRUE(info.value(QStringLiteral("found")).toBool());
  EXPECT_EQ(info.value(QStringLiteral("level")).toInt(), 4);
}

TEST(DateFilterSectionQmlTest, StyleSwitchLoadsActivityGraphWithoutQueryingStatsEngine) {
  SectionHarness h;
  ASSERT_NE(h.window, nullptr) << h.warnings.join(QLatin1Char('\n')).toStdString();
  ASSERT_NE(h.section, nullptr) << h.warnings.join(QLatin1Char('\n')).toStdString();

  h.window->setProperty("dateModel",
                        QVariantList{Row(QStringLiteral("2026-05-25"), 3)});
  ProcessEvents(40);

  EXPECT_EQ(h.section->property("styleKey").toString(), QStringLiteral("calendar"));
  auto* calendar = h.window->findChild<QQuickItem*>(QStringLiteral("dateFilterCalendarLoader"));
  ASSERT_NE(calendar, nullptr);
  EXPECT_TRUE(calendar->property("active").toBool());

  ASSERT_TRUE(h.section->setProperty("styleKey", QStringLiteral("activity")));
  ASSERT_TRUE(WaitUntil(
      [this_window = h.window] {
        auto* graph = this_window->findChild<QQuickItem*>(QStringLiteral("dateCommitGraph"));
        return graph != nullptr && graph->property("dayCount").toInt() == 365;
      },
      2000));

  auto* graph = h.window->findChild<QQuickItem*>(QStringLiteral("dateCommitGraph"));
  ASSERT_NE(graph, nullptr);
  EXPECT_EQ(graph->property("dayCount").toInt(), 365);
  EXPECT_EQ(graph->property("endDate").toString(), QStringLiteral("2026-05-25"));
  EXPECT_FALSE(h.window->findChild<QQuickItem*>(QStringLiteral("dateFilterCalendarLoader"))
                   ->property("active")
                   .toBool());
}

namespace {

auto DayRows(std::initializer_list<const char*> labels) -> QVariantList {
  QVariantList rows;
  for (const auto* label : labels) {
    rows.push_back(Row(QString::fromLatin1(label), 2));
  }
  return rows;
}

auto WaitForCalendar(const SectionHarness& h) -> QQuickItem* {
  QQuickItem* calendar = nullptr;
  (void)WaitUntil([&] {
    calendar = h.window->findChild<QQuickItem*>(QStringLiteral("dateCalendar"));
    return calendar != nullptr;
  }, 2000);
  return calendar;
}

auto CrumbPeriods(QQuickItem* calendar) -> QStringList {
  QStringList periods;
  for (const auto& crumb : calendar->property("crumbs").toList()) {
    periods << crumb.toMap().value(QStringLiteral("period")).toString();
  }
  return periods;
}

}  // namespace

// Issue #1514: the calendar starts at the finest period that holds every date: several years,
// one year, one month, or one day.
TEST(DateCalendarQmlTest, StartPeriodFollowsTheSpanOfTheDates) {
  SectionHarness h;
  ASSERT_NE(h.section, nullptr) << h.warnings.join(QLatin1Char('\n')).toStdString();
  auto* calendar = WaitForCalendar(h);
  ASSERT_NE(calendar, nullptr) << h.warnings.join(QLatin1Char('\n')).toStdString();

  const struct {
    QVariantList rows;
    QString      start;
  } cases[] = {
      {DayRows({"2024-07-02", "2026-03-14"}), QString{}},
      {DayRows({"2026-01-05", "2026-03-14"}), QStringLiteral("2026")},
      {DayRows({"2026-03-02", "2026-03-14", "(unknown)"}), QStringLiteral("2026-03")},
      {DayRows({"2026-03-14"}), QStringLiteral("2026-03-14")},
  };
  for (const auto& c : cases) {
    SCOPED_TRACE(c.start.toStdString());
    h.window->setProperty("dateModel", c.rows);
    ProcessEvents(40);
    EXPECT_EQ(calendar->property("startLabel").toString(), c.start);
    EXPECT_EQ(calendar->property("viewLabel").toString(), c.start);
  }

  // A selected period outside the dates widens the start period so that it stays reachable.
  h.window->setProperty("dateModel", DayRows({"2026-03-02", "2026-03-14"}));
  h.window->setProperty("selectedDate", QStringLiteral("2024"));
  ProcessEvents(40);
  EXPECT_EQ(calendar->property("startLabel").toString(), QString{});
  EXPECT_EQ(calendar->property("viewLabel").toString(), QStringLiteral("2024"));
  EXPECT_TRUE(h.warnings.isEmpty()) << h.warnings.join(QLatin1Char('\n')).toStdString();
}

// Issue #1514: a click selects a year, month, or day and opens it; a click on the selected day
// returns to its month, and the start of the breadcrumb removes the date filter.
TEST(DateCalendarQmlTest, PeriodClicksSelectAndTheBreadcrumbClears) {
  SectionHarness h;
  ASSERT_NE(h.section, nullptr) << h.warnings.join(QLatin1Char('\n')).toStdString();
  auto* calendar = WaitForCalendar(h);
  ASSERT_NE(calendar, nullptr) << h.warnings.join(QLatin1Char('\n')).toStdString();
  h.window->setProperty("dateModel", DayRows({"2024-07-02", "2026-03-02", "2026-03-14"}));
  ProcessEvents(40);

  const auto choose = [&](const char* function, const QString& period) {
    h.window->setProperty("lastClicked", QString{});
    EXPECT_TRUE(QMetaObject::invokeMethod(calendar, function, Q_ARG(QVariant, period)));
    ProcessEvents(10);
    return h.window->property("lastClicked").toString();
  };
  const auto select = [&](const QString& label) {
    h.window->setProperty("selectedDate", label);
    ProcessEvents(40);
  };

  EXPECT_EQ(choose("choosePeriod", QStringLiteral("2026")), QStringLiteral("2026"));
  select(QStringLiteral("2026"));
  EXPECT_EQ(calendar->property("viewLabel").toString(), QStringLiteral("2026"));
  EXPECT_EQ(CrumbPeriods(calendar), (QStringList{QString{}, QStringLiteral("2026")}));

  EXPECT_EQ(choose("choosePeriod", QStringLiteral("2026-03")), QStringLiteral("2026-03"));
  select(QStringLiteral("2026-03-14"));
  EXPECT_EQ(calendar->property("viewLabel").toString(), QStringLiteral("2026-03"));
  EXPECT_EQ(CrumbPeriods(calendar),
            (QStringList{QString{}, QStringLiteral("2026"), QStringLiteral("2026-03"),
                         QStringLiteral("2026-03-14")}));

  // The selected day again: its month.
  EXPECT_EQ(choose("chooseDay", QStringLiteral("2026-03-14")), QStringLiteral("2026-03"));
  // The start of the breadcrumb toggles the selected label off.
  EXPECT_EQ(choose("choosePeriod", QString{}), QStringLiteral("2026-03-14"));
  select(QString{});
  EXPECT_EQ(calendar->property("viewLabel").toString(), QString{});
  // Nothing is selected: the start of the breadcrumb changes nothing.
  EXPECT_EQ(choose("choosePeriod", QString{}), QString{});
  EXPECT_TRUE(h.warnings.isEmpty()) << h.warnings.join(QLatin1Char('\n')).toStdString();
}

}  // namespace alcedo::ui::test

#include "date_commit_graph_qml_test.moc"
