//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// Headless session tests. The first two tests drive the real alcedo-cli and alcedo_main
// --headless processes. The last test runs ApplicationModuleHost with the headless sink in this
// process and opens a CI RAW file through the editor session.

#include <OpenImageIO/imageio.h>
#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "app/editor_session_types.hpp"
#include "automation/automation_session_file.hpp"
#include "ui/album_backend_test_fixture.hpp"
#include "ui/alcedo_main/album_backend/mount_scan_coordinator.hpp"
#include "ui/alcedo_main/automation/headless_frame_sink.hpp"
#include "ui/alcedo_main/automation/headless_host.hpp"
#include "ui/editor_rhi/editor_backend.hpp"
#include "ui/editor_rhi/vulkan_start_check.hpp"

#ifndef ALCEDO_MAIN_PATH
#error "ALCEDO_MAIN_PATH must name the alcedo_main program"
#endif
#ifndef ALCEDO_CLI_PATH
#error "ALCEDO_CLI_PATH must name the alcedo-cli program"
#endif

namespace alcedo::automation {
namespace {

using ui::ApplicationModuleHost;

/// Isolated temporary directory and process setup of the module host tests.
class AutomationHeadlessSessionTest : public ui::test::ApplicationModuleHostTestFixture {};

struct CliRun {
  int         exit_code = -1;
  QJsonObject json;
  QString     stderr_text;
};

/// Runs alcedo-cli to completion. The session runs in another process, so a blocking wait is
/// correct here.
auto RunCli(const QStringList& arguments) -> CliRun {
  QProcess            process;
  QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
  environment.remove(QStringLiteral("ALCEDO_SESSION"));
  process.setProcessEnvironment(environment);
  process.start(QStringLiteral(ALCEDO_CLI_PATH), arguments);
  CliRun run;
  if (!process.waitForStarted(30000) || !process.waitForFinished(600000)) {
    ADD_FAILURE() << "alcedo-cli did not finish: " << process.errorString().toStdString();
    process.kill();
    process.waitForFinished(10000);
    return run;
  }
  run.exit_code   = process.exitCode();
  run.json        = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
  run.stderr_text = QString::fromUtf8(process.readAllStandardError());
  return run;
}

auto ReadText(const QString& path) -> QString {
  QFile file(path);
  return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

TEST_F(AutomationHeadlessSessionTest, StartPingStopRemovesSessionFile) {
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const QString     session_dir = dir.filePath(QStringLiteral("sessions"));
  const QString     log_path    = dir.filePath(QStringLiteral("host.log"));
  const QStringList session_options{"--session-dir", session_dir, "--session", "ci", "--json"};
  const QStringList host_options{"--settings-dir", dir.filePath(QStringLiteral("settings")),
                                 "--log-file",     log_path,
                                 "--host-binary",  QStringLiteral(ALCEDO_MAIN_PATH)};

  const CliRun      start = RunCli(
      session_options +
      QStringList{"session", "start", "--headless", "--create", dir.path() + ",au3_project"} +
      host_options);
  ASSERT_EQ(start.exit_code, 0) << start.stderr_text.toStdString();
  const QString project_path = start.json.value("project_path").toString();
  const qint64  pid          = static_cast<qint64>(start.json.value("pid").toDouble());
  EXPECT_TRUE(project_path.endsWith(QStringLiteral(".alcd"))) << project_path.toStdString();
  const QString session_file = AutomationSessionFilePath(session_dir, QStringLiteral("ci"));
  EXPECT_TRUE(QFile::exists(session_file));

  const CliRun ping = RunCli(session_options + QStringList{"call", "session.ping"});
  EXPECT_EQ(ping.exit_code, 0) << ping.stderr_text.toStdString();
  EXPECT_EQ(ping.json.value("pong"), QJsonValue(true));

  const CliRun state = RunCli(session_options + QStringList{"call", "state.get"});
  ASSERT_EQ(state.exit_code, 0) << state.stderr_text.toStdString();
  const QJsonObject project = state.json.value("project").toObject();
  EXPECT_EQ(project.value("loaded"), QJsonValue(true));
  EXPECT_EQ(project.value("entered"), QJsonValue(true));
  EXPECT_EQ(project.value("path").toString(), project_path);
  EXPECT_EQ(state.json.value("host_mode"), QJsonValue("headless"));
  EXPECT_EQ(state.json.value("control").toObject().value("held"), QJsonValue(true));

  const CliRun stop = RunCli(session_options + QStringList{"session", "stop"});
  ASSERT_EQ(stop.exit_code, 0) << stop.stderr_text.toStdString();
  EXPECT_FALSE(QFile::exists(session_file));
  EXPECT_FALSE(IsAutomationProcessRunning(pid));
  EXPECT_TRUE(
      ReadText(log_path).contains(QRegularExpression(QStringLiteral("app\\.exit code=\\s*0"))))
      << "the host log does not record exit code 0";

  // Shutdown persisted the project: a second session opens the same package.
  ASSERT_TRUE(QFile::exists(project_path));
  const CliRun restart = RunCli(
      session_options + QStringList{"session", "start", "--headless", "--project", project_path} +
      host_options);
  ASSERT_EQ(restart.exit_code, 0) << restart.stderr_text.toStdString();
  const CliRun reopened = RunCli(session_options + QStringList{"call", "state.get"});
  EXPECT_EQ(reopened.json.value("project").toObject().value("path").toString(), project_path);
  EXPECT_EQ(reopened.json.value("project").toObject().value("loaded"), QJsonValue(true));
  EXPECT_EQ(RunCli(session_options + QStringList{"session", "stop"}).exit_code, 0);
  EXPECT_FALSE(QFile::exists(session_file));
}

// #1301: Vulkan cannot start (ALCEDO_VULKAN_DEVICE=no-such-device), the saved fallback is CUDA,
// and CUDA cannot start (CUDA_VISIBLE_DEVICES=-1): the host tries the other fallback backend and
// comes up on OpenCL. The start check of #1302 runs first and takes Vulkan out of the start.
TEST_F(AutomationHeadlessSessionTest, SavedCudaThatCannotStartComesUpOnOpenClAfterVulkan) {
#if defined(_WIN32) && defined(HAVE_VULKAN) && defined(HAVE_OPENCL) && defined(HAVE_CUDA)
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const QString settings_dir = dir.filePath(QStringLiteral("settings"));
  ASSERT_TRUE(QDir().mkpath(settings_dir + QStringLiteral("/Alcedo")));
  {
    QFile settings(settings_dir + QStringLiteral("/Alcedo/Alcedo.ini"));
    ASSERT_TRUE(settings.open(QIODevice::WriteOnly));
    settings.write("[gpu]\nacceleratorBackend=cuda\n");
  }
  const QString     log_path = dir.filePath(QStringLiteral("host.log"));
  const QStringList session_options{"--session-dir", dir.filePath(QStringLiteral("sessions")),
                                    "--session", "ci-chain", "--json"};
  // alcedo-cli and the host inherit the environment of this process.
  qputenv("ALCEDO_VULKAN_DEVICE", "no-such-device");
  qputenv("CUDA_VISIBLE_DEVICES", "-1");
  const CliRun start = RunCli(
      session_options +
      QStringList{"session", "start", "--headless", "--create", dir.path() + ",chain_project",
                  "--settings-dir", settings_dir, "--log-file", log_path, "--host-binary",
                  QStringLiteral(ALCEDO_MAIN_PATH)});
  qunsetenv("ALCEDO_VULKAN_DEVICE");
  qunsetenv("CUDA_VISIBLE_DEVICES");
  ASSERT_EQ(start.exit_code, 0) << start.stderr_text.toStdString();
  EXPECT_EQ(RunCli(session_options + QStringList{"session", "stop"}).exit_code, 0);

  const QString log = ReadText(log_path);
  EXPECT_TRUE(log.contains(QStringLiteral("editor.backend=opencl"))) << log.toStdString();
  EXPECT_TRUE(log.contains(QStringLiteral("error_record category=start_check_failed")))
      << log.toStdString();
  EXPECT_TRUE(log.contains(QRegularExpression(QStringLiteral(
      "editor\\.backend\\.start_failed backend=cuda error_record category=device_create_failed"))))
      << log.toStdString();
#else
  GTEST_SKIP() << "Needs a Windows build with Vulkan, OpenCL, and CUDA.";
#endif
}

/// Starts a headless session without --editor-backend in the settings folder of @p dir, stops it,
/// and returns its log (the headless log is written at the exit). @p fault: the test switch of the
/// Vulkan start check child, or null.
auto StartAndStopReadLog(const QTemporaryDir& dir, const QString& log_name, const char* fault)
    -> QString {
  const QString     session_dir = dir.filePath(QStringLiteral("sessions"));
  const QString     log_path    = dir.filePath(log_name);
  const QStringList session_options{"--session-dir", session_dir, "--session", "ci", "--json"};
  const QStringList host_options{"--settings-dir", dir.filePath(QStringLiteral("settings")),
                                 "--log-file",     log_path,
                                 "--host-binary",  QStringLiteral(ALCEDO_MAIN_PATH)};
  if (fault != nullptr) {
    qputenv(editor_rhi::kVulkanStartCheckTestFaultVariable, fault);
  }
  const CliRun start = RunCli(
      session_options +
      QStringList{"session", "start", "--headless", "--create", dir.path() + ",check_project"} +
      host_options);
  qunsetenv(editor_rhi::kVulkanStartCheckTestFaultVariable);
  EXPECT_EQ(start.exit_code, 0) << start.stderr_text.toStdString();
  EXPECT_EQ(RunCli(session_options + QStringList{"session", "stop"}).exit_code, 0);
  return ReadText(log_path);
}

auto BackendLine(editor_rhi::EditorBackend backend) -> QString {
  return QStringLiteral("editor.backend=") + QLatin1String(editor_rhi::ToString(backend));
}

// #1302: a Vulkan start check child that crashes or returns a wrong image gives the fallback
// backend and the start_check_failed record; the next start uses the fallback through the start
// override and starts no child.
TEST_F(AutomationHeadlessSessionTest, FailedVulkanStartCheckStartsOnTheFallbackBackend) {
  const auto fallback = editor_rhi::VulkanFallbackBackend(std::nullopt);
  if (!editor_rhi::VulkanStartsEverySession() || !fallback.has_value()) {
    GTEST_SKIP() << "this build starts no session on Vulkan with a fallback backend";
  }
  for (const char* fault : {"crash", "wrong_image"}) {
    SCOPED_TRACE(fault);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString first = StartAndStopReadLog(dir, QStringLiteral("first.log"), fault);
    EXPECT_TRUE(first.contains(QStringLiteral("vulkan.start_check result=failed")))
        << first.toStdString();
    EXPECT_TRUE(first.contains(QStringLiteral("error_record category=start_check_failed")))
        << first.toStdString();
    EXPECT_TRUE(first.contains(BackendLine(*fallback))) << first.toStdString();

    const QString second = StartAndStopReadLog(dir, QStringLiteral("second.log"), nullptr);
    EXPECT_TRUE(second.contains(
        QStringLiteral("editor.backend.start_override state=active category=start_check_failed")))
        << second.toStdString();
    EXPECT_FALSE(second.contains(QStringLiteral("vulkan.start_check"))) << second.toStdString();
    EXPECT_TRUE(second.contains(BackendLine(*fallback))) << second.toStdString();
  }
}

// #1302: a passed check is saved; the second start with the same GPU driver and application
// version starts no child and uses Vulkan.
TEST_F(AutomationHeadlessSessionTest, PassedVulkanStartCheckIsSavedForTheNextStart) {
  if (!editor_rhi::VulkanStartsEverySession() ||
      !editor_rhi::VulkanFallbackBackend(std::nullopt).has_value()) {
    GTEST_SKIP() << "this build starts no session on Vulkan with a fallback backend";
  }
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const QString first = StartAndStopReadLog(dir, QStringLiteral("first.log"), nullptr);
  EXPECT_TRUE(first.contains(QStringLiteral("vulkan.start_check result=passed")))
      << first.toStdString();
  EXPECT_TRUE(first.contains(BackendLine(editor_rhi::EditorBackend::Vulkan)))
      << first.toStdString();

  const QString second = StartAndStopReadLog(dir, QStringLiteral("second.log"), nullptr);
  EXPECT_TRUE(second.contains(QStringLiteral("vulkan.start_check result=saved")))
      << second.toStdString();
  EXPECT_TRUE(second.contains(QStringLiteral(" ms=0"))) << second.toStdString();
  EXPECT_TRUE(second.contains(BackendLine(editor_rhi::EditorBackend::Vulkan)))
      << second.toStdString();
}

/// Encode a 24x16 JPEG whose pixels depend on @p seed at @p path.
void WriteJpeg(const QString& path, int seed) {
  ASSERT_TRUE(QDir().mkpath(QFileInfo(path).absolutePath()));
  constexpr int             kWidth = 24, kHeight = 16, kChannels = 3;
  std::vector<std::uint8_t> pixels(kWidth * kHeight * kChannels);
  for (std::size_t index = 0; index < pixels.size(); ++index) {
    pixels[index] = static_cast<std::uint8_t>(index * 7 + seed * 31);
  }
  const std::string file   = path.toStdString();
  auto              output = OIIO::ImageOutput::create(file);
  ASSERT_TRUE(output);
  const OIIO::ImageSpec spec(kWidth, kHeight, kChannels, OIIO::TypeDesc::UINT8);
  ASSERT_TRUE(output->open(file, spec));
  ASSERT_TRUE(output->write_image(OIIO::TypeDesc::UINT8, pixels.data()));
  ASSERT_TRUE(output->close());
}

auto CompactJson(const QJsonObject& object) -> QString {
  return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

// #1191: with `--mount-watcher off` a file added to a mounted directory changes nothing until
// library.sync, so the file management fuzz knows the counts of each sync. The wait passes the
// watcher delay, after which the watcher would start a scan.
TEST_F(AutomationHeadlessSessionTest, MountWatcherOffLeavesAnAddedFileUntilLibrarySync) {
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const QStringList session_options{"--session-dir", dir.filePath(QStringLiteral("sessions")),
                                    "--session", "watcher_off", "--json"};
  const QStringList start_options{"session", "start", "--headless", "--create",
                                  dir.path() + ",watcher_off", "--mount-watcher", "off",
                                  "--settings-dir", dir.filePath(QStringLiteral("settings")),
                                  "--log-file", dir.filePath(QStringLiteral("host.log")),
                                  "--host-binary", QStringLiteral(ALCEDO_MAIN_PATH)};
  const CliRun      start = RunCli(session_options + start_options);
  ASSERT_EQ(start.exit_code, 0) << start.stderr_text.toStdString();

  const QString trip = dir.filePath(QStringLiteral("disk/Trip"));
  WriteJpeg(trip + QStringLiteral("/a.jpg"), 1);
  ASSERT_FALSE(HasFatalFailure());
  const CliRun mounted = RunCli(session_options + QStringList{"call", "library.mount",
                                                              CompactJson({{"path", trip}})});
  ASSERT_EQ(mounted.exit_code, 0) << mounted.stderr_text.toStdString();
  EXPECT_EQ(mounted.json.value("scan").toObject().value("new").toInt(), 1);

  const auto present_count = [&session_options] {
    const CliRun mounts = RunCli(session_options + QStringList{"call", "library.mounts"});
    EXPECT_EQ(mounts.exit_code, 0) << mounts.stderr_text.toStdString();
    return mounts.json.value("mounts").toArray().at(0).toObject().value("present_count").toInt();
  };
  const auto library_total = [&session_options] {
    const CliRun list = RunCli(session_options + QStringList{"call", "library.list"});
    EXPECT_EQ(list.exit_code, 0) << list.stderr_text.toStdString();
    return list.json.value("total").toInt();
  };
  ASSERT_EQ(present_count(), 1);

  WriteJpeg(trip + QStringLiteral("/b.jpg"), 2);
  ASSERT_FALSE(HasFatalFailure());
  // The session runs in another process, so a blocking wait is correct here.
  std::this_thread::sleep_for(ui::kMountScanWatcherDelay + std::chrono::seconds(3));
  EXPECT_EQ(present_count(), 1) << "a change notification started a scan";
  EXPECT_EQ(library_total(), 1);

  const CliRun synced = RunCli(session_options + QStringList{"call", "library.sync"});
  ASSERT_EQ(synced.exit_code, 0) << synced.stderr_text.toStdString();
  const QJsonArray scans = synced.json.value("scans").toArray();
  ASSERT_EQ(scans.size(), 1);
  EXPECT_EQ(scans.at(0).toObject().value("new").toInt(), 1);
  EXPECT_EQ(present_count(), 2);
  EXPECT_EQ(library_total(), 2);

  EXPECT_EQ(RunCli(session_options + QStringList{"session", "stop"}).exit_code, 0);
}

auto CollectCiRawFiles() -> std::vector<std::filesystem::path> {
  const std::filesystem::path        root{std::string(TEST_IMG_PATH) + "/ci_rawfiles"};
  std::vector<std::filesystem::path> paths;
  if (std::filesystem::exists(root)) {
    for (const auto& entry : std::filesystem::directory_iterator(root)) {
      if (entry.is_regular_file() && is_supported_file(entry.path())) {
        paths.push_back(entry.path());
      }
    }
  }
  std::sort(paths.begin(), paths.end());
  return paths;
}

template <class Predicate>
auto WaitUntil(Predicate&& predicate, std::chrono::milliseconds timeout) -> bool {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!predicate() && std::chrono::steady_clock::now() < deadline) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return predicate();
}

/// One editor backend per test process. ctest runs each case alone, so the process-wide active
/// backend never changes inside a process.
class AutomationHeadlessSessionBackendTest
    : public ui::test::ApplicationModuleHostTestFixture,
      public ::testing::WithParamInterface<editor_rhi::EditorBackend> {};

TEST_P(AutomationHeadlessSessionBackendTest, EditorOpenReachesInteractiveWithHeadlessSink) {
  const editor_rhi::EditorBackend backend = GetParam();
  if (!editor_rhi::IsBackendSupportedOnThisPlatform(backend) ||
      !editor_rhi::IsBackendAvailableInThisBuild(backend)) {
    GTEST_SKIP() << "platform unavailable: " << editor_rhi::ToString(backend)
                 << " is not supported on this platform or not built";
  }
  const auto raw_files = CollectCiRawFiles();
  ASSERT_FALSE(raw_files.empty()) << "the CI RAW files are missing under " << TEST_IMG_PATH;
  const QString backend_error = StartHeadlessEditorBackend(backend);
  ASSERT_TRUE(backend_error.isEmpty()) << backend_error.toStdString();
  ASSERT_EQ(editor_rhi::ActiveEditorBackend(), backend);

  HeadlessFrameSink     sink;
  ApplicationModuleHost host;
  host.project()->SetRuntimeAcceleratorPreference(HeadlessAcceleratorPreference(backend));
  ASSERT_TRUE(host.editor_session()->BindHeadlessPresentationSink(&sink, 1280, 720));
  ASSERT_TRUE(CreateTestProject(host));

  host.import_export()->StartImport(ui::test::PathsToQStringList({raw_files.front()}));
  ASSERT_TRUE(
      WaitUntil([&] { return !host.import_export()->ImportRunning(); }, std::chrono::minutes(2)));
  ASSERT_EQ(host.import_export()->ImportFailed(), 0);
  ASSERT_TRUE(
      WaitUntil([&] { return !host.library()->Thumbnails().isEmpty(); }, std::chrono::seconds(30)));
  const QVariantMap item     = host.library()->Thumbnails().front().toMap();
  const uint        element  = item.value("elementId").toUInt();
  const uint        image_id = item.value("imageId").toUInt();
  ASSERT_NE(element, 0U);
  ASSERT_NE(image_id, 0U);

  host.workspace_router()->OpenEditor(element, image_id);
  const bool interactive = WaitUntil(
      [&] {
        return host.editor_session_service()->state() == EditorSessionState::Interactive &&
               host.editor_session()->can_edit();
      },
      std::chrono::minutes(2));

  EXPECT_TRUE(interactive) << "state "
                           << EditorSessionStateName(host.editor_session_service()->state());
  EXPECT_GT(sink.ready_frame_count(), 0U);
  EXPECT_GT(sink.GetWidth(), 0);
  EXPECT_GT(sink.GetHeight(), 0);
  host.Shutdown();
}

INSTANTIATE_TEST_SUITE_P(EditorBackends, AutomationHeadlessSessionBackendTest,
                         ::testing::Values(editor_rhi::EditorBackend::Cuda,
                                           editor_rhi::EditorBackend::OpenCl,
                                           editor_rhi::EditorBackend::Metal,
                                           editor_rhi::EditorBackend::Vulkan),
                         [](const ::testing::TestParamInfo<editor_rhi::EditorBackend>& info) {
                           return std::string(editor_rhi::ToString(info.param));
                         });

}  // namespace
}  // namespace alcedo::automation
