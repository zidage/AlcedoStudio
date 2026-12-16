//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// Qt Quick Test: the frame times of the Library on the production window (#1545).
//
// The process starts as alcedo_main does (Vulkan display, fonts, ApplicationModuleHost, the
// context properties of Main.qml) and opens a copy of a real project. The test file
// (qml_library_frame_time/tst_library_frame_time.qml) creates the compiled Alcedo.Main window
// through FrameTimeRecorder::createMainWindow and drives it with the TestCase input functions
// (mouseClick, mouseWheel), which deliver synthesized Qt events to the window. Nothing moves the
// pointer of the system or takes the keyboard focus: each window of the process shows without
// activation.
//
// Frame values, per operation:
// - The interval between two GUI-thread frames (QQuickWindow::afterAnimating). A 1 x 1 px item of
//   the test file animates during the measurement, so the render loop prepares a frame on every
//   vertical blank and a longer interval is time that the GUI thread or the render thread used.
// - The phases of the frames from the qt.scenegraph.time.renderloop category ("Frame prepared"
//   on the GUI thread, "frame rendered" on the render thread).
// - The duration of each queued call that LibraryModule::PublishRefresh runs in (a queued call to
//   LibraryModule during which its display model resets).
//
// The run reads its configuration from environment variables (scripts/library_frame_time.py
// sets them): ALCEDO_FRAME_TIME_PROJECT (.alcd package), ALCEDO_FRAME_TIME_WORK_DIR (settings,
// project copy), ALCEDO_FRAME_TIME_CACHE_ROOT (thumbnail disk cache), ALCEDO_FRAME_TIME_RESULTS
// (JSON lines output), ALCEDO_FRAME_TIME_SCREEN (screen index), and the values that the test file
// reads through FrameTimeRecorder::config.
//
// Build (win_release, with ALCEDO_BUILD_TESTS=ON):
//   cmd /c scripts\msvc_env.cmd --build --preset win_release --parallel 4 --target
//   LibraryFrameTimeQuickTest
// Run: python scripts/library_frame_time.py --project <package.alcd>

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QMap>
#include <QMutex>
#include <QMutexLocker>
#include <QPlatformSurfaceEvent>
#include <QPointer>
#include <QProcessEnvironment>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QScreen>
#include <QSet>
#include <QSettings>
#include <QThread>
#include <QTimer>
#include <QtQuickTest>
#include <QuickQanava>
#include <algorithm>
#include <chrono>
#include <clocale>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "app/thumbnail_service.hpp"
#include "ui/alcedo_main/album_backend/application_module_host.hpp"
#include "ui/alcedo_main/album_backend/library_display_model.hpp"
#include "ui/alcedo_main/album_backend/library_module.hpp"
#include "ui/alcedo_main/album_backend/library_tile_layer.hpp"
#include "ui/alcedo_main/album_backend/photo_stack_controller.hpp"
#include "ui/alcedo_main/album_backend/project_module.hpp"
#include "ui/alcedo_main/app_theme.hpp"
#include "ui/alcedo_main/application_module_qml_types.hpp"
#include "ui/alcedo_main/language_manager.hpp"
#include "ui/editor_rhi/editor_startup.hpp"
#include "ui/editor_rhi/editor_viewport_item.hpp"
#include "utils/clock/time_provider.hpp"

Q_IMPORT_QML_PLUGIN(QuickQanavaPlugin)

namespace alcedo::ui::frametime {
namespace {

auto NowNs() -> qint64 {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

auto             EnvPath(const char* name) -> QString { return qEnvironmentVariable(name); }

/// The frame budget at 60 Hz (#1544).
constexpr double kFrameBudgetMs = 16.7;

/// A GUI event of this own time or more is a long event of the row (4 ms).
constexpr qint64 kLongEventNs   = 4'000'000;

/// One long GUI event: its receiver (class and object name), its QEvent::Type, its time, and its
/// own time (without the events of the event loops that it ran).
struct LongEvent {
  QString receiver;
  int     type     = 0;
  qint64  begin_ns = 0;
  qint64  end_ns   = 0;
  qint64  self_ns  = 0;
};

auto             ToPath(const QString& text) -> std::filesystem::path {
  return std::filesystem::path(text.toStdWString());
}

/// One timing line of qt.scenegraph.time.renderloop.
struct RenderLoopLine {
  qint64 ns  = 0;
  bool   gui = false;
  // GUI thread: polish, lock, blockedForSync, animations.
  // Render thread: total, sync, render, swap.
  int    values[4]{};
};

/// Keeps the timing lines of qt.scenegraph.time.renderloop. The other messages go to the handler
/// that was installed before.
class RenderLoopLog {
 public:
  static auto Instance() -> RenderLoopLog& {
    static RenderLoopLog log;
    return log;
  }

  void Install() {
    QLoggingCategory::setFilterRules(QStringLiteral("qt.scenegraph.time.renderloop.debug=true"));
    previous_ = qInstallMessageHandler(&RenderLoopLog::Handle);
  }

  auto LinesBetween(qint64 begin_ns, qint64 end_ns) -> std::vector<RenderLoopLine> {
    QMutexLocker                lock(&mutex_);
    std::vector<RenderLoopLine> lines;
    for (const auto& line : lines_) {
      if (line.ns >= begin_ns && line.ns <= end_ns) {
        lines.push_back(line);
      }
    }
    return lines;
  }

 private:
  static void Handle(QtMsgType type, const QMessageLogContext& context, const QString& message) {
    auto& log = Instance();
    if (context.category != nullptr &&
        qstrcmp(context.category, "qt.scenegraph.time.renderloop") == 0) {
      log.Parse(message);
      return;
    }
    if (log.previous_ != nullptr) {
      log.previous_(type, context, message);
    }
  }

  void Parse(const QString& message) {
    static const QRegularExpression kGui(
        QStringLiteral("Frame prepared, polish=(\\d+) ms, lock=(\\d+) ms, blockedForSync=(\\d+) "
                       "ms, animations=(\\d+) ms"));
    static const QRegularExpression kRender(
        QStringLiteral("frame rendered in (\\d+)ms, sync=(\\d+), render=(\\d+), swap=(\\d+)"));
    RenderLoopLine line;
    line.ns    = NowNs();
    auto match = kGui.match(message);
    line.gui   = match.hasMatch();
    if (!line.gui) {
      match = kRender.match(message);
      if (!match.hasMatch()) {
        return;
      }
    }
    for (int i = 0; i < 4; ++i) {
      line.values[i] = match.captured(i + 1).toInt();
    }
    QMutexLocker lock(&mutex_);
    lines_.push_back(line);
  }

  QtMessageHandler            previous_ = nullptr;
  QMutex                      mutex_;
  std::vector<RenderLoopLine> lines_;
};

/// The values of a list of durations in milliseconds.
auto Summary(std::vector<double> values) -> QJsonObject {
  QJsonObject summary;
  summary[QStringLiteral("count")] = static_cast<int>(values.size());
  if (values.empty()) {
    return summary;
  }
  std::sort(values.begin(), values.end());
  const auto at = [&values](double fraction) {
    const auto index = static_cast<size_t>(std::lround(fraction * (values.size() - 1)));
    return values[std::min(index, values.size() - 1)];
  };
  summary[QStringLiteral("max")] = values.back();
  summary[QStringLiteral("p50")] = at(0.5);
  summary[QStringLiteral("p95")] = at(0.95);
  return summary;
}

}  // namespace

/// The measurement side of the test file: the production window, the frame records, the
/// project copy, and the results file. Exposed to the test file as `frameRecorder`.
class FrameTimeRecorder : public QObject {
  Q_OBJECT
  Q_PROPERTY(QVariantMap config READ config CONSTANT)
  Q_PROPERTY(QString projectCopyPath READ projectCopyPath CONSTANT)

 public:
  FrameTimeRecorder(ApplicationModuleHost* host, editor_rhi::EditorStartupResult startup,
                    QObject* parent = nullptr)
      : QObject(parent), host_(host), startup_(std::move(startup)) {
    const auto keys = QProcessEnvironment::systemEnvironment().keys();
    for (const auto& key : keys) {
      if (key.startsWith(QStringLiteral("ALCEDO_FRAME_TIME_"))) {
        config_.insert(key.mid(18).toLower(), qEnvironmentVariable(key.toUtf8().constData()));
      }
    }
    // Each queued call to LibraryModule in which its display model resets is a replacing
    // publish (LibraryModule::PublishRefresh); FrameTimeApplication times the call.
    connect(
        host_->library()->display_model(), &QAbstractItemModel::modelAboutToBeReset, this,
        [this]() { reset_in_call_ = true; }, Qt::DirectConnection);
  }

  [[nodiscard]] auto config() const -> QVariantMap { return config_; }
  [[nodiscard]] auto projectCopyPath() const -> QString { return project_copy_; }
  [[nodiscard]] auto library() const -> QObject* { return host_->library(); }

  void               SetEngine(QQmlEngine* engine) { engine_ = engine; }

  /// FrameTimeApplication: a queued call to LibraryModule starts and ends.
  void               BeginLibraryCall() { reset_in_call_ = false; }
  void               EndLibraryCall(qint64 begin_ns, qint64 end_ns) {
    if (reset_in_call_) {
      publish_calls_.push_back({begin_ns, end_ns});
    }
    reset_in_call_ = false;
  }
  /// FrameTimeApplication: a queued call to a LibraryTileLayer (its Refresh, which changes the
  /// pins of its tiles) took @p begin_ns to @p end_ns.
  void EndTileLayerCall(qint64 begin_ns, qint64 end_ns) {
    tile_layer_calls_.push_back({begin_ns, end_ns});
  }
  /// FrameTimeApplication: an event of the GUI thread ended. An event with an own time (without
  /// the events of the event loops that it ran) of kLongEventNs or more is kept.
  void EndEvent(const char* class_name, const QString& object_name, QEvent::Type type,
                qint64 begin_ns, qint64 end_ns, qint64 self_ns) {
    gui_busy_ns_ += self_ns;
    if (self_ns >= kLongEventNs) {
      long_events_.push_back(LongEvent{
          .receiver = QString::fromLatin1(class_name) +
                      (object_name.isEmpty() ? QString{} : QStringLiteral(" ") + object_name),
          .type     = static_cast<int>(type),
          .begin_ns = begin_ns,
          .end_ns   = end_ns,
          .self_ns  = self_ns});
    }
  }

  /// Copy the package of ALCEDO_FRAME_TIME_PROJECT into the work folder and open the copy.
  Q_INVOKABLE bool openProject() {
    const auto      source = ToPath(EnvPath("ALCEDO_FRAME_TIME_PROJECT"));
    const auto      folder = ToPath(EnvPath("ALCEDO_FRAME_TIME_WORK_DIR")) / "project";
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    const auto copy = folder / source.filename();
    std::filesystem::copy_file(source, copy, std::filesystem::copy_options::overwrite_existing,
                               error);
    if (error) {
      qWarning().noquote() << "frame_time.project.copy_failed" << error.message().c_str();
      return false;
    }
    project_copy_ = QString::fromStdWString(copy.wstring());
    return host_->project()->LoadProject(project_copy_);
  }

  /// The project is open and the Library shows its first result.
  Q_INVOKABLE bool libraryReady() const {
    return host_->project()->ServiceReady() && !host_->project()->ProjectLoading() &&
           !host_->library()->QueryUpdating();
  }

  /// Create Main of the compiled Alcedo.Main module, as alcedo_main does: the editor display is
  /// bound to the window before it shows. The window shows without activation, at a fixed size
  /// on the screen of ALCEDO_FRAME_TIME_SCREEN.
  Q_INVOKABLE QQuickWindow* createMainWindow(int libraryGridZoomLevel) {
    QQmlComponent component(engine_, QStringLiteral("Alcedo.Main"), QStringLiteral("Main"));
    if (component.isError()) {
      qWarning().noquote() << component.errorString();
      return nullptr;
    }
    QObject* object = component.createWithInitialProperties(
        {{QStringLiteral("libraryGridZoomLevel"), libraryGridZoomLevel}}, engine_->rootContext());
    auto* window = qobject_cast<QQuickWindow*>(object);
    if (window == nullptr) {
      qWarning().noquote() << "frame_time.window.create_failed" << component.errorString();
      delete object;
      return nullptr;
    }
    QQmlEngine::setObjectOwnership(window, QQmlEngine::CppOwnership);
    connect(window, &QQuickWindow::sceneGraphError, this,
            [](QQuickWindow::SceneGraphError, const QString& message) {
              qCritical().noquote() << "frame_time.scene_graph_error" << message;
            });
    editor_rhi::BindEditorGraphicsToWindow(window, startup_);
    host_->AttachDisplayWindow(window);

    const auto screens = QGuiApplication::screens();
    const int  index   = config_.value(QStringLiteral("screen"), 0).toInt();
    QScreen*   screen =
        index >= 0 && index < screens.size() ? screens.at(index) : QGuiApplication::primaryScreen();
    const auto area = screen->availableGeometry();
    window->setScreen(screen);
    window->setGeometry(area.x() + 40, area.y() + 40, std::min(1600, area.width() - 80),
                        std::min(900, area.height() - 80));
    refresh_interval_ms_ = screen->refreshRate() > 1 ? 1000.0 / screen->refreshRate() : 16.7;

    connect(
        window, &QQuickWindow::afterAnimating, this,
        [this]() {
          gui_frames_.push_back(NowNs());
          gui_frame_busy_ns_.push_back(gui_busy_ns_);
        },
        Qt::DirectConnection);
    main_window_ = window;
    window->setProperty("nativeFrameReady", true);
    return window;
  }

  /// End the session as alcedo_main does, then delete the window (before the engine).
  Q_INVOKABLE void closeMainWindow() {
    host_->Shutdown();
    editor_rhi::StoreVulkanPipelineCache();
    delete main_window_.data();
  }

  /// Monotonic time in milliseconds, with sub-millisecond resolution.
  Q_INVOKABLE double nowMs() const { return static_cast<double>(NowNs()) / 1.0e6; }

  /// Run the event loop for @p ms milliseconds. The test file waits with this function and not
  /// with TestCase.wait: QTest::qWait sleeps up to 10 ms between its event passes, and the frames
  /// of the window wait for the GUI thread during that sleep.
  Q_INVOKABLE void   waitMs(int ms) {
    QEventLoop loop;
    QTimer::singleShot(std::max(0, ms), Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
  }

  /// Keep the timing lines of qt.scenegraph.time.renderloop from now on. Called from the test
  /// file: Qt Test installs its message handler when the test starts, and this handler passes
  /// the other messages to it.
  Q_INVOKABLE void captureRenderLoopTiming() {
    if (!render_loop_captured_) {
      RenderLoopLog::Instance().Install();
      render_loop_captured_ = true;
    }
  }

  Q_INVOKABLE QVariantMap renditionCounts() const {
    QVariantMap counts;
    if (auto service = host_->project()->handler().thumbnail_service()) {
      const auto work                           = service->GetRenditionWorkCounts();
      const auto disk                           = service->GetDiskCacheStats();
      counts[QStringLiteral("sourceDecodes")]   = static_cast<qulonglong>(work.source_decodes);
      counts[QStringLiteral("pipelineRenders")] = static_cast<qulonglong>(work.pipeline_renders);
      counts[QStringLiteral("tierScales")]      = static_cast<qulonglong>(work.tier_scales);
      counts[QStringLiteral("masterRenders")]   = static_cast<qulonglong>(work.master_renders);
      counts[QStringLiteral("waitingMasterRenders")] =
          static_cast<qulonglong>(service->GetWaitingMasterRenders());
      // Calls of GetThumbnailDetailed, with the ones that the memory cache answered (#1552).
      const auto memory                     = service->GetMemoryCacheStats();
      counts[QStringLiteral("requests")]    = static_cast<qulonglong>(memory.requests);
      counts[QStringLiteral("memoryHits")]  = static_cast<qulonglong>(memory.memory_hits);
      counts[QStringLiteral("diskHits")]    = static_cast<qulonglong>(disk.hit_count);
      counts[QStringLiteral("diskMisses")]  = static_cast<qulonglong>(disk.miss_count);
      counts[QStringLiteral("diskEntries")] = static_cast<qulonglong>(disk.total_entries);
      counts[QStringLiteral("diskBytes")]   = static_cast<qulonglong>(disk.total_size_bytes);
    }
    return counts;
  }

  Q_INVOKABLE void beginOperation(const QString& name, const QVariantMap& conditions) {
    operation_       = name;
    conditions_      = conditions;
    operation_begin_ = NowNs();
    phase_marks_.clear();
    trackFailedThumbnails();
  }

  /// Start a new list of the photos whose thumbnail request ends without a thumbnail (#1579): a
  /// render error or a missing source file. beginOperation starts one too.
  Q_INVOKABLE void trackFailedThumbnails() {
    failed_thumbnails_.clear();
    QObject::disconnect(failed_thumbnail_connection_);
    failed_thumbnail_connection_ = QObject::connect(
        &host_->library()->model(), &AlbumThumbnailModel::thumbnailUpdated, this,
        [this](uint elementId, const QString& /*thumbUrl*/, bool loading, bool missingSource,
               const QString& errorText) {
          if (!loading && (missingSource || !errorText.isEmpty())) {
            failed_thumbnails_.insert(elementId);
          }
        });
  }

  /// The element ids of the list of trackFailedThumbnails. Such a photo has no stored tier, so
  /// it waits for its request in each run. A request that is canceled first reports nothing.
  Q_INVOKABLE QVariantList failedThumbnails() const {
    QVariantList out;
    for (const auto element : failed_thumbnails_) {
      out.push_back(element);
    }
    return out;
  }

  /// Store failedThumbnails and @p more (element ids) beside the disk cache of the run
  /// (ALCEDO_FRAME_TIME_CACHE_ROOT), for the later runs with that disk cache.
  Q_INVOKABLE bool saveFailedThumbnails(const QVariantList& more) const {
    auto all = failed_thumbnails_;
    for (const auto& element : more) {
      all.insert(element.toUInt());
    }
    QJsonArray ids;
    for (const auto element : all) {
      ids.append(static_cast<qint64>(element));
    }
    QFile file(FailedThumbnailsPath());
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      return false;
    }
    file.write(QJsonDocument(ids).toJson(QJsonDocument::Compact));
    return true;
  }

  /// The list of saveFailedThumbnails of an earlier run with this disk cache; empty without one.
  Q_INVOKABLE QVariantList storedFailedThumbnails() const {
    QFile file(FailedThumbnailsPath());
    if (!file.open(QIODevice::ReadOnly)) {
      return {};
    }
    return QJsonDocument::fromJson(file.readAll()).array().toVariantList();
  }

  /// Start the phase @p name of the operation now. The row gets the frame values of each phase,
  /// from its first mark until the end of the operation (for example `zoomEnd`, from the end of
  /// the pin suspension of a zoom step, #1555).
  Q_INVOKABLE void markPhase(const QString& name) {
    if (!phase_marks_.contains(name)) {
      phase_marks_.insert(name, NowNs());
    }
  }

  /// Compute the frame values from the start of the operation until now, add @p values, append
  /// the row to ALCEDO_FRAME_TIME_RESULTS, and return it.
  Q_INVOKABLE QVariantMap endOperation(const QVariantMap& values) {
    const qint64 end                  = NowNs();
    QJsonObject  row                  = QJsonObject::fromVariantMap(conditions_);
    row[QStringLiteral("run")]        = config_.value(QStringLiteral("run")).toString();
    row[QStringLiteral("operation")]  = operation_;
    row[QStringLiteral("durationMs")] = static_cast<double>(end - operation_begin_) / 1.0e6;

    row[QStringLiteral("guiFrames")]       = FrameValues(operation_begin_, end);
    row[QStringLiteral("tileLayerCallMs")] = CallValues(tile_layer_calls_, operation_begin_, end);
    row[QStringLiteral("longEvents")]      = LongEvents(operation_begin_, end);
    QJsonObject phases;
    for (auto it = phase_marks_.cbegin(); it != phase_marks_.cend(); ++it) {
      QJsonObject phase             = FrameValues(it.value(), end);
      phase[QStringLiteral("atMs")] = static_cast<double>(it.value() - operation_begin_) / 1.0e6;
      phase[QStringLiteral("tileLayerCallMs")] = CallValues(tile_layer_calls_, it.value(), end);
      phase[QStringLiteral("longEvents")]      = LongEvents(it.value(), end);
      phase[QStringLiteral("slowFrames")]      = SlowFrames(it.value(), end);
      phases[it.key()]                         = phase;
    }
    if (!phases.isEmpty()) {
      row[QStringLiteral("phases")] = phases;
    }

    // Phases of the frames (qt.scenegraph.time.renderloop), the largest of the operation.
    const auto lines = RenderLoopLog::Instance().LinesBetween(operation_begin_, end);
    int        gui_max[4]{};
    int        render_max[4]{};
    int        render_count = 0;
    for (const auto& line : lines) {
      auto* target = line.gui ? gui_max : render_max;
      render_count += line.gui ? 0 : 1;
      for (int i = 0; i < 4; ++i) {
        target[i] = std::max(target[i], line.values[i]);
      }
    }
    row[QStringLiteral("guiPhaseMaxMs")] =
        QJsonObject{{QStringLiteral("polish"), gui_max[0]},
                    {QStringLiteral("lock"), gui_max[1]},
                    {QStringLiteral("blockedForSync"), gui_max[2]},
                    {QStringLiteral("animations"), gui_max[3]}};
    row[QStringLiteral("renderFrames")]     = render_count;
    row[QStringLiteral("renderPhaseMaxMs")] = QJsonObject{{QStringLiteral("total"), render_max[0]},
                                                          {QStringLiteral("sync"), render_max[1]},
                                                          {QStringLiteral("render"), render_max[2]},
                                                          {QStringLiteral("swap"), render_max[3]}};

    QJsonArray publishes;
    for (const auto& [begin_ns, end_ns] : publish_calls_) {
      if (begin_ns >= operation_begin_ && end_ns <= end) {
        publishes.append(static_cast<double>(end_ns - begin_ns) / 1.0e6);
      }
    }
    row[QStringLiteral("publishRefreshMs")] = publishes;

    const auto extra                        = QJsonObject::fromVariantMap(values);
    for (auto it = extra.begin(); it != extra.end(); ++it) {
      row[it.key()] = it.value();
    }

    QFile file(EnvPath("ALCEDO_FRAME_TIME_RESULTS"));
    if (!file.fileName().isEmpty() && file.open(QIODevice::Append | QIODevice::Text)) {
      file.write(QJsonDocument(row).toJson(QJsonDocument::Compact));
      file.write("\n");
    }
    qInfo().noquote() << "frame_time.row" << QJsonDocument(row).toJson(QJsonDocument::Compact);
    return row.toVariantMap();
  }

  /// Stack the photos of the loaded Library rows: at every @p period rows, the next
  /// @p group_size photos, at most @p max_stacks stacks. The stack ids go to the file
  /// <package>.stacks.json, which the runs of the stacked library read (expandStacks).
  Q_INVOKABLE bool startStackPreparation(int group_size, int period, int max_stacks) {
    pending_stacks_.clear();
    stack_ids_        = QJsonArray();
    const auto& items = host_->library()->model().items();
    for (size_t start = 0; start + static_cast<size_t>(group_size) <= items.size() &&
                           static_cast<int>(pending_stacks_.size()) < max_stacks;
         start += static_cast<size_t>(period)) {
      std::vector<sl_element_id_t> ids;
      for (int i = 0; i < group_size; ++i) {
        ids.push_back(items[start + static_cast<size_t>(i)].element_id);
      }
      pending_stacks_.push_back(std::move(ids));
    }
    if (pending_stacks_.empty()) {
      return false;
    }
    connect(host_->photo_stacks(), &PhotoStackController::Finished, this,
            &FrameTimeRecorder::OnStackFinished, Qt::UniqueConnection);
    return StartNextStack();
  }

  Q_INVOKABLE bool stackPreparationRunning() const {
    return !pending_stacks_.empty() || host_->photo_stacks()->Busy();
  }
  Q_INVOKABLE int  preparedStackCount() const { return static_cast<int>(stack_ids_.size()); }

  /// Expand every second stack of <package>.stacks.json. False when the file is absent.
  Q_INVOKABLE bool expandStacks() {
    QFile file(EnvPath("ALCEDO_FRAME_TIME_PROJECT") + QStringLiteral(".stacks.json"));
    if (!file.open(QIODevice::ReadOnly)) {
      return false;
    }
    const auto               ids = QJsonDocument::fromJson(file.readAll()).array();
    std::vector<std::string> expanded;
    for (int i = 0; i < ids.size(); i += 2) {
      expanded.push_back(ids.at(i).toString().toStdString());
    }
    host_->library()->ExpandSplitStacks(std::move(expanded));
    return true;
  }

 private:
  auto StartNextStack() -> bool {
    if (pending_stacks_.empty()) {
      QFile file(project_copy_ + QStringLiteral(".stacks.json"));
      if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write(QJsonDocument(stack_ids_).toJson());
      }
      return true;
    }
    PhotoStackCommand command;
    command.operation = PhotoStackCommand::Operation::kCreate;
    command.file_ids  = pending_stacks_.front();
    command.file_id   = command.file_ids.front();
    pending_stacks_.erase(pending_stacks_.begin());
    const QString error = host_->photo_stacks()->Start(std::move(command));
    if (!error.isEmpty()) {
      qWarning().noquote() << "frame_time.stack.start_failed" << error;
      pending_stacks_.clear();
      return false;
    }
    return true;
  }

  void OnStackFinished(const PhotoStackCommandResult& result) {
    if (result.outcome == PhotoStackCommandResult::Outcome::kSaved) {
      stack_ids_.append(QString::fromStdString(result.change.stack_id));
    } else {
      qWarning().noquote() << "frame_time.stack.failed" << result.error;
    }
    // The controller is busy until this signal returns.
    QMetaObject::invokeMethod(this, [this]() { StartNextStack(); }, Qt::QueuedConnection);
  }

  /// The GUI frame intervals of the frames after @p begin until @p end, each against the frame
  /// before it, with the frames over the budget and over two budgets.
  auto FrameValues(qint64 begin, qint64 end) const -> QJsonObject {
    std::vector<double> intervals;
    for (size_t i = 1; i < gui_frames_.size(); ++i) {
      if (gui_frames_[i] <= begin || gui_frames_[i] > end) {
        continue;
      }
      intervals.push_back(static_cast<double>(gui_frames_[i] - gui_frames_[i - 1]) / 1.0e6);
    }
    // A frame over the budget: its interval is longer than 16.7 ms (60 Hz). The intervals of a
    // screen of 60 Hz come in steps of its vertical blank with some jitter (16.6, 16.8 ms), so
    // there the limit is one and a half blanks, the middle between one blank and two. A frame
    // over two budgets missed two blanks or more (33.4 ms, two and a half blanks at 60 Hz).
    const double budget           = std::max(kFrameBudgetMs, 1.5 * refresh_interval_ms_);
    const double two_budget       = std::max(2.0 * kFrameBudgetMs, 2.5 * refresh_interval_ms_);
    int          over_budget      = 0;
    int          over_two_budgets = 0;
    for (const double interval : intervals) {
      over_budget += interval > budget ? 1 : 0;
      over_two_budgets += interval > two_budget ? 1 : 0;
    }
    QJsonObject frames                          = Summary(intervals);
    frames[QStringLiteral("overBudget")]        = over_budget;
    frames[QStringLiteral("overTwoBudgets")]    = over_two_budgets;
    frames[QStringLiteral("budgetMs")]          = budget;
    frames[QStringLiteral("twoBudgetsMs")]      = two_budget;
    frames[QStringLiteral("refreshIntervalMs")] = refresh_interval_ms_;
    return frames;
  }

  /// The frames after @p begin until @p end whose interval is over the budget: the interval, the
  /// own time of the GUI events in it (guiBusyMs), and the largest phases of the
  /// qt.scenegraph.time.renderloop lines in it. A frame with little GUI time waited for the
  /// render thread or for a processor.
  auto SlowFrames(qint64 begin, qint64 end) const -> QJsonArray {
    const double budget = std::max(kFrameBudgetMs, 1.5 * refresh_interval_ms_);
    QJsonArray   frames;
    for (size_t i = 1; i < gui_frames_.size(); ++i) {
      if (gui_frames_[i] <= begin || gui_frames_[i] > end) {
        continue;
      }
      const double interval = static_cast<double>(gui_frames_[i] - gui_frames_[i - 1]) / 1.0e6;
      if (interval <= budget) {
        continue;
      }
      int gui_max[4]{};
      int render_max[4]{};
      for (const auto& line :
           RenderLoopLog::Instance().LinesBetween(gui_frames_[i - 1], gui_frames_[i])) {
        auto* target = line.gui ? gui_max : render_max;
        for (int k = 0; k < 4; ++k) {
          target[k] = std::max(target[k], line.values[k]);
        }
      }
      frames.append(QJsonObject{
          {QStringLiteral("atMs"), static_cast<double>(gui_frames_[i] - operation_begin_) / 1.0e6},
          {QStringLiteral("intervalMs"), interval},
          {QStringLiteral("guiBusyMs"),
           static_cast<double>(gui_frame_busy_ns_[i] - gui_frame_busy_ns_[i - 1]) / 1.0e6},
          {QStringLiteral("blockedForSyncMs"), gui_max[2]},
          {QStringLiteral("renderTotalMs"), render_max[0]},
          {QStringLiteral("renderSyncMs"), render_max[1]},
          {QStringLiteral("renderRenderMs"), render_max[2]},
          {QStringLiteral("renderSwapMs"), render_max[3]}});
    }
    return frames;
  }

  /// The GUI events between @p begin and @p end with the longest own time, longest first.
  auto LongEvents(qint64 begin, qint64 end) const -> QJsonArray {
    std::vector<const LongEvent*> events;
    for (const auto& event : long_events_) {
      if (event.begin_ns >= begin && event.end_ns <= end) {
        events.push_back(&event);
      }
    }
    std::sort(events.begin(), events.end(),
              [](const auto* a, const auto* b) { return a->self_ns > b->self_ns; });
    QJsonArray array;
    for (size_t i = 0; i < std::min<size_t>(events.size(), 8); ++i) {
      array.append(
          QJsonObject{{QStringLiteral("receiver"), events[i]->receiver},
                      {QStringLiteral("type"), events[i]->type},
                      {QStringLiteral("atMs"),
                       static_cast<double>(events[i]->begin_ns - operation_begin_) / 1.0e6},
                      {QStringLiteral("selfMs"), static_cast<double>(events[i]->self_ns) / 1.0e6}});
    }
    return array;
  }

  /// The durations of the @p calls that start after @p begin and end by @p end, with the
  /// duration of the first of them.
  static auto CallValues(const std::vector<std::pair<qint64, qint64>>& calls, qint64 begin,
                         qint64 end) -> QJsonObject {
    std::vector<double> durations;
    for (const auto& [begin_ns, end_ns] : calls) {
      if (begin_ns >= begin && end_ns <= end) {
        durations.push_back(static_cast<double>(end_ns - begin_ns) / 1.0e6);
      }
    }
    const double first              = durations.empty() ? 0.0 : durations.front();
    QJsonObject  values             = Summary(std::move(durations));
    values[QStringLiteral("first")] = first;
    return values;
  }

  ApplicationModuleHost*                    host_ = nullptr;
  editor_rhi::EditorStartupResult           startup_;
  QQmlEngine*                               engine_ = nullptr;
  QPointer<QQuickWindow>                    main_window_;
  QVariantMap                               config_;
  QString                                   project_copy_;
  double                                    refresh_interval_ms_  = 16.7;
  bool                                      render_loop_captured_ = false;
  std::vector<qint64>                       gui_frames_;
  /// gui_busy_ns_ at each frame of gui_frames_.
  std::vector<qint64>                       gui_frame_busy_ns_;
  /// The sum of the own times of all events of the GUI thread.
  qint64                                    gui_busy_ns_ = 0;
  std::vector<std::pair<qint64, qint64>>    publish_calls_;
  std::vector<std::pair<qint64, qint64>>    tile_layer_calls_;
  std::vector<LongEvent>                    long_events_;
  bool                                      reset_in_call_ = false;
  QString                                   operation_;
  QVariantMap                               conditions_;
  qint64                                    operation_begin_ = 0;
  QMap<QString, qint64>                     phase_marks_;
  static auto FailedThumbnailsPath() -> QString {
    return QDir(EnvPath("ALCEDO_FRAME_TIME_CACHE_ROOT"))
        .filePath(QStringLiteral("failed_thumbnails.json"));
  }

  QSet<uint>                                failed_thumbnails_;
  QMetaObject::Connection                   failed_thumbnail_connection_;
  std::vector<std::vector<sl_element_id_t>> pending_stacks_;
  QJsonArray                                stack_ids_;
};

/// QApplication that times the events of the GUI thread: each queued call to LibraryModule (the
/// call that runs LibraryModule::PublishRefresh, see FrameTimeRecorder::EndLibraryCall), each
/// queued call to a LibraryTileLayer, and the own time of every event (the long events).
class FrameTimeApplication : public QApplication {
 public:
  using QApplication::QApplication;
  void SetRecorder(FrameTimeRecorder* recorder) { recorder_ = recorder; }

  bool notify(QObject* receiver, QEvent* event) override {
    if (recorder_ == nullptr || QThread::currentThread() != thread()) {
      return QApplication::notify(receiver, event);
    }
    // The receiver can delete itself in its handler: read its names first.
    const char*   class_name  = receiver->metaObject()->className();
    const QString object_name = receiver->objectName();
    const auto    type        = event->type();
    const bool    meta_call   = type == QEvent::MetaCall;
    const bool    tile_layer  = meta_call && qobject_cast<LibraryTileLayer*>(receiver);
    const bool    library_call =
        meta_call && receiver == recorder_->library() && library_call_depth_ == 0;
    if (library_call) {
      ++library_call_depth_;
      recorder_->BeginLibraryCall();
    }
    nested_ns_.push_back(0);
    const qint64 begin  = NowNs();
    const bool   result = QApplication::notify(receiver, event);
    const qint64 end     = NowNs();
    // The own time of the event: without the events of the event loops that it ran.
    const qint64 self_ns = (end - begin) - nested_ns_.back();
    nested_ns_.pop_back();
    if (!nested_ns_.empty()) {
      nested_ns_.back() += end - begin;
    }
    if (library_call) {
      recorder_->EndLibraryCall(begin, end);
      --library_call_depth_;
    }
    if (tile_layer) {
      recorder_->EndTileLayerCall(begin, end);
    }
    recorder_->EndEvent(class_name, object_name, type, begin, end, self_ns);
    return result;
  }

 private:
  FrameTimeRecorder*  recorder_           = nullptr;
  int                 library_call_depth_ = 0;
  std::vector<qint64> nested_ns_;
};

/// Each window of the process shows without activation: the measurement does not take the
/// keyboard focus from the user. Qt Quick Test activates its own window; a window with
/// Qt::WindowDoesNotAcceptFocus refuses it.
class ShowWithoutActivation : public QObject {
 public:
  using QObject::QObject;
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() == QEvent::PlatformSurface) {
      auto* surface = static_cast<QPlatformSurfaceEvent*>(event);
      auto* window  = qobject_cast<QWindow*>(watched);
      if (window != nullptr &&
          surface->surfaceEventType() == QPlatformSurfaceEvent::SurfaceCreated) {
        window->setProperty("_q_showWithoutActivating", true);
        window->setFlags(window->flags() | Qt::WindowDoesNotAcceptFocus);
      }
    }
    return false;
  }
};

/// Qt Quick Test setup: the engine of the test file gets the context properties of alcedo_main.
class FrameTimeSetup : public QObject {
  Q_OBJECT
 public:
  FrameTimeSetup(ApplicationModuleHost* host, LanguageManager* language,
                 FrameTimeRecorder* recorder)
      : host_(host), language_(language), recorder_(recorder) {}

 public slots:
  void qmlEngineAvailable(QQmlEngine* engine) {
    engine->addImportPath(QStringLiteral("qrc:/"));
    QuickQanava::initialize(engine);
    language_->AttachEngine(engine);
    host_->AttachQmlEngine(engine);
    auto* context = engine->rootContext();
    context->setContextProperty(QStringLiteral("appModules"), host_);
    context->setContextProperty(QStringLiteral("appTheme"), &AppTheme::Instance());
    context->setContextProperty(QStringLiteral("languageManager"), language_);
    context->setContextProperty(QStringLiteral("automationMode"), QVariant(false));
    // Main.qml stays hidden until createMainWindow sets nativeFrameReady (as in alcedo_main,
    // where the native frame and the editor display are installed first).
    context->setContextProperty(QStringLiteral("nativeFrameManaged"), QVariant(true));
    context->setContextProperty(QStringLiteral("frameRecorder"), recorder_);
    recorder_->SetEngine(engine);
  }

 private:
  ApplicationModuleHost* host_     = nullptr;
  LanguageManager*       language_ = nullptr;
  FrameTimeRecorder*     recorder_ = nullptr;
};

}  // namespace alcedo::ui::frametime

int main(int argc, char** argv) {
  using namespace alcedo::ui;
  using namespace alcedo::ui::frametime;

  // The settings of the run: an INI file in the work folder, so the settings of Alcedo Studio do
  // not change. The thumbnail disk cache and the photo layout of the run are written there.
  QCoreApplication::setOrganizationName(QStringLiteral("Alcedo"));
  QCoreApplication::setOrganizationDomain(QStringLiteral("alcedo.app"));
  QCoreApplication::setApplicationName(QStringLiteral("Alcedo"));
  const QString work_dir = EnvPath("ALCEDO_FRAME_TIME_WORK_DIR");
  if (work_dir.isEmpty() || EnvPath("ALCEDO_FRAME_TIME_PROJECT").isEmpty() ||
      EnvPath("ALCEDO_FRAME_TIME_CACHE_ROOT").isEmpty()) {
    std::fprintf(stderr,
                 "Set ALCEDO_FRAME_TIME_WORK_DIR, ALCEDO_FRAME_TIME_PROJECT, and "
                 "ALCEDO_FRAME_TIME_CACHE_ROOT (scripts/library_frame_time.py sets them).\n");
    return 2;
  }
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                     work_dir + QStringLiteral("/settings"));
  {
    QSettings settings;
    settings.setValue(QStringLiteral("thumbnailCache/rootPath"),
                      EnvPath("ALCEDO_FRAME_TIME_CACHE_ROOT"));
    const QString layout =
        qEnvironmentVariable("ALCEDO_FRAME_TIME_LAYOUT", QStringLiteral("classic"));
    settings.setValue(QStringLiteral("library/gridLayout"), layout);
  }
  // A measurement function runs for minutes.
  if (qEnvironmentVariableIsEmpty("QTEST_FUNCTION_TIMEOUT")) {
    qputenv("QTEST_FUNCTION_TIMEOUT", QByteArray("3600000"));
  }

  QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
      Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
  alcedo::editor_rhi::ConfigureVulkanPipelineCacheFolder();
  if (!alcedo::editor_rhi::IsVulkanEditorAvailableInThisBuild()) {
    std::fprintf(stderr, "This build has no Vulkan editor.\n");
    return 1;
  }
  QQuickWindow::setGraphicsApi(alcedo::editor_rhi::EditorQtGraphicsApi());
  alcedo::TimeProvider::Refresh();

  FrameTimeApplication app(argc, argv);
  std::setlocale(LC_NUMERIC, "C");
  ShowWithoutActivation show_without_activation;
  app.installEventFilter(&show_without_activation);

  const auto startup = alcedo::editor_rhi::ApplyEditorBackendBeforeWindow();
  if (!startup.ok) {
    std::fprintf(stderr, "Editor backend start failed (vulkan): %s\n", startup.error.c_str());
    return 1;
  }
  {
    QFont font = app.font();
    font.setStyleStrategy(QFont::PreferAntialias);
    app.setFont(font);
  }
  AppTheme::RegisterFonts();
  LanguageManager language_manager(&app);
  AppTheme::SetEffectiveLanguageCode(language_manager.EffectiveLanguageCode());
  AppTheme::ApplyApplicationFont(app);
  QQuickStyle::setStyle(QStringLiteral("Basic"));

  int exit_code = 0;
  {
    ApplicationModuleHost host;
    host.library()->SetStackDisplayEnabled(true);
    host.project()->SetRuntimeAcceleratorPreference(alcedo::AcceleratorBackendPreference::Vulkan);
    host.project()->SetAcceleratorStartInfo(
        QString::fromStdString(startup.diagnostics.adapter_description),
        QString::fromStdString(startup.diagnostics.driver_version),
        ProjectModule::StartCheckState::NotRun);
    RegisterApplicationModuleTypes();
    alcedo::editor_rhi::RegisterEditorViewportQmlTypes();

    FrameTimeRecorder recorder(&host, startup);
    app.SetRecorder(&recorder);
    FrameTimeSetup setup(&host, &language_manager, &recorder);
    exit_code = quick_test_main_with_setup(argc, argv, "LibraryFrameTimeQuickTest",
                                           QUICK_TEST_SOURCE_DIR, &setup);
    app.SetRecorder(nullptr);
  }
  return exit_code;
}

#include "library_frame_time_quicktest.moc"
