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
#include <QProcess>
#include <QProcessEnvironment>
#include <QSettings>
#include <QTimer>
#include <QString>
#include <QtGlobal>

#include <QuickQanava>

#include <exiv2/error.hpp>
#include <algorithm>
#include <clocale>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ui/alcedo_main/album_backend/application_module_host.hpp"
#include "ui/alcedo_main/album_backend/backend_start_service.hpp"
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
#include "ui/editor_rhi/editor_backend_start_override.hpp"
#include "ui/editor_rhi/editor_startup.hpp"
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

/// The error record line of each failed backend of the start (#1301), with the category as the key.
void LogBackendStartFailures(
    const std::vector<alcedo::editor_rhi::EditorBackendStartFailure>& failures) {
  for (const auto& failure : failures) {
    const auto record = alcedo::ErrorRecordForBackendStartFailure(failure.error);
    qCWarning(alcedo::diag::gpuLog).noquote()
        << QStringLiteral("editor.backend.start_failed backend=%1 %2")
               .arg(QLatin1String(alcedo::editor_rhi::ToString(failure.backend)),
                    QString::fromStdString(alcedo::ErrorRecordLogLine(record)));
  }
}

/// The message of a start that cannot start any backend (#1301): a native message box with the
/// error of each backend and the log file. A GUI automation session writes the log only.
void ShowBackendStartFailure(
    const std::vector<alcedo::editor_rhi::EditorBackendStartFailure>& failures,
    const QString&                                                     log_path) {
  QString text = alcedo::ui::Tr("Alcedo cannot start a GPU backend.");
  for (const auto& failure : failures) {
    text += QStringLiteral("\n\n%1: %2").arg(
        QLatin1String(alcedo::editor_rhi::ToString(failure.backend)),
        QString::fromStdString(failure.error));
  }
  text += QStringLiteral("\n\n") + alcedo::ui::Tr("Log file: %1").arg(log_path);
  qCCritical(alcedo::diag::appLog).noquote() << "editor.backend.start_failed_all" << text;
  if (alcedo::automation::IsGuiAutomationServerEnabled()) {
    return;
  }
#ifdef Q_OS_WIN
  MessageBoxW(nullptr, reinterpret_cast<LPCWSTR>(text.utf16()), L"Alcedo",
              MB_OK | MB_ICONERROR | MB_TASKMODAL);
#else
  QMessageBox::critical(nullptr, QStringLiteral("Alcedo"), text);
#endif
}

/// Starts this program again with its arguments and @p failures in
/// kEditorBackendStartFailuresVariable, so the new process starts the next backend (#1301).
/// Returns the exit code of this process.
auto StartAgainOnTheNextBackend(
    const std::vector<alcedo::editor_rhi::EditorBackendStartFailure>& failures,
    const QString&                                                     log_path) -> int {
  QProcess process;
  process.setProgram(QCoreApplication::applicationFilePath());
  process.setArguments(QCoreApplication::arguments().mid(1));
  QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
  environment.insert(
      QString::fromLatin1(alcedo::editor_rhi::kEditorBackendStartFailuresVariable),
      QString::fromStdString(alcedo::editor_rhi::EncodeEditorBackendStartFailures(failures)));
  process.setProcessEnvironment(environment);
  int exit_code = 0;
  if (process.startDetached()) {
    qCInfo(alcedo::diag::appLog).noquote()
        << QStringLiteral("editor.backend.start_again program=%1 failed=%2")
               .arg(process.program())
               .arg(failures.size());
  } else {
    qCCritical(alcedo::diag::appLog).noquote()
        << QStringLiteral("editor.backend.start_again.failed program=%1").arg(process.program());
    ShowBackendStartFailure(failures, log_path);
    exit_code = 1;
  }
  alcedo::diag::PreviewPerformance::Shutdown();
  alcedo::diag::ShutdownApplicationLogging();
  return exit_code;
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

  // ChooseEditorBackendForStart (#1284, #1300):
  //   1) --editor-backend, used as given
  //   2) Windows with Vulkan: Vulkan; QSettings gpu/acceleratorBackend (Settings > Acceleration)
  //      names the fallback backend
  //   3) other platforms: the saved choice, then the platform default
  //   4) an active Vulkan start override ("Use <backend> and Restart") starts a Vulkan choice of
  //      2) or 3) on the fallback backend
  const auto backend_parse = alcedo::editor_rhi::ParseEditorBackendArgs(argc, argv);
  if (backend_parse.present && !backend_parse.error.empty()) {
    qCCritical(alcedo::diag::appLog, "Invalid --editor-backend: %s", backend_parse.error.c_str());
    return 1;
  }

  // An override that ended (new GPU driver, new application version) is removed here, also on a
  // start with --editor-backend.
  std::string start_override_log;
  bool        start_override_active = false;
  // The GPU driver identity and the application version of this start (the session marker too).
  std::string gpu_driver_identity;
  std::string app_version;
  {
    QSettings  settings;
    const auto resolution = alcedo::editor_rhi::ResolveVulkanStartOverrideForStart(settings);
    start_override_active = resolution.state == alcedo::editor_rhi::VulkanStartOverrideState::Active;
    start_override_log    = alcedo::editor_rhi::VulkanStartOverrideLogLine(resolution);
    gpu_driver_identity   = resolution.driver_identity;
    app_version           = resolution.app_version;
    if (!start_override_log.empty()) {
      qCInfo(alcedo::diag::appLog, "%s", start_override_log.c_str());
    }
  }

  const auto start_choice = alcedo::editor_rhi::ChooseEditorBackendForStart(
      backend_parse.backend,
      backend_parse.backend.has_value() ? std::nullopt : ReadConfiguredEditorBackend(),
      start_override_active);
  if (!start_choice.has_value()) {
    qCCritical(alcedo::diag::appLog, "No editor backend available for this platform/build");
    return 1;
  }
  alcedo::editor_rhi::EditorBackend editor_backend = start_choice->backend;
  const char*                       backend_source = "default";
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
    case alcedo::editor_rhi::EditorBackendSource::StartOverride:
      backend_source = "start-override";
      break;
  }

  // The backends of the start in order (#1284, #1301): Vulkan, its fallback, then the other
  // fallback backend of the build. A process that an earlier process of this start started again
  // reads the failures of that process and skips their backends.
  std::vector<alcedo::editor_rhi::EditorBackendStartFailure> start_failures =
      alcedo::editor_rhi::DecodeEditorBackendStartFailures(
          qgetenv(alcedo::editor_rhi::kEditorBackendStartFailuresVariable).toStdString());
  qunsetenv(alcedo::editor_rhi::kEditorBackendStartFailuresVariable);
  std::vector<alcedo::editor_rhi::EditorBackend> start_candidates =
      alcedo::editor_rhi::WithoutFailedEditorBackends(
          alcedo::editor_rhi::EditorBackendStartCandidates(*start_choice), start_failures);
  const auto vulkan_is_candidate = [&start_candidates]() {
    return std::find(start_candidates.begin(), start_candidates.end(),
                     alcedo::editor_rhi::EditorBackend::Vulkan) != start_candidates.end();
  };

  // The Vulkan session marker (#1303): the marker of a Vulkan session that ended without a clean
  // exit before its first editor frame writes the start override, and this start leaves Vulkan out;
  // the window reports the record. A Vulkan start writes its own marker before it creates the
  // Vulkan context, so a crash or a hang of the driver from here on is seen by the next start.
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
    if (marker.action == alcedo::editor_rhi::VulkanSessionMarkerAction::UseFallback) {
      previous_session_crash = marker.written_override->detail;
      std::erase(start_candidates, alcedo::editor_rhi::EditorBackend::Vulkan);
    }
  }
  // The Vulkan start check in a child process (#1302): a Vulkan start with a fallback backend runs
  // it unless a pass is saved for this GPU driver and application version. A failure writes the
  // start override and removes Vulkan from the candidates; the window reports the record.
  // A start that the session marker moved off Vulkan runs no check.
  std::string                start_check_log;
  std::optional<std::string> start_check_failure;
  if (alcedo::editor_rhi::VulkanStartCheckApplies(*start_choice) && vulkan_is_candidate()) {
    QSettings  settings;
    const auto check = alcedo::editor_rhi::RunVulkanStartCheckForStart(settings);
    start_check_log  = alcedo::editor_rhi::VulkanStartCheckLogLine(
        check, alcedo::editor_rhi::CurrentGpuDriverIdentity());
    // The log file starts after QApplication; this line reaches stderr.
    qCInfo(alcedo::diag::appLog, "%s", start_check_log.c_str());
    if (check.state == alcedo::editor_rhi::VulkanStartCheckResult::State::Failed) {
      start_check_failure = check.detail;
      std::erase(start_candidates, alcedo::editor_rhi::EditorBackend::Vulkan);
    }
  }
  // The marker is written after the start check: the check runs in a child process.
  bool session_marker_written = false;
  if (!start_candidates.empty() &&
      start_candidates.front() == alcedo::editor_rhi::EditorBackend::Vulkan) {
    QSettings settings;
    alcedo::editor_rhi::WriteVulkanSessionMarker(
        settings,
        alcedo::editor_rhi::VulkanSessionMarkerForThisProcess(gpu_driver_identity, app_version));
    session_marker_written = true;
  }
  // A start that leaves Vulkan before the window, or fails with a reported error, did not crash.
  const auto remove_session_marker = [&session_marker_written](const char* reason) {
    if (!session_marker_written) {
      return;
    }
    QSettings settings;
    alcedo::editor_rhi::ClearVulkanSessionMarker(settings);
    session_marker_written = false;
    qCInfo(alcedo::diag::appLog, "editor.backend.session_marker.removed reason=%s", reason);
  };

  // Before QApplication: the first backend whose probe passes. The Vulkan context is created
  // here, because the OpenCL pairing needs Qt::AA_ShareOpenGLContexts before the application
  // exists.
  {
    auto probe = alcedo::editor_rhi::StartFirstEditorBackend(
        start_candidates, alcedo::editor_rhi::ProbeEditorBackendBeforeApplication);
    for (auto& failure : probe.failures) {
      // The log file starts after QApplication; this line reaches stderr.
      qCWarning(alcedo::diag::appLog, "editor.backend.start_failed backend=%s error=%s",
                alcedo::editor_rhi::ToString(failure.backend), failure.error.c_str());
      start_failures.push_back(std::move(failure));
    }
    start_candidates =
        alcedo::editor_rhi::WithoutFailedEditorBackends(std::move(start_candidates), start_failures);
    if (!vulkan_is_candidate()) {
      remove_session_marker("vulkan_fallback");
    }
    if (probe.backend.has_value()) {
      editor_backend = *probe.backend;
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
  // Before the backend start: the message of a start that cannot start a backend is translated.
  alcedo::ui::LanguageManager language_manager(&app);

  // After QApplication, before any QQuickWindow / QML load: select graphics API
  // and initialize CUDA adapter or OpenCL/GL sharing. A backend that fails here gives the next
  // candidate its start (#1301).
  alcedo::editor_rhi::EditorStartupResult      startup;
  std::optional<alcedo::editor_rhi::EditorBackend> started_backend;
  for (const auto candidate : start_candidates) {
    if (candidate == alcedo::editor_rhi::EditorBackend::OpenCl &&
        !QCoreApplication::testAttribute(Qt::AA_ShareOpenGLContexts)) {
      // OpenCL needs Qt::AA_ShareOpenGLContexts before QApplication: the start runs again in a
      // new process, which skips the failed backends.
      remove_session_marker("vulkan_fallback");
      return StartAgainOnTheNextBackend(start_failures, log_path);
    }
    startup = alcedo::editor_rhi::ApplyEditorBackendBeforeWindow(candidate);
    if (startup.ok) {
      started_backend = candidate;
      break;
    }
    start_failures.push_back({candidate, startup.error});
  }
  LogBackendStartFailures(start_failures);
  if (!started_backend.has_value()) {
    remove_session_marker("start_failed");
    ShowBackendStartFailure(start_failures, log_path);
    alcedo::diag::PreviewPerformance::Shutdown();
    alcedo::diag::ShutdownApplicationLogging();
    return 1;
  }
  editor_backend = *started_backend;
  if (editor_backend != alcedo::editor_rhi::EditorBackend::Vulkan) {
    remove_session_marker("vulkan_fallback");
  }
  if (previous_session_crash.has_value()) {
    backend_source = "previous-session-crashed";
  } else if (start_check_failure.has_value()) {
    backend_source = "start-check";
  } else if (editor_backend != start_choice->backend) {
    backend_source = start_choice->backend == alcedo::editor_rhi::EditorBackend::Vulkan
                         ? "vulkan-fallback"
                         : "start-fallback";
  }
  // The Settings page shows the Vulkan error of a start on the fallback backend one time.
  for (const auto& failure : start_failures) {
    if (failure.backend == alcedo::editor_rhi::EditorBackend::Vulkan) {
      alcedo::editor_rhi::RecordVulkanFallback(failure.error);
    }
  }
  // The candidates after the backend of this process: a failure of the Qt Quick device of the
  // window starts the next one (#1301).
  const std::vector<alcedo::editor_rhi::EditorBackend> later_candidates(
      std::find(start_candidates.begin(), start_candidates.end(), editor_backend) + 1,
      start_candidates.end());
  qCInfo(alcedo::diag::appLog).noquote()
      << QStringLiteral("editor.backend=%1 source=%2 vulkan_fallback=%3 qt_api=%4 adapter=%5")
             .arg(QString::fromStdString(startup.diagnostics.backend_name),
                  QString::fromUtf8(backend_source),
                  QString::fromUtf8(
                      start_choice->vulkan_fallback
                          ? alcedo::editor_rhi::ToString(*start_choice->vulkan_fallback)
                          : "none"),
                  QString::fromStdString(startup.diagnostics.qt_graphics_api),
                  QString::fromStdString(startup.diagnostics.adapter_description.empty()
                                             ? startup.diagnostics.notes
                                             : startup.diagnostics.adapter_description));
  if (const std::string reason = alcedo::editor_rhi::VulkanFallbackReason(); !reason.empty()) {
    qCWarning(alcedo::diag::appLog, "editor.backend.vulkan_fallback backend=%s error=%s",
              alcedo::editor_rhi::ToString(editor_backend), reason.c_str());
  }
  if (!start_override_log.empty()) {
    // The line before QApplication reached stderr only.
    qCInfo(alcedo::diag::appLog, "%s", start_override_log.c_str());
  }
  if (!start_check_log.empty()) {
    qCInfo(alcedo::diag::appLog, "%s", start_check_log.c_str());
  }
  if (!session_marker_log.empty()) {
    qCInfo(alcedo::diag::appLog, "%s", session_marker_log.c_str());
  }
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

  int         exit_code = 0;
  // "Use <backend> and Restart" (#1300): the arguments of the next process, set at the exit.
  std::optional<QStringList> restart_arguments;
  // The Qt Quick device of the window failed (#1301): the start failures for the process of the
  // next backend, set by the scene graph error.
  std::optional<std::vector<alcedo::editor_rhi::EditorBackendStartFailure>> next_backend_failures;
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
        // the display device of the Vulkan context): the next backend of the start, or the
        // start failure message (#1301). Without a connection Qt ends the process.
        QObject::connect(
            window, &QQuickWindow::sceneGraphError, &app,
            [&app, &start_failures, &next_backend_failures, &later_candidates, &log_path,
             &remove_session_marker,
             editor_backend](QQuickWindow::SceneGraphError, const QString& message) {
              if (next_backend_failures.has_value()) {
                return;
              }
              auto failures = start_failures;
              failures.push_back(
                  {editor_backend, "Qt Quick cannot create its graphics device: " +
                                       message.toStdString()});
              LogBackendStartFailures({failures.back()});
              // A reported start failure, not a crash of the session (#1303).
              remove_session_marker("start_failed");
              if (later_candidates.empty()) {
                ShowBackendStartFailure(failures, log_path);
                app.exit(1);
                return;
              }
              next_backend_failures = std::move(failures);
              app.exit(0);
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

    // The failed Vulkan start check of this start (#1302): the backend error dialog, with the
    // output of the child as the detail.
    if (start_check_failure.has_value()) {
      QTimer::singleShot(0, &app, [&app_modules, detail = *start_check_failure]() {
        app_modules.error_records()->Report(
            alcedo::MakeErrorRecord(alcedo::ErrorCategory::StartCheckFailed, detail));
      });
    }

    // The Vulkan session marker of a crashed session (#1303): the backend error dialog, with the
    // start time and the driver of that session as the detail.
    if (previous_session_crash.has_value()) {
      QTimer::singleShot(0, &app, [&app_modules, detail = *previous_session_crash]() {
        app_modules.error_records()->Report(
            alcedo::MakeErrorRecord(alcedo::ErrorCategory::PreviousSessionCrashed, detail));
      });
    }

    // A test entry point of the backend error dialog (#1300): --test-error-record=<category>
    // reports a record of that category after the window shows, for example device_lost. The
    // restart of "Use <backend> and Restart" leaves the switch out.
    if (const auto token = FindArgValue(argc, argv, alcedo::ui::kTestErrorRecordArgument);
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
    if (app_modules.backend_start()->restart_requested()) {
      restart_arguments =
          alcedo::ui::BackendStartService::RestartArguments(QCoreApplication::arguments());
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
  // The project is closed and the modules are destroyed: the next process starts on the next
  // backend of the start (#1301).
  if (next_backend_failures.has_value()) {
    (void)StartAgainOnTheNextBackend(*next_backend_failures, log_path);
    return 0;
  }
  // The project is closed and the modules are destroyed: the next process starts on the backend of
  // the start override (#1300).
  if (restart_arguments.has_value()) {
    const QString program = QCoreApplication::applicationFilePath();
    if (QProcess::startDetached(program, *restart_arguments)) {
      qCInfo(alcedo::diag::appLog).noquote()
          << QStringLiteral("app.restart program=%1 arguments=%2")
                 .arg(program, restart_arguments->join(QLatin1Char(' ')));
    } else {
      qCCritical(alcedo::diag::appLog).noquote()
          << QStringLiteral("app.restart.failed program=%1").arg(program);
    }
  }
  // The modules are destroyed above, after the QML engine. The host destructor removes the
  // runtime workspace and writes a removal failure with qWarning, so logging stays up until then.
  alcedo::diag::PreviewPerformance::Shutdown();
  alcedo::diag::ShutdownApplicationLogging();
  return exit_code;
}
