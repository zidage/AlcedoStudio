//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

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

#include <exiv2/error.hpp>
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
#include "image/exiv2_xmp_toolkit_scope.hpp"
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
#include "ui/editor_rhi/vulkan_session_marker.hpp"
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
#include "macos_frameless_window.hpp"
#endif

namespace {

constexpr auto kAcceleratorBackendSettingsKey = "gpu/acceleratorBackend";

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

// Same semantics as --editor-backend: accept only cuda|opencl|metal|vulkan tokens that
// this build can host (vulkan: Windows builds with ALCEDO_ENABLE_VULKAN, #1036).
// "cpu" and a saved "auto" of an old release are not RHI backends; the start then uses the default.
auto ParseStoredEditorBackendToken(const QString& raw)
    -> std::optional<alcedo::editor_rhi::EditorBackend> {
  const QString stored_value = raw.trimmed().toLower();
  if (stored_value.isEmpty()) {
    return std::nullopt;
  }
  const QByteArray encoded_value = stored_value.toUtf8();
  const auto parsed = alcedo::editor_rhi::ParseEditorBackendToken(
      std::string_view(encoded_value.constData(), static_cast<size_t>(encoded_value.size())));
  if (!parsed.has_value()) {
    qCWarning(alcedo::diag::appLog, "Ignoring unsupported saved accelerator backend: %s",
              encoded_value.constData());
    return std::nullopt;
  }
  if (!alcedo::editor_rhi::IsBackendAvailableInThisBuild(*parsed)) {
    qCWarning(alcedo::diag::appLog, "Saved accelerator backend is unavailable in this build: %s",
              alcedo::editor_rhi::ToString(*parsed));
    return std::nullopt;
  }
  return parsed;
}

// Reads the file that the Settings page writes with QSettings{}. It must be QSettings{} too: on
// macOS Qt names the preferences file after the organization domain ("alcedo.app" ->
// com.alcedo-app.Alcedo.plist), and an explicit organization name gives another file
// (com.alcedo.Alcedo.plist), so the start did not see the choice of the Settings page.
// The start only reads the value (#1284).
// @pre main() has set the organization name, the organization domain, and the application name.
auto ReadConfiguredEditorBackend() -> std::optional<alcedo::editor_rhi::EditorBackend> {
  const QSettings settings;
  const QString   stored_value =
      settings.value(QLatin1String(kAcceleratorBackendSettingsKey)).toString();
  qCInfo(alcedo::diag::appLog, "editor.backend.settings key=%s value=\"%s\" file=%s",
         kAcceleratorBackendSettingsKey, qPrintable(stored_value), qPrintable(settings.fileName()));
  return ParseStoredEditorBackendToken(stored_value);
}

auto ToAcceleratorPreference(alcedo::editor_rhi::EditorBackend backend)
    -> alcedo::AcceleratorBackendPreference {
  switch (backend) {
    case alcedo::editor_rhi::EditorBackend::Cuda:
      return alcedo::AcceleratorBackendPreference::CUDA;
    case alcedo::editor_rhi::EditorBackend::OpenCl:
      return alcedo::AcceleratorBackendPreference::OpenCL;
    case alcedo::editor_rhi::EditorBackend::Metal:
      return alcedo::AcceleratorBackendPreference::Metal;
    case alcedo::editor_rhi::EditorBackend::Vulkan:
      return alcedo::AcceleratorBackendPreference::Vulkan;
  }
  return alcedo::AcceleratorBackendPreference::CPU;
}

/// `--test-error-record=<category token>`: the GUI start reports a record of that category after
/// the window shows (#1300), for example `device_lost`.
constexpr std::string_view kTestErrorRecordArgument = "--test-error-record";

/// The failure of the start on @p backend (#1301, #1409): the error record line with the category
/// as the key, then a message box with the title of the record, the log file, the link to the last
/// release with the CUDA, OpenCL, and Metal backends, and the error text under Show Details. The
/// start then ends; no start tries a second backend. A GUI automation session writes the log only.
void ReportBackendStartFailure(alcedo::editor_rhi::EditorBackend backend,
                               const alcedo::ErrorRecord& record, const QString& log_path) {
  qCCritical(alcedo::diag::gpuLog).noquote()
      << QStringLiteral("editor.backend.start_failed backend=%1 %2")
             .arg(QLatin1String(alcedo::editor_rhi::ToString(backend)),
                  QString::fromStdString(alcedo::ErrorRecordLogLine(record)));
  if (alcedo::automation::IsGuiAutomationServerEnabled()) {
    return;
  }
  const QString release_url = QString::fromLatin1(alcedo::kLastMultiBackendReleaseUrl);
  QMessageBox box(QMessageBox::Critical, QStringLiteral("Alcedo"), QString{}, QMessageBox::Ok);
  box.setTextFormat(Qt::RichText);
  box.setText(QStringLiteral("<p><b>%1</b></p><p>%2</p>")
                  .arg(alcedo::ui::Tr("Alcedo cannot start a GPU backend.").toHtmlEscaped(),
                       alcedo::ui::ErrorRecordTitle(record).Render().toHtmlEscaped()));
  box.setInformativeText(
      QStringLiteral("<p>%1</p><p><a href=\"%2\">%3</a></p>")
          .arg(alcedo::ui::Tr("Log file: %1").arg(log_path).toHtmlEscaped(),
               release_url.toHtmlEscaped(),
               alcedo::ui::Tr("Previous Release").toHtmlEscaped()));
  box.setDetailedText(QString::fromStdString(record.detail));
  box.setTextInteractionFlags(Qt::TextBrowserInteraction);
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
  alcedo::editor_rhi::ConfigureVulkanPipelineCacheFolder();

  // The headless automation host runs without a GUI application, QML, or a window.
  if (alcedo::automation::IsHeadlessHostRequested(argc, argv)) {
    return alcedo::automation::RunHeadlessHost(argc, argv);
  }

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

  // ChooseEditorBackendForStart (#1284, #1409):
  //   1) --editor-backend, used as given
  //   2) a build with Vulkan: Vulkan
  //   3) a build without Vulkan: the saved choice, then the platform default
  // The start uses its one backend. A failure reports the error and ends the start with a nonzero
  // exit code; no start tries a second backend.
  const auto backend_parse = alcedo::editor_rhi::ParseEditorBackendArgs(argc, argv);
  if (backend_parse.present && !backend_parse.error.empty()) {
    qCCritical(alcedo::diag::appLog, "Invalid --editor-backend: %s", backend_parse.error.c_str());
    return 1;
  }

  // The GPU driver identity and the application version of this start: the saved start check
  // pass and the session marker hold them.
  const std::string gpu_driver_identity = alcedo::editor_rhi::CurrentGpuDriverIdentity();
  const std::string app_version         = alcedo::editor_rhi::CurrentApplicationVersion();
  // The start override of "Use <backend> and Restart" of older versions (#1300) selects nothing.
  bool              retired_start_override_removed = false;
  {
    QSettings settings;
    retired_start_override_removed = alcedo::editor_rhi::RemoveRetiredVulkanStartOverride(settings);
  }

  const auto start_choice = alcedo::editor_rhi::ChooseEditorBackendForStart(
      backend_parse.backend,
      backend_parse.backend.has_value() ? std::nullopt : ReadConfiguredEditorBackend());
  if (!start_choice.has_value()) {
    qCCritical(alcedo::diag::appLog, "No editor backend available for this platform/build");
    return 1;
  }
  const alcedo::editor_rhi::EditorBackend editor_backend = start_choice->backend;
  const char*                             backend_source = "default";
  switch (start_choice->source) {
    case alcedo::editor_rhi::EditorBackendSource::CommandLine:
      backend_source = "cli";
      break;
    case alcedo::editor_rhi::EditorBackendSource::Settings:
      backend_source = "settings";
      break;
    case alcedo::editor_rhi::EditorBackendSource::Default:
      backend_source = "default";
      break;
  }

  // The Vulkan session marker (#1303): the marker of a Vulkan session that ended without a clean
  // exit before its first editor frame is logged as the record previous_session_crashed and
  // removed; the start keeps its backend. A Vulkan start writes its own marker before it creates
  // the Vulkan context, so a crash or a hang of the driver from here on is seen by the next start.
  std::string                session_marker_log;
  std::optional<std::string> previous_session_crash;
  {
    QSettings  settings;
    const auto marker = alcedo::editor_rhi::ResolveVulkanSessionMarker(
        settings, *start_choice, gpu_driver_identity, app_version);
    session_marker_log =
        alcedo::editor_rhi::VulkanSessionMarkerLogLine(marker, gpu_driver_identity, app_version);
    if (!session_marker_log.empty()) {
      qCInfo(alcedo::diag::appLog, "%s", session_marker_log.c_str());
    }
    if (marker.state == alcedo::editor_rhi::VulkanSessionMarkerState::Crashed &&
        marker.action == alcedo::editor_rhi::VulkanSessionMarkerAction::Removed) {
      previous_session_crash = alcedo::editor_rhi::PreviousSessionCrashedDetail(*marker.marker);
    }
  }

  // The failure of this start: the start ends with the message of ReportBackendStartFailure.
  std::optional<alcedo::ErrorRecord> start_failure;
  // The Vulkan start check in a child process (#1302): each Vulkan start runs it unless a pass is
  // saved for this GPU driver and application version. A failure ends the start.
  std::string                        start_check_log;
  if (alcedo::editor_rhi::VulkanStartCheckApplies(editor_backend)) {
    QSettings  settings;
    const auto check = alcedo::editor_rhi::RunVulkanStartCheckForStart(settings);
    start_check_log =
        alcedo::editor_rhi::VulkanStartCheckLogLine(check, gpu_driver_identity);
    // The log file starts after QApplication; this line reaches stderr.
    qCInfo(alcedo::diag::appLog, "%s", start_check_log.c_str());
    if (check.state == alcedo::editor_rhi::VulkanStartCheckResult::State::Failed) {
      start_failure =
          alcedo::MakeErrorRecord(alcedo::ErrorCategory::StartCheckFailed, check.detail);
    }
  }
  // The marker is written after the start check: the check runs in a child process.
  bool session_marker_written = false;
  if (!start_failure.has_value() && editor_backend == alcedo::editor_rhi::EditorBackend::Vulkan) {
    QSettings settings;
    alcedo::editor_rhi::WriteVulkanSessionMarker(
        settings,
        alcedo::editor_rhi::VulkanSessionMarkerForThisProcess(gpu_driver_identity, app_version));
    session_marker_written = true;
  }
  // A start that fails with a reported error did not crash.
  const auto remove_session_marker = [&session_marker_written](const char* reason) {
    if (!session_marker_written) {
      return;
    }
    QSettings settings;
    alcedo::editor_rhi::ClearVulkanSessionMarker(settings);
    session_marker_written = false;
    qCInfo(alcedo::diag::appLog, "editor.backend.session_marker.removed reason=%s", reason);
  };

  // Before QApplication: the probe of the backend. The Vulkan context is created here.
  if (!start_failure.has_value()) {
    const std::string probe_error =
        alcedo::editor_rhi::ProbeEditorBackendBeforeApplication(editor_backend);
    if (!probe_error.empty()) {
      // The log file starts after QApplication; this line reaches stderr.
      qCWarning(alcedo::diag::appLog, "editor.backend.start_failed backend=%s error=%s",
                alcedo::editor_rhi::ToString(editor_backend), probe_error.c_str());
      start_failure = alcedo::ErrorRecordForBackendStartFailure(probe_error);
    }
  }

  // Graphics API must be locked before QApplication creates any RHI/window
  // scaffolding. ApplyEditorBackendBeforeWindow repeats the same selection after
  // QApp for adapter init; doing both keeps OpenCL from silently landing on D3D11.
  if (editor_backend == alcedo::editor_rhi::EditorBackend::OpenCl) {
    QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
  }
  // Vulkan displays with Vulkan on Windows and with Metal on macOS (#1036, phase VK24).
  QQuickWindow::setGraphicsApi(alcedo::editor_rhi::QtGraphicsApiOf(editor_backend));

  alcedo::TimeProvider::Refresh();
  Exiv2::LogMsg::setLevel(Exiv2::LogMsg::Level::error);
  // Thumbnail and import workers read XMP in parallel; the toolkit must start before they do.
  const alcedo::Exiv2XmpToolkitScope xmp_toolkit;
  if (!xmp_toolkit.initialized()) {
    qCCritical(alcedo::diag::appLog, "The Exiv2 XMP toolkit cannot be initialized");
    remove_session_marker("start_failed");
    return 1;
  }

  QApplication app(argc, argv);
  // QApplication applies the user's locale on macOS and Linux (setlocale(LC_ALL, "")). Keep
  // number parsing and formatting in the C locale, as Qt recommends: .cube LUT values, search
  // terms like f/2.8 and lens names all use a decimal point, and strtof/stod/snprintf would
  // read or write a decimal comma under locales such as de_DE.
  std::setlocale(LC_NUMERIC, "C");
  const QString log_path = alcedo::diag::InitializeApplicationLogging();
  // Preview timing is a developer diagnostic. Turn it on only when
  // ALCEDO_PREVIEW_PERF_LOG names an output file.
  if (!qEnvironmentVariableIsEmpty("ALCEDO_PREVIEW_PERF_LOG")) {
    alcedo::diag::PreviewPerformance::Initialize();
  }
  qCInfo(alcedo::diag::appLog).noquote()
      << QStringLiteral("app.start log_path=%1").arg(log_path);
  // Before the backend start: the message of a start that cannot start its backend is translated.
  alcedo::ui::LanguageManager language_manager(&app);
  if (retired_start_override_removed) {
    qCInfo(alcedo::diag::appLog, "editor.backend.start_override.removed reason=vulkan_only");
  }
  if (!start_check_log.empty()) {
    // The line before QApplication reached stderr only.
    qCInfo(alcedo::diag::appLog, "%s", start_check_log.c_str());
  }
  if (!session_marker_log.empty()) {
    qCInfo(alcedo::diag::appLog, "%s", session_marker_log.c_str());
  }
  if (previous_session_crash.has_value()) {
    qCWarning(alcedo::diag::gpuLog).noquote() << QString::fromStdString(
        alcedo::ErrorRecordLogLine(alcedo::MakeErrorRecord(
            alcedo::ErrorCategory::PreviousSessionCrashed, *previous_session_crash)));
  }

  // After QApplication, before any QQuickWindow / QML load: select graphics API
  // and initialize CUDA adapter or OpenCL/GL sharing.
  alcedo::editor_rhi::EditorStartupResult startup;
  if (!start_failure.has_value()) {
    startup = alcedo::editor_rhi::ApplyEditorBackendBeforeWindow(editor_backend);
    if (!startup.ok) {
      start_failure = alcedo::ErrorRecordForBackendStartFailure(startup.error);
    }
  }
  if (start_failure.has_value()) {
    remove_session_marker("start_failed");
    ReportBackendStartFailure(editor_backend, *start_failure, log_path);
    alcedo::diag::PreviewPerformance::Shutdown();
    alcedo::diag::ShutdownApplicationLogging();
    return 1;
  }
  qCInfo(alcedo::diag::appLog).noquote()
      << QStringLiteral("editor.backend=%1 source=%2 qt_api=%3 adapter=%4")
             .arg(QString::fromStdString(startup.diagnostics.backend_name),
                  QString::fromUtf8(backend_source),
                  QString::fromStdString(startup.diagnostics.qt_graphics_api),
                  QString::fromStdString(startup.diagnostics.adapter_description.empty()
                                             ? startup.diagnostics.notes
                                             : startup.diagnostics.adapter_description));
  if (session_marker_written) {
    qCInfo(alcedo::diag::appLog, "editor.backend.session_marker.written");
    // The first editor frame in the window ends the part of the session that the marker guards.
    alcedo::editor_rhi::SetEditorFrameShownHandler([]() {
      QSettings settings;
      alcedo::editor_rhi::ClearVulkanSessionMarker(settings);
      qCInfo(alcedo::diag::appLog, "editor.backend.session_marker.removed reason=first_frame");
    });
  }

  // Platform window / taskbar fallback icon.
  // Windows: multi-res ICO (running-app taskbar + Alt-Tab) from Qt RCC.
  // Explorer / Start Menu / desktop shortcuts use the PE RT_ICON compiled
  // from alcedo_main.rc; keep that resource on the same ICO. Other
  // non-Apple platforms use the PNG master.
  // On macOS, do not replace the bundle icon at runtime: Dock and Finder load
  // the ICNS resource through CFBundleIconFile, preserving the system-rendered
  // icon appearance while the application is running.
#if !defined(Q_OS_MACOS)
  {
#if defined(Q_OS_WIN)
    QIcon app_icon(QStringLiteral(":/ICON/alcedo_icon.ico"));
    if (app_icon.isNull()) {
      app_icon = QIcon(QStringLiteral(":/ICON/alcedo_icon.png"));
    }
#else
    QIcon app_icon(QStringLiteral(":/ICON/alcedo_icon.png"));
#endif
    app.setWindowIcon(app_icon);
  }
#endif
  {
    QFont default_font = app.font();
    default_font.setStyleStrategy(QFont::PreferAntialias);
    app.setFont(default_font);
  }
  alcedo::ui::AppTheme::RegisterFonts();
  if (const auto arg = FindArgValue(argc, argv, "--font"); arg.has_value()) {
    alcedo::ui::AppTheme::TryRegisterUiFontOverride(QString::fromUtf8(arg->data(), arg->size()));
  } else if (const auto env = qEnvironmentVariable("ALCEDO_FONT_PATH"); !env.isEmpty()) {
    alcedo::ui::AppTheme::TryRegisterUiFontOverride(env);
  }
  alcedo::ui::AppTheme::SetEffectiveLanguageCode(language_manager.EffectiveLanguageCode());
  alcedo::ui::AppTheme::ApplyApplicationFont(app);
  QObject::connect(&language_manager, &alcedo::ui::LanguageManager::EffectiveLanguageCodeChanged,
                   &app, [&app, &language_manager]() {
                     alcedo::ui::AppTheme::SetEffectiveLanguageCode(
                         language_manager.EffectiveLanguageCode());
                     alcedo::ui::AppTheme::ApplyApplicationFont(app);
                   });
  // Basic (not Material): Material injects large paddings, ripples, and layered
  // chrome that break dense editor adjustment panels. Controls paint their own
  // backgrounds; Basic leaves those custom surfaces alone.
  QQuickStyle::setStyle("Basic");

  int  exit_code = 0;
  // The Qt Quick device of the window failed (#1301): the failure is reported one time.
  bool scene_graph_failed = false;
  {
    alcedo::ui::ApplicationModuleHost app_modules;
    app_modules.project()->SetRuntimeAcceleratorPreference(
        ToAcceleratorPreference(editor_backend));
    alcedo::ui::RegisterApplicationModuleTypes();
    alcedo::editor_rhi::RegisterEditorViewportQmlTypes();

    QQmlApplicationEngine engine;
    engine.addImportPath("qrc:/");
    QuickQanava::initialize(&engine);
    language_manager.AttachEngine(&engine);
    app_modules.AttachQmlEngine(&engine);
    engine.rootContext()->setContextProperty("appModules", &app_modules);
    engine.rootContext()->setContextProperty("appTheme", &alcedo::ui::AppTheme::Instance());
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
    alcedo::ui::WindowsFramelessWindow native_window_frame;
#endif
#ifdef Q_OS_MACOS
    alcedo::ui::MacosFramelessWindow native_window_frame;
#endif

    // Install platform frame behavior before the hidden production window is
    // shown, then bind the editor renderer to that final native window.
    if (!engine.rootObjects().isEmpty()) {
      if (auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst())) {
#ifdef Q_OS_WIN
        if (!native_window_frame.Install(window)) {
          qCWarning(alcedo::diag::appLog, "Could not install the native Windows frame integration");
        }
#endif
#ifdef Q_OS_MACOS
        if (!native_window_frame.Install(window)) {
          qCWarning(alcedo::diag::appLog,
                    "Could not install the native macOS traffic-light integration");
        }
#endif
        // Qt Quick cannot create its device on the backend of this process (for example on
        // the display device of the Vulkan context): the start failure message, then the end of
        // the process with a nonzero code (#1301, #1409). Without a connection Qt ends the
        // process.
        QObject::connect(
            window, &QQuickWindow::sceneGraphError, &app,
            [&app, &scene_graph_failed, &log_path, &remove_session_marker,
             editor_backend](QQuickWindow::SceneGraphError, const QString& message) {
              if (scene_graph_failed) {
                return;
              }
              scene_graph_failed = true;
              // A reported start failure, not a crash of the session (#1303).
              remove_session_marker("start_failed");
              ReportBackendStartFailure(
                  editor_backend,
                  alcedo::ErrorRecordForBackendStartFailure(
                      "Qt Quick cannot create its graphics device: " + message.toStdString()),
                  log_path);
              app.exit(1);
            },
            Qt::QueuedConnection);
        alcedo::editor_rhi::BindEditorGraphicsToWindow(window, startup);
        app_modules.AttachDisplayWindow(window);
        window->setProperty("nativeFrameReady", true);
        window->showMaximized();
      }
    }

    // The automation server of the GUI host. An agent changes the session state only while it
    // holds agent control. A start failure leaves the app without the server.
    std::optional<alcedo::automation::AutomationHostSession> automation_session;
    if (alcedo::automation::IsGuiAutomationServerEnabled()) {
      const QString session_dir = alcedo::automation::DefaultAutomationSessionDir();
      alcedo::automation::AutomationHostSessionOptions session_options;
      session_options.host_mode      = QStringLiteral("gui");
      session_options.session_name   = alcedo::automation::GuiAutomationSessionName(session_dir);
      session_options.session_dir    = session_dir;
      session_options.after_shutdown = [&app]() {
        // Quit after the event loop writes the response.
        QMetaObject::invokeMethod(&app, &QCoreApplication::quit, Qt::QueuedConnection);
      };
      automation_session.emplace(&app_modules, std::move(session_options));
      QString session_error;
      if (automation_session->Start(&session_error)) {
        qCInfo(alcedo::diag::appLog).noquote()
            << QStringLiteral("automation.session.ready name=%1 socket=%2")
                   .arg(automation_session->session_name(), automation_session->socket_name());
      } else {
        qCWarning(alcedo::diag::appLog).noquote()
            << "automation.session.start.failed" << session_error;
        automation_session.reset();
      }
    }

    // A test entry point of the backend error dialog (#1300): --test-error-record=<category>
    // reports a record of that category after the window shows, for example device_lost.
    if (const auto token = FindArgValue(argc, argv, kTestErrorRecordArgument);
        token.has_value()) {
      if (const auto category = alcedo::ErrorCategoryFromToken(*token)) {
        QTimer::singleShot(0, &app, [&app_modules, category = *category]() {
          app_modules.error_records()->Report(alcedo::MakeErrorRecord(
              category, std::string("Test error record (--test-error-record=") +
                            std::string(alcedo::ErrorCategoryToken(category)) + ")"));
        });
      } else {
        qCWarning(alcedo::diag::appLog, "Unknown --test-error-record category: %.*s",
                  static_cast<int>(token->size()), token->data());
      }
    }

    exit_code = app.exec();
    if (session_marker_written) {
      alcedo::editor_rhi::SetEditorFrameShownHandler(nullptr);
      QSettings settings;
      if (alcedo::editor_rhi::ClearVulkanSessionMarkerAtExit(
              settings, exit_code, alcedo::editor_rhi::EditorPhotoOpened())) {
        qCInfo(alcedo::diag::appLog, "editor.backend.session_marker.removed reason=clean_exit");
      }
    }
    if (automation_session.has_value()) {
      automation_session->Stop();
    }
    // The QML engine owns the editor viewport and its frame sink, and it is destroyed before
    // app_modules. Shut the modules down (and drain the in-flight editor frame) while it lives.
    app_modules.Shutdown();
    // The renders have ended; the next start reads the compiled Vulkan pipelines (#1289).
    alcedo::editor_rhi::StoreVulkanPipelineCache();
    qCInfo(alcedo::diag::appLog) << "app.exit code=" << exit_code;
  }
  // The modules are destroyed above, after the QML engine. The host destructor removes the
  // runtime workspace and writes a removal failure with qWarning, so logging stays up until then.
  alcedo::diag::PreviewPerformance::Shutdown();
  alcedo::diag::ShutdownApplicationLogging();
  return exit_code;
}
