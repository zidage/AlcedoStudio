//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <QApplication>
#include <QCoreApplication>
#include <QDebug>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QIcon>
#include <QObject>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlError>
#include <QQmlExtensionPlugin>
#include <qqml.h>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QWindow>
#include <QMessageBox>
#include <QSettings>
#include <QTimer>
#include <QString>
#include <QtGlobal>

#include <QuickQanava>

#include <clocale>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "ui/alcedo_main/album_backend/application_module_host.hpp"
#include "ui/alcedo_main/album_backend/error_record_service.hpp"
#include "alcedo_version.hpp"
#include "automation/automation_session_file.hpp"
#include "ui/alcedo_main/application_module_qml_types.hpp"
#include "ui/alcedo_main/app_theme.hpp"
#include "ui/alcedo_main/automation/automation_host_session.hpp"
#include "ui/alcedo_main/automation/headless_host.hpp"
#include "ui/alcedo_main/album_backend/editor_scope_controller.hpp"
#include "ui/alcedo_main/i18n.hpp"
#include "ui/alcedo_main/language_manager.hpp"
#include "ui/editor_rhi/editor_backend.hpp"
#include "ui/editor_rhi/editor_startup.hpp"
#include "ui/editor_rhi/gpu_driver_identity.hpp"
#include "ui/editor_rhi/editor_viewport_item.hpp"
#include "ui/editor_rhi/vulkan_start_check.hpp"
#include "utils/diagnostics/app_logging.hpp"
#include "utils/diagnostics/error_record.hpp"
#include "utils/diagnostics/preview_performance.hpp"
#include "utils/clock/time_provider.hpp"

Q_IMPORT_QML_PLUGIN(QuickQanavaPlugin)

#ifdef Q_OS_WIN
#include "windows_frameless_window.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#ifdef Q_OS_MACOS
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>

#include "app/legacy_bundle_name.hpp"
#include "macos_frameless_window.hpp"

#include <mach-o/dyld.h>
#endif

namespace {

#ifdef Q_OS_MACOS
/**
 * @brief Gives an installed app with the name of the releases up to 0.3.8 its current name.
 *
 * The in-app update of those releases installs the new app under the old file name. The app
 * renames its bundle to AltRaw.app, moves the update backups with the old name to the Trash, and
 * starts again from the new path.
 *
 * @return True when the app started again from the new path, so this process must end.
 */
[[nodiscard]] auto RestartUnderCurrentBundleName() -> bool {
  char     buffer[4096] = {};
  uint32_t size         = sizeof(buffer);
  if (_NSGetExecutablePath(buffer, &size) != 0) {
    return false;
  }
  const QFileInfo executable(QFileInfo(QString::fromUtf8(buffer)).canonicalFilePath());
  QDir            bundle = executable.dir();  // <bundle>/Contents/MacOS
  if (bundle.dirName() != QStringLiteral("MacOS") || !bundle.cdUp() || !bundle.cdUp()) {
    return false;
  }
  const QString old_path = bundle.absolutePath();
  const QString new_path = altraw::MoveLegacyBundleToCurrentName(
      old_path, {QStringLiteral("/Applications"), QDir::home().filePath(QStringLiteral("Applications"))});
  if (new_path.isEmpty()) {
    return false;
  }
  if (!QProcess::startDetached(QStringLiteral("/usr/bin/open"), {QStringLiteral("-n"), new_path})) {
    QDir().rename(new_path, old_path);
    return false;
  }
  for (const QString& backup : altraw::LegacyUpdateBackups(QFileInfo(new_path).dir().path())) {
    QFile::moveToTrash(backup);
  }
  return true;
}
#endif

[[nodiscard]] auto HasFlag(int argc, char** argv, std::string_view flag) -> bool {
  for (int i = 1; i < argc; ++i) {
    if (std::string_view(argv[i] ? argv[i] : "") == flag) {
      return true;
    }
  }
  return false;
}

auto FindArgValue(int argc, char** argv, std::string_view option_name)
    -> std::optional<std::string_view> {
  const std::string opt_eq = std::string(option_name) + "=";
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i] ? argv[i] : "");
    if (arg == option_name) {
      if (i + 1 < argc && argv[i + 1]) {
        return std::string_view(argv[i + 1]);
      }
      return std::nullopt;
    }
    if (arg.rfind(opt_eq, 0) == 0) {
      return arg.substr(opt_eq.size());
    }
  }
  return std::nullopt;
}

/// `--test-error-record=<category token>`: the GUI start reports a record of that category after
/// the window shows (#1300), for example `device_lost`.
constexpr std::string_view kTestErrorRecordArgument = "--test-error-record";

/// The failure of the Vulkan start (#1301, #1409): the error record line with the category as the
/// key, then a message box with the title of the record, the log file, the link to the last release
/// with the CUDA, OpenCL, and Metal backends, and the error text under Show Details. The start then
/// ends; no start tries a second backend. A GUI automation session writes the log only.
void ReportBackendStartFailure(const altraw::ErrorRecord& record, const QString& log_path) {
  qCCritical(altraw::diag::gpuLog).noquote()
      << QStringLiteral("editor.backend.start_failed backend=vulkan %1")
             .arg(QString::fromStdString(altraw::ErrorRecordLogLine(record)));
  if (altraw::automation::IsGuiAutomationServerEnabled()) {
    return;
  }
  const QString release_url = QString::fromLatin1(altraw::kLastMultiBackendReleaseUrl);
  QMessageBox box(QMessageBox::Critical, QStringLiteral("AltRaw"), QString{}, QMessageBox::Ok);
  box.setTextFormat(Qt::RichText);
  box.setText(QStringLiteral("<p><b>%1</b></p><p>%2</p>")
                  .arg(altraw::ui::Tr("AltRaw cannot start a GPU backend.").toHtmlEscaped(),
                       altraw::ui::ErrorRecordTitle(record).Render().toHtmlEscaped()));
  box.setInformativeText(
      QStringLiteral("<p>%1</p><p><a href=\"%2\">%3</a></p>")
          .arg(altraw::ui::Tr("Log file: %1").arg(log_path).toHtmlEscaped(),
               release_url.toHtmlEscaped(),
               altraw::ui::Tr("Previous Release").toHtmlEscaped()));
  box.setDetailedText(QString::fromStdString(record.detail));
  box.setTextInteractionFlags(Qt::TextBrowserInteraction);
  // The update helper starts the application from the background: Windows does not give the first
  // window of such a process the foreground, and the message can open behind other windows.
  box.setWindowFlag(Qt::WindowStaysOnTopHint);
  box.exec();
}

constexpr char kQuickQanavaImportProbeQml[] = R"qml(
import QtQuick
import QuickQanava 2.0 as Qan
Item { objectName: "quickQanavaImportProbe" }
)qml";

/**
 * @brief Load the pinned QuickQanava module and exit without opening the app.
 *
 * Used by install/package verification. Does not initialize an editor backend,
 * create a window, or start a photo render. Failure prints the real QML error
 * and returns a non-zero status; there is no substitute canvas.
 *
 * @pre A QApplication exists. QuickQanava is linked and the QML plugin is
 *      imported. @p engine has `qrc:/` on its import path.
 * @return 0 when the probe object is created; 1 when the import or create fails.
 */
auto VerifyQuickQanavaQmlImport(QQmlEngine& engine) -> int {
  QuickQanava::initialize(&engine);
  QQmlComponent component(&engine);
  component.setData(QByteArray(kQuickQanavaImportProbeQml),
                    QUrl(QStringLiteral("qrc:/QuickQanavaImportProbe.qml")));
  if (component.isError()) {
    const auto errors = component.errors();
    for (const auto& error : errors) {
      std::fprintf(stderr, "%s\n", qPrintable(error.toString()));
    }
    return 1;
  }
  std::unique_ptr<QObject> probe{component.create()};
  if (probe == nullptr || probe->objectName() != QLatin1String("quickQanavaImportProbe")) {
    std::fprintf(stderr, "QuickQanava import probe failed to create an Item\n");
    return 1;
  }
  std::fprintf(stdout, "qml.imports.ok=QuickQanava\n");
  std::fflush(stdout);
  return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
  // Keep the same org/app identity ProjectModule uses after QApplication exists.
  QCoreApplication::setOrganizationName(QStringLiteral("Alcedo"));
  QCoreApplication::setOrganizationDomain(QStringLiteral("alcedo.app"));
  QCoreApplication::setApplicationName(QStringLiteral("Alcedo"));
  QCoreApplication::setApplicationVersion(QStringLiteral(ALCEDO_APP_VERSION));
  // Before the first Vulkan context: the editor start and the render executors create it (#1289).
  altraw::editor_rhi::ConfigureVulkanPipelineCacheFolder();

  // The headless automation host runs without a GUI application, QML, or a window.
  if (altraw::automation::IsHeadlessHostRequested(argc, argv)) {
    return altraw::automation::RunHeadlessHost(argc, argv);
  }

#ifdef Q_OS_MACOS
  // A start without arguments is a start by the user or by the update helper.
  if (argc == 1 && RestartUnderCurrentBundleName()) {
    return 0;
  }
#endif

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
  QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
  QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#else
  QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
      Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
#endif

  if (HasFlag(argc, argv, "--verify-qml-imports")) {
    QApplication app(argc, argv);
    QQuickStyle::setStyle("Basic");
    QQmlEngine engine;
    engine.addImportPath("qrc:/");
    return VerifyQuickQanavaQmlImport(engine);
  }

  // Each start uses Vulkan, the one backend (#1408, #1409). A failure reports the error and ends
  // the start with a nonzero exit code; no start tries a second backend.

  // The GPU driver identity of this start: the saved start check pass holds it.
  const std::string gpu_driver_identity = altraw::editor_rhi::CurrentGpuDriverIdentity();
  // The start override of "Use <backend> and Restart" (#1300), the Vulkan session marker (#1303),
  // and the backend choice of Settings > Acceleration (#1417) of older versions select nothing.
  bool              retired_start_override_removed  = false;
  bool              retired_session_marker_removed  = false;
  bool              retired_backend_choice_removed  = false;
  {
    QSettings settings;
    retired_start_override_removed = altraw::editor_rhi::RemoveRetiredVulkanStartOverride(settings);
    retired_session_marker_removed = altraw::editor_rhi::RemoveRetiredVulkanSessionKeys(settings);
    retired_backend_choice_removed = altraw::editor_rhi::RemoveRetiredBackendChoice(settings);
  }

  // The failure of this start: the start ends with the message of ReportBackendStartFailure.
  std::optional<altraw::ErrorRecord> start_failure;
  // The Vulkan start check in a child process (#1302): each Vulkan start runs it unless a pass is
  // saved for this GPU driver and application version. A failure ends the start.
  std::string                        start_check_log;
  // Settings > Acceleration shows the state of the check (#1417).
  auto start_check_state = altraw::ui::ProjectModule::StartCheckState::NotRun;
  if (altraw::editor_rhi::IsVulkanEditorAvailableInThisBuild()) {
    QSettings  settings;
    const auto check = altraw::editor_rhi::RunVulkanStartCheckForStart(settings);
    start_check_log =
        altraw::editor_rhi::VulkanStartCheckLogLine(check, gpu_driver_identity);
    start_check_state = check.state == altraw::editor_rhi::VulkanStartCheckResult::State::Saved
                            ? altraw::ui::ProjectModule::StartCheckState::PassSaved
                            : altraw::ui::ProjectModule::StartCheckState::Passed;
    // The log file starts after QApplication; this line reaches stderr.
    qCInfo(altraw::diag::appLog, "%s", start_check_log.c_str());
    if (check.state == altraw::editor_rhi::VulkanStartCheckResult::State::Failed) {
      start_failure =
          altraw::MakeErrorRecord(altraw::ErrorCategory::StartCheckFailed, check.detail);
    }
  }
  // Before QApplication: the probe of the backend. The Vulkan context is created here.
  if (!start_failure.has_value()) {
    const std::string probe_error = altraw::editor_rhi::ProbeEditorBackendBeforeApplication();
    if (!probe_error.empty()) {
      // The log file starts after QApplication; this line reaches stderr.
      qCWarning(altraw::diag::appLog, "editor.backend.start_failed backend=vulkan error=%s",
                probe_error.c_str());
      start_failure = altraw::ErrorRecordForBackendStartFailure(probe_error);
    }
  }

  // Graphics API must be locked before QApplication creates any RHI/window
  // scaffolding. ApplyEditorBackendBeforeWindow repeats the same selection after
  // QApp for adapter init.
  // Vulkan displays with Vulkan on Windows and with Metal on macOS (#1036, phase VK24).
  QQuickWindow::setGraphicsApi(altraw::editor_rhi::EditorQtGraphicsApi());

  altraw::TimeProvider::Refresh();

  QApplication app(argc, argv);
  // QApplication applies the user's locale on macOS and Linux (setlocale(LC_ALL, "")). Keep
  // number parsing and formatting in the C locale, as Qt recommends: .cube LUT values, search
  // terms like f/2.8 and lens names all use a decimal point, and strtof/stod/snprintf would
  // read or write a decimal comma under locales such as de_DE.
  std::setlocale(LC_NUMERIC, "C");
  const QString log_path = altraw::diag::InitializeApplicationLogging();
  // Preview timing is a developer diagnostic. Turn it on only when
  // ALCEDO_PREVIEW_PERF_LOG names an output file.
  if (!qEnvironmentVariableIsEmpty("ALCEDO_PREVIEW_PERF_LOG")) {
    altraw::diag::PreviewPerformance::Initialize();
  }
  qCInfo(altraw::diag::appLog).noquote()
      << QStringLiteral("app.start log_path=%1").arg(log_path);
  // Before the backend start: the message of a start that cannot start its backend is translated.
  altraw::ui::LanguageManager language_manager(&app);
  if (retired_start_override_removed) {
    qCInfo(altraw::diag::appLog, "editor.backend.start_override.removed reason=vulkan_only");
  }
  if (retired_session_marker_removed) {
    qCInfo(altraw::diag::appLog, "editor.backend.session_marker.removed reason=vulkan_only");
  }
  if (retired_backend_choice_removed) {
    qCInfo(altraw::diag::appLog, "editor.backend.settings_choice.removed reason=vulkan_only");
  }
  if (!start_check_log.empty()) {
    // The line before QApplication reached stderr only.
    qCInfo(altraw::diag::appLog, "%s", start_check_log.c_str());
  }

  // After QApplication, before any QQuickWindow / QML load: the graphics API and the Vulkan
  // display objects of Qt Quick.
  altraw::editor_rhi::EditorStartupResult startup;
  if (!start_failure.has_value()) {
    startup = altraw::editor_rhi::ApplyEditorBackendBeforeWindow();
    if (!startup.ok) {
      start_failure = altraw::ErrorRecordForBackendStartFailure(startup.error);
    }
  }
  if (start_failure.has_value()) {
    ReportBackendStartFailure(*start_failure, log_path);
    altraw::diag::PreviewPerformance::Shutdown();
    altraw::diag::ShutdownApplicationLogging();
    return 1;
  }
  qCInfo(altraw::diag::appLog).noquote()
      << QStringLiteral("editor.backend=%1 qt_api=%2 adapter=%3")
             .arg(QString::fromStdString(startup.diagnostics.backend_name),
                  QString::fromStdString(startup.diagnostics.qt_graphics_api),
                  QString::fromStdString(startup.diagnostics.adapter_description.empty()
                                             ? startup.diagnostics.notes
                                             : startup.diagnostics.adapter_description));

  // Window, taskbar, and Alt-Tab icon on Windows and Linux. Every size of the Porcelain package
  // up to 256 px is added at its own pixel size, so Qt uses the hand-drawn 16 to 32 px images
  // instead of scaling a large one. They are the same pixels as the frames of the Windows ICO
  // that alcedo_main.rc compiles for Explorer, Start Menu, and desktop shortcuts.
  // On macOS, do not replace the bundle icon at runtime: Dock and Finder load it from the
  // bundle (Assets.car through CFBundleIconName, the ICNS through CFBundleIconFile), and a
  // window icon would replace the system rendering of the layered macOS 26 icon.
#if !defined(Q_OS_MACOS)
  {
    QIcon app_icon;
    for (const int size : {16, 20, 24, 28, 30, 32, 36, 40, 44, 48, 50, 60, 64, 72, 80, 96, 128,
                           192, 256}) {
      app_icon.addFile(QStringLiteral(":/ICON/AltRaw-Porcelain/PNG/AltRaw-%1.png").arg(size),
                       QSize(size, size));
    }
    app.setWindowIcon(app_icon);
  }
#endif
  {
    QFont default_font = app.font();
    default_font.setStyleStrategy(QFont::PreferAntialias);
    app.setFont(default_font);
  }
  altraw::ui::AppTheme::RegisterFonts();
  if (const auto arg = FindArgValue(argc, argv, "--font"); arg.has_value()) {
    altraw::ui::AppTheme::TryRegisterUiFontOverride(QString::fromUtf8(arg->data(), arg->size()));
  } else if (const auto env = qEnvironmentVariable("ALCEDO_FONT_PATH"); !env.isEmpty()) {
    altraw::ui::AppTheme::TryRegisterUiFontOverride(env);
  }
  altraw::ui::AppTheme::SetEffectiveLanguageCode(language_manager.EffectiveLanguageCode());
  altraw::ui::AppTheme::ApplyApplicationFont(app);
  QObject::connect(&language_manager, &altraw::ui::LanguageManager::EffectiveLanguageCodeChanged,
                   &app, [&app, &language_manager]() {
                     altraw::ui::AppTheme::SetEffectiveLanguageCode(
                         language_manager.EffectiveLanguageCode());
                     altraw::ui::AppTheme::ApplyApplicationFont(app);
                   });
  // Basic (not Material): Material injects large paddings, ripples, and layered
  // chrome that break dense editor adjustment panels. Controls paint their own
  // backgrounds; Basic leaves those custom surfaces alone.
  QQuickStyle::setStyle("Basic");

  int  exit_code = 0;
  // The Qt Quick device of the window failed (#1301): the failure is reported one time.
  bool scene_graph_failed = false;
  {
    altraw::ui::ApplicationModuleHost app_modules;
    app_modules.library()->SetStackDisplayEnabled(true);
    app_modules.project()->SetRuntimeAcceleratorPreference(
        altraw::AcceleratorBackendPreference::Vulkan);
    app_modules.project()->SetAcceleratorStartInfo(
        QString::fromStdString(startup.diagnostics.adapter_description),
        QString::fromStdString(startup.diagnostics.driver_version), start_check_state);
    altraw::ui::RegisterApplicationModuleTypes();
    altraw::editor_rhi::RegisterEditorViewportQmlTypes();

    QQmlApplicationEngine engine;
    engine.addImportPath("qrc:/");
    QuickQanava::initialize(&engine);
    language_manager.AttachEngine(&engine);
    app_modules.AttachQmlEngine(&engine);
    engine.rootContext()->setContextProperty("appModules", &app_modules);
    engine.rootContext()->setContextProperty("appTheme", &altraw::ui::AppTheme::Instance());
    engine.rootContext()->setContextProperty("languageManager", &language_manager);
    engine.rootContext()->setContextProperty("automationMode", false);
#ifdef Q_OS_WIN
    engine.rootContext()->setContextProperty("nativeFrameManaged", true);
#else
    engine.rootContext()->setContextProperty("nativeFrameManaged", false);
#endif
    // Production starts as the real maximized app. Tests and the automation host
    // leave this unset so they keep the declared 1200x760 windowed geometry.
    engine.rootContext()->setContextProperty("startMaximized", true);

    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     []() { QCoreApplication::exit(-1); }, Qt::QueuedConnection);

    engine.loadFromModule("Alcedo.Main", "Main");

#ifdef Q_OS_WIN
    altraw::ui::WindowsFramelessWindow native_window_frame;
#endif
#ifdef Q_OS_MACOS
    altraw::ui::MacosFramelessWindow native_window_frame;
#endif

    // Install platform frame behavior before the hidden production window is
    // shown, then bind the editor renderer to that final native window.
    if (!engine.rootObjects().isEmpty()) {
      if (auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst())) {
#ifdef Q_OS_WIN
        if (!native_window_frame.Install(window)) {
          qCWarning(altraw::diag::appLog, "Could not install the native Windows frame integration");
        }
#endif
#ifdef Q_OS_MACOS
        if (!native_window_frame.Install(window)) {
          qCWarning(altraw::diag::appLog,
                    "Could not install the native macOS traffic-light integration");
        }
#endif
        // Qt Quick cannot create its device on the backend of this process (for example on
        // the display device of the Vulkan context): the start failure message, then the end of
        // the process with a nonzero code (#1301, #1409). Without a connection Qt ends the
        // process.
        QObject::connect(
            window, &QQuickWindow::sceneGraphError, &app,
            [&app, &scene_graph_failed, &log_path](QQuickWindow::SceneGraphError,
                                                   const QString& message) {
              if (scene_graph_failed) {
                return;
              }
              scene_graph_failed = true;
              ReportBackendStartFailure(
                  altraw::ErrorRecordForBackendStartFailure(
                      "Qt Quick cannot create its graphics device: " + message.toStdString()),
                  log_path);
              app.exit(1);
            },
            Qt::QueuedConnection);
        altraw::editor_rhi::BindEditorGraphicsToWindow(window, startup);
        app_modules.AttachDisplayWindow(window);
        window->setProperty("nativeFrameReady", true);
        window->showMaximized();
      }
    }

    // The automation server of the GUI host. An agent changes the session state only while it
    // holds agent control. A start failure leaves the app without the server.
    std::optional<altraw::automation::AutomationHostSession> automation_session;
    if (altraw::automation::IsGuiAutomationServerEnabled()) {
      const QString session_dir = altraw::automation::DefaultAutomationSessionDir();
      altraw::automation::AutomationHostSessionOptions session_options;
      session_options.host_mode      = QStringLiteral("gui");
      session_options.session_name   = altraw::automation::GuiAutomationSessionName(session_dir);
      session_options.session_dir    = session_dir;
      session_options.after_shutdown = [&app]() {
        // Quit after the event loop writes the response.
        QMetaObject::invokeMethod(&app, &QCoreApplication::quit, Qt::QueuedConnection);
      };
      automation_session.emplace(&app_modules, std::move(session_options));
      QString session_error;
      if (automation_session->Start(&session_error)) {
        qCInfo(altraw::diag::appLog).noquote()
            << QStringLiteral("automation.session.ready name=%1 socket=%2")
                   .arg(automation_session->session_name(), automation_session->socket_name());
      } else {
        qCWarning(altraw::diag::appLog).noquote()
            << "automation.session.start.failed" << session_error;
        automation_session.reset();
      }
    }

    // A test entry point of the backend error dialog (#1300): --test-error-record=<category>
    // reports a record of that category after the window shows, for example device_lost.
    if (const auto token = FindArgValue(argc, argv, kTestErrorRecordArgument);
        token.has_value()) {
      if (const auto category = altraw::ErrorCategoryFromToken(*token)) {
        QTimer::singleShot(0, &app, [&app_modules, category = *category]() {
          app_modules.error_records()->Report(altraw::MakeErrorRecord(
              category, std::string("Test error record (--test-error-record=") +
                            std::string(altraw::ErrorCategoryToken(category)) + ")"));
        });
      } else {
        qCWarning(altraw::diag::appLog, "Unknown --test-error-record category: %.*s",
                  static_cast<int>(token->size()), token->data());
      }
    }

    exit_code = app.exec();
    if (automation_session.has_value()) {
      automation_session->Stop();
    }
    // The QML engine owns the editor viewport and its frame sink, and it is destroyed before
    // app_modules. Shut the modules down (and drain the in-flight editor frame) while it lives.
    app_modules.Shutdown();
    // The renders have ended; the next start reads the compiled Vulkan pipelines (#1289).
    altraw::editor_rhi::StoreVulkanPipelineCache();
    qCInfo(altraw::diag::appLog) << "app.exit code=" << exit_code;
  }
  // The modules are destroyed above, after the QML engine. The host destructor removes the
  // runtime workspace and writes a removal failure with qWarning, so logging stays up until then.
  altraw::diag::PreviewPerformance::Shutdown();
  altraw::diag::ShutdownApplicationLogging();
  return exit_code;
}
