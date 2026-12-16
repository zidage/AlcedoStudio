//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

/// @file album_backend_project_test.cpp
/// @brief Project lifecycle tests for ApplicationModuleHost.
///
/// Covers: create project, load project (valid/invalid), save project,
/// pack/unpack integrity, data_summary diagnostics, initial service state, and
/// the welcome surface preview (entry mode, overview, recent list, persist skip).

#include "ui/album_backend_test_fixture.hpp"
#include "ui/album_backend_populated_project_fixture.hpp"
#include "ui/welcome_project_test_support.hpp"

#include <QDate>
#include <QLockFile>
#include <QSettings>
#include <QSignalSpy>
#include <QStringList>
#include <QtLogging>
#include <QVariantList>
#include <QVariantMap>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <optional>
#include <string>

#include <duckdb.h>
#include <json.hpp>

#include "app/model_asset_catalog.hpp"
#include "app/pipeline_service.hpp"
#include "app/project_package_backend.hpp"
#include "app/project_service.hpp"
#include "sleeve/storage.hpp"
#include "ui/alcedo_main/album_backend/album_thumbnail_model.hpp"
#include "ui/alcedo_main/album_backend/model_download_controller.hpp"
#include "ui/alcedo_main/album_backend/workspace_router.hpp"
#include "ui/editor_rhi/editor_backend.hpp"
#include "../support/storage_test_access.hpp"

namespace alcedo::ui::test {
namespace {

using ProjectTests = ApplicationModuleHostTestFixture;

TEST(ModelAssetCatalogTests, NativeCoreMlProfileIsOnlyAvailableOnMacos) {
  const auto has_coreml = std::any_of(
      SemanticModelProfiles().begin(), SemanticModelProfiles().end(), [](const auto& profile) {
        return std::string{profile.profile_id} == "siglip2-base-256-coreml-macos" &&
               profile.inference_backend == ModelInferenceBackend::kNativeCoreMl;
      });

#ifdef __APPLE__
  EXPECT_TRUE(has_coreml);
  EXPECT_NE(FindSemanticProfile("siglip2-base-256-coreml-macos"), nullptr);
#else
  EXPECT_FALSE(has_coreml);
  EXPECT_EQ(FindSemanticProfile("siglip2-base-256-coreml-macos"), nullptr);
#endif

  EXPECT_NE(FindSemanticProfile("mobileclip2-s2-en"), nullptr);
  EXPECT_NE(FindSemanticProfile("jina-clip-v2-int8-multilingual"), nullptr);
  EXPECT_NE(FindSemanticProfile("siglip2-b32-256-multilingual"), nullptr);
}

auto FindPackedProjectPath(const std::filesystem::path& dir)
    -> std::optional<std::filesystem::path> {
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".alcd") {
      return entry.path();
    }
  }
  return std::nullopt;
}

void WriteU32Le(std::ostream& stream, uint32_t value) {
  std::array<unsigned char, 4> bytes{};
  bytes[0] = static_cast<unsigned char>(value & 0xFFU);
  bytes[1] = static_cast<unsigned char>((value >> 8U) & 0xFFU);
  bytes[2] = static_cast<unsigned char>((value >> 16U) & 0xFFU);
  bytes[3] = static_cast<unsigned char>((value >> 24U) & 0xFFU);
  stream.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
}

void CreateMetadataProject(const std::filesystem::path& dbPath,
                           const std::filesystem::path& metaPath) {
    ProjectService project(dbPath, metaPath, ProjectOpenMode::kCreateNew);
    project.GetSleeveService()->Sync();
    project.GetImagePoolService()->SyncWithStorage();
    project.SaveProject(metaPath);
}

bool WaitForProjectLoadToFinish(ApplicationModuleHost& backend, int timeoutMs = 15000) {
  if (!backend.project()->ProjectLoading()) {
    return true;
  }

  QSignalSpy spy(backend.project(), &ProjectModule::ProjectLoadStateChanged);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (backend.project()->ProjectLoading() && std::chrono::steady_clock::now() < deadline) {
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                              std::chrono::steady_clock::now())
            .count();
    if (remaining <= 0 || !spy.wait(static_cast<int>(std::min<qint64>(remaining, 500)))) {
      ProcessEvents(50);
    }
  }
  return !backend.project()->ProjectLoading();
}

// ── Initial state ──────────────────────────────────────────────────────────

TEST_F(ProjectTests, ServiceState_InitiallyNotReady) {
  ApplicationModuleHost backend;
  EXPECT_FALSE(backend.project()->ServiceReady());
  EXPECT_FALSE(backend.project()->ServiceMessage().isEmpty());
}

TEST_F(ProjectTests, RuntimeAcceleratorPreferenceUsesActiveEditorBackend) {
  if (!editor_rhi::IsVulkanEditorAvailableInThisBuild()) {
    GTEST_SKIP() << "This build has no Vulkan.";
  }
  ApplicationModuleHost backend;
  backend.project()->SetRuntimeAcceleratorPreference(AcceleratorBackendPreference::Vulkan);
  QSignalSpy project_spy(backend.project(), &ProjectModule::ProjectChanged);

  EXPECT_EQ(backend.project()->accelerator_preference(), AcceleratorBackendPreference::Vulkan);

  ASSERT_TRUE(
      backend.project()->CreateProjectInFolderNamed(PathToQString(temp_dir_), "vulkan_project"));
  WaitForSignal(project_spy, 15000);
  ASSERT_TRUE(WaitForProjectLoadToFinish(backend));

  const auto pipeline_service = backend.project()->handler().pipeline_service();
  ASSERT_NE(pipeline_service, nullptr);
  EXPECT_EQ(pipeline_service->GetAcceleratorBackendPreference(),
            AcceleratorBackendPreference::Vulkan);
}

// Settings > Acceleration shows the Vulkan device, its driver version, and the start check of this
// start (#1417). The start sets them; before that they are empty.
TEST_F(ProjectTests, AcceleratorSettingsShowTheVulkanStartInfo) {
  ApplicationModuleHost backend;
  ProjectModule&        project = *backend.project();
  EXPECT_TRUE(project.AcceleratorDevice().isEmpty());
  EXPECT_TRUE(project.AcceleratorDriverVersion().isEmpty());
  EXPECT_TRUE(project.AcceleratorStartCheck().isEmpty());

  QSignalSpy state_spy(&project, &ProjectModule::AcceleratorStateChanged);
  project.SetAcceleratorStartInfo(QStringLiteral("Test GPU"), QStringLiteral("1.2.3"),
                                  ProjectModule::StartCheckState::Passed);
  EXPECT_EQ(state_spy.count(), 1);
  EXPECT_EQ(project.AcceleratorDevice(), QStringLiteral("Test GPU"));
  EXPECT_EQ(project.AcceleratorDriverVersion(), QStringLiteral("1.2.3"));
  EXPECT_EQ(project.AcceleratorStartCheck(), QStringLiteral("Passed at this start"));

  project.SetAcceleratorStartInfo(QStringLiteral("Test GPU"), QStringLiteral("1.2.3"),
                                  ProjectModule::StartCheckState::PassSaved);
  EXPECT_EQ(project.AcceleratorStartCheck(),
            QStringLiteral("Passed for this driver and Alcedo version"));
  project.SetAcceleratorStartInfo(QStringLiteral("Test GPU"), QStringLiteral("1.2.3"),
                                  ProjectModule::StartCheckState::NotRun);
  EXPECT_EQ(project.AcceleratorStartCheck(), QStringLiteral("Not run at this start"));
}

// ── Create project — happy path ────────────────────────────────────────────

TEST_F(ProjectTests, CreateProject_ValidFolder_Succeeds) {
  ApplicationModuleHost backend;
  QSignalSpy projSpy(backend.project(), &ProjectModule::ProjectChanged);
  QSignalSpy stateSpy(backend.project(), &ProjectModule::ServiceStateChanged);

  const bool ok =
      backend.project()->CreateProjectInFolderNamed(PathToQString(temp_dir_), "test_proj");
  EXPECT_TRUE(ok);

  // Wait for async project initialisation.
  WaitForSignal(projSpy, 15000);
  ProcessEvents(500);

  EXPECT_TRUE(backend.project()->ServiceReady());
  EXPECT_FALSE(stateSpy.isEmpty());
}

// ── Create project — empty name ────────────────────────────────────────────

TEST_F(ProjectTests, CreateProject_EmptyName_Fails) {
  ApplicationModuleHost backend;
  const bool   ok =
      backend.project()->CreateProjectInFolderNamed(PathToQString(temp_dir_), "");
  // Either returns false or sets a service message.
  // The critical assertion: no crash.
  if (!ok) {
    SUCCEED();
  } else {
    // If it somehow succeeds with empty name, the service message should
    // still be reasonable.
    ProcessEvents(200);
  }
}

TEST_F(ProjectTests, SemanticActivationManifestRequiresListedFilesOnDisk) {
  // Production validation checks every catalog-listed asset under the profile
  // root, not just the subset written into alcedo_model_manifest.json. Populate a
  // complete stub tree, then delete one asset and confirm activation fails.
  const auto base_dir  = temp_dir_ / "model";
  const auto model_dir = base_dir / "mobileclip2-s2-en";
  const auto* catalog  = FindSemanticProfile("mobileclip2-s2-en");
  ASSERT_NE(catalog, nullptr);

  nlohmann::json assets = nlohmann::json::array();
  for (const auto& asset : catalog->assets) {
    const auto relative = std::filesystem::path(asset.local_path);
    const auto full     = model_dir / relative;
    std::filesystem::create_directories(full.parent_path());
    {
      // Match catalog size_bytes exactly (ValidateCatalogAssetPresence is strict).
      std::ofstream out(full, std::ios::binary);
      if (asset.size_bytes > 0) {
        out.seekp(static_cast<std::streamoff>(asset.size_bytes) - 1);
        out.put('\0');
      }
    }
    assets.push_back({
        {"role", std::string(ToString(asset.role))},
        {"repo_id", asset.repo_id},
        {"revision", asset.revision},
        {"remote_path", asset.remote_path},
        // Relative path so ManifestAssetRelativePath matches catalog local_path.
        {"local_path", asset.local_path},
        {"size_bytes", asset.size_bytes},
        {"sha256", asset.sha256 ? std::string(asset.sha256) : std::string{}},
    });
  }

  nlohmann::json manifest;
  manifest["profile_id"]                 = catalog->profile_id;
  manifest["model_id"]                   = catalog->model_id;
  manifest["revision"]                   = catalog->revision;
  manifest["engine_profile_id"]          = catalog->engine_profile_id;
  manifest["language"]                   = ToString(catalog->language);
  manifest["embedding_dimension"]        = catalog->embedding_dimension;
  manifest["native_embedding_dimension"] = catalog->native_embedding_dimension;
  manifest["image_size"]                 = catalog->image_size;
  manifest["embedding_transform"]        = catalog->embedding_transform;
  manifest["model_root"]                 = model_dir.string();
  manifest["assets"]                     = assets;

  {
    std::ofstream out(model_dir / "alcedo_model_manifest.json");
    out << manifest.dump(2);
  }

  QString error;
  auto    loaded = detail::LoadLocalResolvedModelManifestForActivation(
      QStringLiteral("mobileclip2-s2-en"), PathToQString(base_dir), &error);
  ASSERT_TRUE(loaded.has_value()) << error.toStdString();

  const auto removed_asset = model_dir / catalog->assets.front().local_path;
  std::filesystem::remove(removed_asset);
  error.clear();
  loaded = detail::LoadLocalResolvedModelManifestForActivation(
      QStringLiteral("mobileclip2-s2-en"), PathToQString(base_dir), &error);
  EXPECT_FALSE(loaded.has_value());
  EXPECT_TRUE(error.contains(QStringLiteral("missing"), Qt::CaseInsensitive))
      << error.toStdString();
}

// ── Create project while "loading" — second call rejected ──────────────────

TEST_F(ProjectTests, CreateProject_DoubleCall_SecondRejected) {
  ApplicationModuleHost backend;

  const bool first =
      backend.project()->CreateProjectInFolderNamed(PathToQString(temp_dir_), "proj_a");

  // If first call started async loading, a second call should be rejected.
  if (first && backend.project()->ProjectLoading()) {
    // Create a different subfolder so paths differ.
    const auto subDir = temp_dir_ / "sub";
    std::filesystem::create_directories(subDir);
    const bool second =
        backend.project()->CreateProjectInFolderNamed(PathToQString(subDir), "proj_b");
    EXPECT_FALSE(second);
  }

  // Drain everything so destructor is clean.
  ProcessEvents(2000);
}

// ── Load project — non-existent file ───────────────────────────────────────

TEST_F(ProjectTests, LoadProject_NonexistentFile_Fails) {
  ApplicationModuleHost backend;
  const bool   ok = backend.project()->LoadProject("C:/nonexistent/project.json");
  EXPECT_FALSE(ok);
  EXPECT_FALSE(backend.project()->ServiceReady());
}

// ── Load project — invalid format ──────────────────────────────────────────

TEST_F(ProjectTests, LoadProject_InvalidFormat_Fails) {
  ApplicationModuleHost backend;

  // Create a temporary .txt file — not a valid project format.
  const auto txtPath = temp_dir_ / "notes.txt";
  {
    std::ofstream ofs(txtPath);
    ofs << "hello world";
  }

  const bool ok = backend.project()->LoadProject(PathToQString(txtPath));
  EXPECT_FALSE(ok);
}

TEST_F(ProjectTests, LoadProject_OldPackedProjectVersion_Fails) {
  const auto oldProjectPath = temp_dir_ / "old_project.alcd";
  {
    std::ofstream out(oldProjectPath, std::ios::binary | std::ios::trunc);
    out.write(project_pack::kPackedProjectMagic.data(),
              static_cast<std::streamsize>(project_pack::kPackedProjectMagic.size()));
    WriteU32Le(out, project_pack::kPackedProjectVersion - 1);
  }

  ApplicationModuleHost backend;
  EXPECT_FALSE(backend.project()->LoadProject(PathToQString(oldProjectPath)));
  EXPECT_FALSE(backend.project()->ServiceReady());
}

TEST_F(ProjectTests, LoadProject_MetadataJsonProject_Fails) {
  const auto dbPath = temp_dir_ / "corrupt_meta.db";
  const auto metaPath = temp_dir_ / "corrupt_meta.json";
  CreateMetadataProject(dbPath, metaPath);

  ApplicationModuleHost backend;
  EXPECT_FALSE(backend.project()->LoadProject(PathToQString(metaPath)));
  EXPECT_FALSE(backend.project()->ServiceReady());
}

TEST_F(ProjectTests, LoadProject_CorruptPackedProjectPayload_Fails) {
  {
    ApplicationModuleHost backend;
    ASSERT_TRUE(CreateTestProject(backend, "corrupt_packed_project"));
    ASSERT_TRUE(SaveProjectAndWait(*backend.project()));
  }

  const auto packedProjectPath = FindPackedProjectPath(temp_dir_);
  ASSERT_TRUE(packedProjectPath.has_value());

  {
    std::fstream file(*packedProjectPath, std::ios::binary | std::ios::in | std::ios::out);
    ASSERT_TRUE(file.is_open());
    file.seekg(-1, std::ios::end);
    char byte = 0;
    file.read(&byte, 1);
    file.clear();
    file.seekp(-1, std::ios::end);
    byte ^= 0x01;
    file.write(&byte, 1);
  }

  // The loader thread unpacks the package, so the checksum failure ends the started load.
  ApplicationModuleHost backend;
  ASSERT_TRUE(backend.project()->LoadProject(PathToQString(*packedProjectPath)));
  ASSERT_TRUE(WaitForProjectLoadToFinish(backend));
  EXPECT_FALSE(backend.project()->ServiceReady());
  EXPECT_FALSE(backend.project()->ProjectLoading());
  EXPECT_NE(backend.project()->ServiceMessage().indexOf(QStringLiteral("checksum")), -1)
      << backend.project()->ServiceMessage().toStdString();
}

TEST_F(ProjectTests, LoadProject_ValidMetadataProject_Fails) {
  const auto dbPath = temp_dir_ / "valid_project.db";
  const auto metaPath = temp_dir_ / "valid_project.json";
  CreateMetadataProject(dbPath, metaPath);

  ApplicationModuleHost backend;
  EXPECT_FALSE(backend.project()->LoadProject(PathToQString(metaPath)));
  EXPECT_FALSE(backend.project()->ServiceReady());
}

TEST_F(ProjectTests, LoadProject_ValidPackedProject_Succeeds) {
  {
    ApplicationModuleHost backend;
    ASSERT_TRUE(CreateTestProject(backend, "valid_packed_project"));
    ASSERT_TRUE(SaveProjectAndWait(*backend.project()));
  }

  const auto packedProjectPath = FindPackedProjectPath(temp_dir_);
  ASSERT_TRUE(packedProjectPath.has_value());

  ApplicationModuleHost backend;
  QSignalSpy projectSpy(backend.project(), &ProjectModule::ProjectChanged);
  ASSERT_TRUE(backend.project()->LoadProject(PathToQString(*packedProjectPath)));
  ASSERT_TRUE(WaitForSignal(projectSpy, 15000));
  ProcessEvents(500);

  EXPECT_TRUE(backend.project()->ServiceReady());
}

TEST_F(ProjectTests, LoadProject_ExternalPackedProjectFromEnv_Succeeds) {
  const char* raw_path = std::getenv("ALCEDO_TEST_PACKED_PROJECT_PATH");
  if (raw_path == nullptr || raw_path[0] == '\0') {
    GTEST_SKIP() << "Set ALCEDO_TEST_PACKED_PROJECT_PATH to load a real .alcd project.";
  }

  ApplicationModuleHost backend;
  QSignalSpy projectSpy(backend.project(), &ProjectModule::ProjectChanged);
  ASSERT_TRUE(backend.project()->LoadProject(QString::fromLocal8Bit(raw_path)));
  ASSERT_TRUE(WaitForSignal(projectSpy, 30000));
  ProcessEvents(500);

  EXPECT_TRUE(backend.project()->ServiceReady()) << backend.project()->ServiceMessage().toStdString();
}

TEST_F(ProjectTests, LoadProject_ExternalPackedProjectFromEnv_RequestsThumbnails) {
  const char* raw_path = std::getenv("ALCEDO_TEST_PACKED_PROJECT_PATH");
  if (raw_path == nullptr || raw_path[0] == '\0') {
    GTEST_SKIP() << "Set ALCEDO_TEST_PACKED_PROJECT_PATH to load a real .alcd project.";
  }

  ApplicationModuleHost backend;
  QSignalSpy projectSpy(backend.project(), &ProjectModule::ProjectChanged);
  ASSERT_TRUE(backend.project()->LoadProject(QString::fromLocal8Bit(raw_path)));
  ASSERT_TRUE(WaitForSignal(projectSpy, 30000));
  ProcessEvents(500);
  ASSERT_TRUE(backend.project()->ServiceReady()) << backend.project()->ServiceMessage().toStdString();

  auto* model = qobject_cast<AlbumThumbnailModel*>(backend.library()->ThumbnailModel());
  ASSERT_NE(model, nullptr);
  ASSERT_GT(model->count(), 0);

  QSignalSpy thumbnailSpy(backend.library(), &LibraryModule::ThumbnailUpdated);
  for (int i = 0; i < model->count(); ++i) {
    const QVariantMap row = model->getItemAt(i);
    backend.library()->SetThumbnailVisible(row.value(QStringLiteral("elementId")).toUInt(),
                                row.value(QStringLiteral("imageId")).toUInt(), true, 512);
  }

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (thumbnailSpy.count() < model->count() && std::chrono::steady_clock::now() < deadline) {
    ProcessEvents(100);
  }
  EXPECT_GE(thumbnailSpy.count(), model->count());
}

TEST_F(ProjectTests, LoadProject_ExternalPackedProjectFromEnv_StartsSemanticGeneration) {
  const char* raw_path = std::getenv("ALCEDO_TEST_PACKED_PROJECT_PATH");
  if (raw_path == nullptr || raw_path[0] == '\0') {
    GTEST_SKIP() << "Set ALCEDO_TEST_PACKED_PROJECT_PATH to load a real .alcd project.";
  }

  ApplicationModuleHost backend;
  QSignalSpy projectSpy(backend.project(), &ProjectModule::ProjectChanged);
  ASSERT_TRUE(backend.project()->LoadProject(QString::fromLocal8Bit(raw_path)));
  ASSERT_TRUE(WaitForSignal(projectSpy, 30000));
  ProcessEvents(500);
  ASSERT_TRUE(backend.project()->ServiceReady()) << backend.project()->ServiceMessage().toStdString();

  auto* semantic = backend.semantic_generation();
  ASSERT_NE(semantic, nullptr);
  semantic->RefreshAlbumSummary();
  if (semantic->AlbumTotalCount() <= 0) {
    GTEST_SKIP() << "The external project has no images.";
  }

  QSignalSpy stateSpy(semantic, &SemanticGenerationController::StateChanged);
  semantic->StartAlbumGeneration(true);

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(3);
  while (semantic->Running() && std::chrono::steady_clock::now() < deadline) {
    ProcessEvents(250);
  }
  EXPECT_FALSE(semantic->Running()) << semantic->StatusText().toStdString();
  EXPECT_FALSE(stateSpy.isEmpty());
}

// ── Save project — no project loaded ───────────────────────────────────────

TEST_F(ProjectTests, SaveProject_NoProject_Fails) {
  ApplicationModuleHost backend;
  const bool   ok = backend.project()->SaveProject();
  EXPECT_FALSE(ok);
}

// ── Save project — after create ────────────────────────────────────────────

TEST_F(ProjectTests, SaveProject_AfterCreate_Succeeds) {
  ApplicationModuleHost backend;
  ASSERT_TRUE(CreateTestProject(backend));

  EXPECT_TRUE(SaveProjectAndWait(*backend.project()));
  EXPECT_TRUE(std::filesystem::exists(backend.project()->handler().package_path()));
}

TEST_F(ProjectTests, CreateProjectWhileProjectOpen_CompletesSwitch) {
  ApplicationModuleHost backend;
  ASSERT_TRUE(CreateTestProject(backend, "first_project"));

  QSignalSpy project_spy(backend.project(), &ProjectModule::ProjectChanged);
  ASSERT_TRUE(backend.project()->CreateProjectInFolderNamed(PathToQString(temp_dir_), "second_project"));
  ASSERT_TRUE(WaitForProjectLoadToFinish(backend, 15000));
  ProcessEvents(500);

  EXPECT_TRUE(backend.project()->ServiceReady());
  EXPECT_FALSE(backend.project()->ProjectLoading());
  EXPECT_GE(project_spy.count(), 1);
}

// ── Stderr capture for warning verification ─────────────────────────────────

/// Capture the actual Qt warning regardless of the Windows log destination or format.
class ScopedProjectSummaryWarnings {
 public:
  ScopedProjectSummaryWarnings() {
    count_ = 0;
    previous_ = qInstallMessageHandler(Capture);
  }
  ~ScopedProjectSummaryWarnings() { qInstallMessageHandler(previous_); }
  ScopedProjectSummaryWarnings(const ScopedProjectSummaryWarnings&) = delete;
  auto operator=(const ScopedProjectSummaryWarnings&) -> ScopedProjectSummaryWarnings& = delete;
  [[nodiscard]] auto count() const -> int { return count_.load(); }

 private:
  static void Capture(QtMsgType type, const QMessageLogContext&, const QString& message) {
    if (type == QtWarningMsg &&
        message.startsWith(QStringLiteral("Project data summary differs from saved metadata."))) {
      ++count_;
    }
  }
  static inline std::atomic<int> count_ = 0;
  QtMessageHandler previous_ = nullptr;
};

// ── Pack/Unpack round-trip ──────────────────────────────────────────────────

TEST_F(ProjectTests, PackUnpack_RoundTrip_Succeeds) {
  const auto dbPath   = temp_dir_ / "roundtrip.db";
  const auto metaPath = temp_dir_ / "roundtrip.json";
  CreateMetadataProject(dbPath, metaPath);

  auto project =
      std::make_shared<ProjectService>(dbPath, metaPath, ProjectOpenMode::kLoadExisting);

  std::filesystem::path snapshotPath;
  ASSERT_TRUE(project_pack::BuildTempDbSnapshotPath(&snapshotPath, nullptr));
  ASSERT_TRUE(project_pack::CreateLiveDbSnapshot(project, snapshotPath, nullptr));

  const auto packedPath = temp_dir_ / "roundtrip.alcd";
  ASSERT_TRUE(project_pack::WritePackedProject(packedPath, metaPath, snapshotPath, nullptr));

  // Read back and verify the binary header.
  std::string metaBytes;
  const auto  readDbPath = temp_dir_ / "roundtrip_read.db";
  ASSERT_TRUE(project_pack::ReadPackedProject(packedPath, &metaBytes, readDbPath, nullptr));
  EXPECT_FALSE(metaBytes.empty());
  EXPECT_GT(std::filesystem::file_size(readDbPath), 0U);

  // Unpack to workspace and verify the project loads without warnings.
  std::filesystem::path              workspaceDir;
  project_pack::ProjectWorkspaceLock workspaceLock;
  ASSERT_TRUE(project_pack::CreateProjectWorkspace("roundtrip_test", &workspaceDir, &workspaceLock,
                                                   nullptr));
  std::filesystem::path unpackedDbPath, unpackedMetaPath;
  ASSERT_TRUE(project_pack::UnpackProjectToWorkspace(packedPath, workspaceDir,
                                                      "roundtrip_test", &unpackedDbPath,
                                                      &unpackedMetaPath, nullptr));

  {
    ScopedProjectSummaryWarnings warnings;
    EXPECT_NO_THROW({
      ProjectService(unpackedDbPath, unpackedMetaPath, ProjectOpenMode::kLoadExisting);
    });
    // No data summary warning expected for a clean round-trip.
    EXPECT_EQ(warnings.count(), 0);
  }

  // Metadata should contain the expected fields.
  std::ifstream metaFile(unpackedMetaPath);
  ASSERT_TRUE(metaFile.is_open());
  nlohmann::json meta;
  metaFile >> meta;
  EXPECT_TRUE(meta.contains("project_file_version"));
  EXPECT_TRUE(meta.contains("data_summary"));
  EXPECT_TRUE(meta["data_summary"].contains("tables"));

  workspaceLock.Release();
  std::error_code ec;
  std::filesystem::remove_all(workspaceDir, ec);
  std::filesystem::remove(snapshotPath, ec);
}

// ── Header corruption detection ──────────────────────────────────────────────

TEST_F(ProjectTests, PackUnpack_CorruptHeader_Detected) {
  const auto dbPath   = temp_dir_ / "corrupt_hdr.db";
  const auto metaPath = temp_dir_ / "corrupt_hdr.json";
  CreateMetadataProject(dbPath, metaPath);

  auto project =
      std::make_shared<ProjectService>(dbPath, metaPath, ProjectOpenMode::kLoadExisting);

  std::filesystem::path snapshotPath;
  ASSERT_TRUE(project_pack::BuildTempDbSnapshotPath(&snapshotPath, nullptr));
  ASSERT_TRUE(project_pack::CreateLiveDbSnapshot(project, snapshotPath, nullptr));

  const auto packedPath = temp_dir_ / "corrupt_hdr.alcd";
  ASSERT_TRUE(project_pack::WritePackedProject(packedPath, metaPath, snapshotPath, nullptr));

  // Corrupt the version field (offset 8, byte 0) — the version is stored as
  // 4-byte LE right after the 8-byte magic.
  {
    std::fstream f(packedPath, std::ios::binary | std::ios::in | std::ios::out);
    ASSERT_TRUE(f.is_open());
    f.seekp(8);  // first byte of version
    char corrupt = 0xFF;
    f.write(&corrupt, 1);
    f.close();
  }

  std::string metaBytes;
  const auto  readDbPath = temp_dir_ / "corrupt_hdr_read.db";
  EXPECT_FALSE(project_pack::ReadPackedProject(packedPath, &metaBytes, readDbPath, nullptr));
  EXPECT_FALSE(std::filesystem::exists(readDbPath));

  std::error_code ec;
  std::filesystem::remove(snapshotPath, ec);
}

TEST_F(ProjectTests, PackUnpack_CorruptChecksum_Detected) {
  const auto dbPath   = temp_dir_ / "corrupt_cs.db";
  const auto metaPath = temp_dir_ / "corrupt_cs.json";
  CreateMetadataProject(dbPath, metaPath);

  auto project =
      std::make_shared<ProjectService>(dbPath, metaPath, ProjectOpenMode::kLoadExisting);

  std::filesystem::path snapshotPath;
  ASSERT_TRUE(project_pack::BuildTempDbSnapshotPath(&snapshotPath, nullptr));
  ASSERT_TRUE(project_pack::CreateLiveDbSnapshot(project, snapshotPath, nullptr));

  const auto packedPath = temp_dir_ / "corrupt_cs.alcd";
  ASSERT_TRUE(project_pack::WritePackedProject(packedPath, metaPath, snapshotPath, nullptr));

  // Corrupt a metadata byte so the checksum won't match.  Metadata starts at
  // offset 8 (magic) + 4 (version) + 8 (meta_size) + 8 (db_size) + 8 (checksum) = 36.
  {
    std::fstream f(packedPath, std::ios::binary | std::ios::in | std::ios::out);
    ASSERT_TRUE(f.is_open());
    f.seekp(36);  // first byte of meta payload
    char corrupt = 0xCC;
    f.write(&corrupt, 1);
    f.close();
  }

  // The database payload is copied before the checksum is known; the failed read removes it.
  std::string metaBytes;
  const auto  readDbPath = temp_dir_ / "corrupt_cs_read.db";
  EXPECT_FALSE(project_pack::ReadPackedProject(packedPath, &metaBytes, readDbPath, nullptr));
  EXPECT_FALSE(std::filesystem::exists(readDbPath));

  std::error_code ec2;
  std::filesystem::remove(snapshotPath, ec2);
}

// ── data_summary diagnostics: tampered metadata ──────────────────────────────

TEST_F(ProjectTests, DataSummary_WarnsOnTamperedMetadata) {
  const auto dbPath   = temp_dir_ / "tamper_meta.db";
  const auto metaPath = temp_dir_ / "tamper_meta.json";
  CreateMetadataProject(dbPath, metaPath);

  // Modify the saved data_summary to claim more rows than exist.
  nlohmann::json metadata;
  {
    std::ifstream f(metaPath);
    ASSERT_TRUE(f.is_open());
    f >> metadata;
  }
  ASSERT_TRUE(metadata.contains("data_summary"));
  metadata["data_summary"]["tables"]["Element"]["rows"] = 999999;
  {
    std::ofstream f(metaPath, std::ios::trunc);
    ASSERT_TRUE(f.is_open());
    f << metadata.dump(4);
  }

  // Repack so the checksum covers the modified metadata.
  auto project =
      std::make_shared<ProjectService>(dbPath, metaPath, ProjectOpenMode::kLoadExisting);

  std::filesystem::path snapshotPath;
  ASSERT_TRUE(project_pack::BuildTempDbSnapshotPath(&snapshotPath, nullptr));
  ASSERT_TRUE(project_pack::CreateLiveDbSnapshot(project, snapshotPath, nullptr));

  const auto packedPath = temp_dir_ / "tamper_meta.alcd";
  ASSERT_TRUE(project_pack::WritePackedProject(packedPath, metaPath, snapshotPath, nullptr));

  // Unpack to workspace.
  std::filesystem::path              workspaceDir;
  project_pack::ProjectWorkspaceLock workspaceLock;
  ASSERT_TRUE(
      project_pack::CreateProjectWorkspace("tamper_test", &workspaceDir, &workspaceLock, nullptr));
  std::filesystem::path unpackedDbPath, unpackedMetaPath;
  ASSERT_TRUE(project_pack::UnpackProjectToWorkspace(packedPath, workspaceDir,
                                                      "tamper_test", &unpackedDbPath,
                                                      &unpackedMetaPath, nullptr));

  // Loading should succeed but emit a data_summary warning.
  {
    ScopedProjectSummaryWarnings warnings;
    EXPECT_NO_THROW({
      ProjectService(unpackedDbPath, unpackedMetaPath, ProjectOpenMode::kLoadExisting);
    });
    EXPECT_EQ(warnings.count(), 1);
  }

  workspaceLock.Release();
  std::error_code ec;
  std::filesystem::remove_all(workspaceDir, ec);
  std::filesystem::remove(snapshotPath, ec);
}

// ── data_summary diagnostics: DB modified after save ─────────────────────────

TEST_F(ProjectTests, DataSummary_WarnsOnDbChanged) {
  const auto dbPath   = temp_dir_ / "db_mod.db";
  const auto metaPath = temp_dir_ / "db_mod.json";
  CreateMetadataProject(dbPath, metaPath);

  // Modify the database outside of the project so the stored data_summary
  // no longer matches.
  {
    Storage storage(dbPath);
    auto           guard = StorageTestAccess::GetDatabase(storage).GetConnectionGuard();
    duckdb_result  result;
    ASSERT_EQ(duckdb_query(guard.conn_,
                           "INSERT INTO Element (id, type, element_name, "
                           "added_time, modified_time, ref_count) "
                           "VALUES (88888, 1, 'extra_elem', NOW(), NOW(), 0);",
                           &result),
              DuckDBSuccess);
    duckdb_destroy_result(&result);
  }

  // Load — should succeed but warn about mismatched summary.
  {
    ScopedProjectSummaryWarnings warnings;
    EXPECT_NO_THROW({
      ProjectService(dbPath, metaPath, ProjectOpenMode::kLoadExisting);
    });
    EXPECT_EQ(warnings.count(), 1);
  }
}

// ── Create project with default name via convenience overload ──────────────

TEST_F(ProjectTests, CreateProjectInFolder_DefaultName_Succeeds) {
  ApplicationModuleHost backend;
  QSignalSpy projSpy(backend.project(), &ProjectModule::ProjectChanged);

  const bool ok = backend.project()->CreateProjectInFolder(PathToQString(temp_dir_));
  EXPECT_TRUE(ok);

  WaitForSignal(projSpy, 15000);
  ProcessEvents(500);
  EXPECT_TRUE(backend.project()->ServiceReady());
}


// ── Welcome surface preview ─────────────────────────────────────────────────

using WelcomePreviewTests = ApplicationModuleHostTestFixture;

auto RecentEntryIndex(const ProjectModule& project, const std::filesystem::path& path) -> int {
  const auto entries = project.RecentProjects();
  for (int i = 0; i < entries.size(); ++i) {
    std::error_code ec;
    const auto      entry_path =
        std::filesystem::path(entries[i].toMap().value("path").toString().toStdWString());
    if (std::filesystem::equivalent(entry_path, path, ec)) {
      return i;
    }
  }
  return -1;
}

auto RecentEntryLastOpenedMs(const ProjectModule& project, const std::filesystem::path& path)
    -> qint64 {
  const int index = RecentEntryIndex(project, path);
  return index < 0 ? -1
                   : project.RecentProjects()[index].toMap().value("lastOpenedMs").toLongLong();
}

bool IsLoadedPackage(const ApplicationModuleHost& host, const std::filesystem::path& path) {
  std::error_code ec;
  return std::filesystem::equivalent(host.project()->handler().package_path(), path, ec);
}

bool IsWelcomeProject(const ApplicationModuleHost& host, const std::filesystem::path& path) {
  std::error_code ec;
  return std::filesystem::equivalent(
      std::filesystem::path(host.project()->WelcomeProjectPath().toStdWString()), path, ec);
}

// Registers @p older and then @p newer, so the recent list is [newer, older] with distinct
// last-opened times.
void RegisterRecentPair(ProjectModule& project, const std::filesystem::path& older,
                        const std::filesystem::path& newer) {
  project.RegisterRecentProject(older);
  ProcessEvents(20);
  project.RegisterRecentProject(newer);
}

auto CorruptPackageCopy(const std::filesystem::path& source, const std::filesystem::path& target)
    -> std::filesystem::path {
  std::filesystem::copy_file(source, target, std::filesystem::copy_options::overwrite_existing);
  std::fstream file(target, std::ios::binary | std::ios::in | std::ios::out);
  file.seekg(-1, std::ios::end);
  char byte = 0;
  file.read(&byte, 1);
  file.clear();
  file.seekp(-1, std::ios::end);
  byte ^= 0x01;
  file.write(&byte, 1);
  return target;
}

TEST_F(WelcomePreviewTests, PreviewProjectLoadsWithoutEnteringAndKeepsRecentOrder) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto                  older = BuildPackedProject(temp_dir_, "older_project");
  const auto                  newer = BuildPackedProject(temp_dir_, "newer_project");

  ApplicationModuleHost host;
  RegisterRecentPair(*host.project(), older, newer);
  const QVariantList recent_before = host.project()->RecentProjects();
  ASSERT_EQ(recent_before.size(), 2);

  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(older)));
  EXPECT_EQ(host.project()->ProjectLoadEntryMode(), QStringLiteral("preview"));
  EXPECT_TRUE(IsWelcomeProject(host, older));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));

  EXPECT_TRUE(host.project()->ServiceReady());
  EXPECT_FALSE(host.project()->ProjectEntered());
  EXPECT_TRUE(IsLoadedPackage(host, older));
  EXPECT_TRUE(host.project()->PreviewErrorMessage().isEmpty());
  EXPECT_TRUE(host.project()->ProjectLoadEntryMode().isEmpty());
  EXPECT_EQ(host.project()->RecentProjects(), recent_before);
}

TEST_F(WelcomePreviewTests, EnterLoadedProjectRegistersRecentEntry) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto                  older = BuildPackedProject(temp_dir_, "older_project");
  const auto                  newer = BuildPackedProject(temp_dir_, "newer_project");

  ApplicationModuleHost host;
  RegisterRecentPair(*host.project(), older, newer);
  const qint64 older_ms_before = RecentEntryLastOpenedMs(*host.project(), older);
  ASSERT_EQ(RecentEntryIndex(*host.project(), older), 1);

  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(older)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));
  ASSERT_FALSE(host.project()->ProjectEntered());
  ProcessEvents(20);

  QSignalSpy entered_spy(host.project(), &ProjectModule::ProjectEnteredChanged);
  ASSERT_TRUE(host.project()->EnterLoadedProject());

  EXPECT_TRUE(host.project()->ProjectEntered());
  EXPECT_EQ(entered_spy.count(), 1);
  EXPECT_EQ(RecentEntryIndex(*host.project(), older), 0);
  EXPECT_GT(RecentEntryLastOpenedMs(*host.project(), older), older_ms_before);
  // A second enter has nothing to do.
  EXPECT_FALSE(host.project()->EnterLoadedProject());
}

TEST_F(WelcomePreviewTests, EnterDuringPreviewLoadEntersOnCompletion) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto                  older = BuildPackedProject(temp_dir_, "older_project");
  const auto                  newer = BuildPackedProject(temp_dir_, "newer_project");

  ApplicationModuleHost host;
  RegisterRecentPair(*host.project(), older, newer);

  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(older)));
  ASSERT_TRUE(host.project()->ProjectLoading());
  EXPECT_TRUE(host.project()->EnterLoadedProject());
  EXPECT_EQ(host.project()->ProjectLoadEntryMode(), QStringLiteral("enter"));
  EXPECT_FALSE(host.project()->ProjectEntered());

  ASSERT_TRUE(WaitForProjectLoadIdle(host));
  EXPECT_TRUE(host.project()->ServiceReady());
  EXPECT_TRUE(host.project()->ProjectEntered());
  EXPECT_TRUE(IsLoadedPackage(host, older));
  EXPECT_EQ(RecentEntryIndex(*host.project(), older), 0);
}

TEST_F(WelcomePreviewTests, PreviewCloseLeavesPackageBytesUnchanged) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto package = BuildPackedProject(temp_dir_, "preview_close");
  const auto before = CapturePackageFileState(package);
  ASSERT_FALSE(before.bytes_.empty());

  ApplicationModuleHost host;
  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(package)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));
  ASSERT_TRUE(host.project()->ServiceReady());
  ASSERT_FALSE(host.project()->ProjectEntered());

  auto* close = host.application_close();
  QSignalSpy finished(close, &ApplicationCloseCoordinator::ApplicationCloseFinished);
  QSignalSpy aborted(close, &ApplicationCloseCoordinator::ApplicationCloseAborted);
  close->BeginSave();
  ASSERT_TRUE(WaitForSignal(finished, 15000));
  EXPECT_EQ(aborted.count(), 0);
  EXPECT_FALSE(host.project()->ServiceReady());
  EXPECT_EQ(ReadFileBytes(package), before.bytes_);
  EXPECT_EQ(std::filesystem::last_write_time(package), before.write_time_);
}

TEST_F(WelcomePreviewTests, PreviewSwitchLeavesUnenteredPackageBytesUnchanged) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto                  project_a = BuildPackedProject(temp_dir_, "project_a");
  const auto                  project_b = BuildPackedProject(temp_dir_, "project_b");

  ApplicationModuleHost host;
  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(project_a)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));
  ASSERT_TRUE(IsLoadedPackage(host, project_a));
  const auto package_a_before = CapturePackageFileState(project_a);

  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(project_b)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));

  ASSERT_TRUE(IsLoadedPackage(host, project_b));
  EXPECT_FALSE(host.project()->ProjectEntered());
  EXPECT_TRUE(host.project()->PreviewErrorMessage().isEmpty())
      << host.project()->PreviewErrorMessage().toStdString();
  EXPECT_EQ(ReadFileBytes(project_a), package_a_before.bytes_);
  EXPECT_EQ(std::filesystem::last_write_time(project_a), package_a_before.write_time_);
}

// Records the switch cleanup: after the swap, the retirement thread closes the previous project
// services and then removes the previous runtime workspace, off the UI thread.
TEST_F(WelcomePreviewTests, ProjectSwitchRemovesPreviousWorkspace) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto                  project_a = BuildPackedProject(temp_dir_, "project_a");
  const auto                  project_b = BuildPackedProject(temp_dir_, "project_b");

  ApplicationModuleHost       host;
  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(project_a)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));
  const std::filesystem::path workspace_a = host.project()->handler().workspace_dir();
  ASSERT_FALSE(workspace_a.empty());
  ASSERT_TRUE(std::filesystem::exists(workspace_a));

  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(project_b)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));

  ASSERT_TRUE(IsLoadedPackage(host, project_b));
  EXPECT_NE(host.project()->handler().workspace_dir(), workspace_a);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  while (std::filesystem::exists(workspace_a) && std::chrono::steady_clock::now() < deadline) {
    ProcessEvents(50);
  }
  EXPECT_FALSE(std::filesystem::exists(workspace_a)) << workspace_a.string();
}

// Issue #1175: the editor's checkpoint store lives for the application. An editor session in
// the previous project leaves no reference to its Storage, so the switch closes its database
// and removes its workspace.
TEST_F(WelcomePreviewTests, ProjectSwitchAfterAnEditorSessionRemovesPreviousWorkspace) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto                  project_a_dir = temp_dir_ / "project_a";
  std::filesystem::create_directories(project_a_dir);
  const auto populated = CreatePopulatedPackedProject(project_a_dir);
  ASSERT_TRUE(populated.has_value());
  const auto project_b = BuildPackedProject(temp_dir_, "project_b");

  ApplicationModuleHost host;
  ASSERT_TRUE(LoadPackedProject(host, populated->packed_path_));
  const std::filesystem::path workspace_a = host.project()->handler().workspace_dir();
  ASSERT_FALSE(workspace_a.empty());
  const std::weak_ptr<Storage> storage_a = host.project()->handler().project()->GetStorage();

  host.workspace_router()->OpenEditor(static_cast<uint>(populated->file_id_),
                                      static_cast<uint>(populated->image_id_));
  ProcessEvents(2000);
  host.workspace_router()->OpenLibrary();
  ProcessEvents(1000);

  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(project_b)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));
  ASSERT_TRUE(IsLoadedPackage(host, project_b));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  while (std::filesystem::exists(workspace_a) && std::chrono::steady_clock::now() < deadline) {
    ProcessEvents(50);
  }
  EXPECT_EQ(storage_a.use_count(), 0);
  EXPECT_FALSE(std::filesystem::exists(workspace_a)) << workspace_a.string();
}

TEST_F(WelcomePreviewTests, FailedDepartingSaveKeepsTheEnteredProject) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto old_package = BuildPackedProject(temp_dir_, "locked_departing_project");
  const auto new_package = BuildPackedProject(temp_dir_, "next_project");
  ApplicationModuleHost host;
  ASSERT_TRUE(LoadPackedProject(host, old_package));
  const auto before = CapturePackageFileState(old_package);

  QString error;
  auto lock = project_pack::LockPackedProjectWrite(old_package, &error);
  ASSERT_TRUE(lock) << error.toStdString();
  ASSERT_TRUE(host.project()->LoadProject(PathToQString(new_package)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));
  EXPECT_TRUE(IsLoadedPackage(host, old_package));
  EXPECT_TRUE(host.project()->ProjectEntered());
  EXPECT_EQ(ReadFileBytes(old_package), before.bytes_);
  EXPECT_EQ(std::filesystem::last_write_time(old_package), before.write_time_);

  lock.reset();
  ASSERT_TRUE(host.project()->LoadProject(PathToQString(new_package)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));
  EXPECT_TRUE(IsLoadedPackage(host, new_package));
}

TEST_F(WelcomePreviewTests, EnteredProjectSwitchRepacksPreviousPackage) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto                  project_a = BuildPackedProject(temp_dir_, "project_a");
  const auto                  project_b = BuildPackedProject(temp_dir_, "project_b");

  ApplicationModuleHost host;
  ASSERT_TRUE(host.project()->LoadProject(PathToQString(project_a)));
  EXPECT_EQ(host.project()->ProjectLoadEntryMode(), QStringLiteral("enter"));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));
  ASSERT_TRUE(host.project()->ProjectEntered());
  const auto package_a_before = CapturePackageFileState(project_a);

  ASSERT_TRUE(host.project()->LoadProject(PathToQString(project_b)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));

  ASSERT_TRUE(IsLoadedPackage(host, project_b));
  EXPECT_TRUE(host.project()->ProjectEntered());
  EXPECT_NE(std::filesystem::last_write_time(project_a), package_a_before.write_time_);
}

TEST_F(WelcomePreviewTests, PreviewFailureRemovesRecentEntryAndKeepsLoadedProject) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto                  project_a = BuildPackedProject(temp_dir_, "project_a");
  const auto                  corrupt_c =
      CorruptPackageCopy(BuildPackedProject(temp_dir_, "project_c_source"),
                         temp_dir_ / "project_c.alcd");

  ApplicationModuleHost host;
  RegisterRecentPair(*host.project(), project_a, corrupt_c);
  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(project_a)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));
  ASSERT_TRUE(IsLoadedPackage(host, project_a));

  // The header is valid, so the load starts; the loader thread fails on the checksum.
  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(corrupt_c)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));

  EXPECT_TRUE(host.project()->ServiceReady());
  EXPECT_TRUE(IsLoadedPackage(host, project_a));
  EXPECT_FALSE(host.project()->ProjectEntered());
  EXPECT_EQ(RecentEntryIndex(*host.project(), corrupt_c), -1);
  EXPECT_GE(RecentEntryIndex(*host.project(), project_a), 0);
  EXPECT_TRUE(IsWelcomeProject(host, corrupt_c));
  EXPECT_NE(host.project()->PreviewErrorMessage().indexOf(QStringLiteral("checksum")), -1)
      << host.project()->PreviewErrorMessage().toStdString();

  // The loaded project becomes the preview again without a reload.
  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(project_a)));
  EXPECT_FALSE(host.project()->ProjectLoading());
  EXPECT_TRUE(IsWelcomeProject(host, project_a));
  EXPECT_TRUE(host.project()->PreviewErrorMessage().isEmpty());
}

TEST_F(WelcomePreviewTests, PreviewOfMissingFileRemovesRecentEntryWithoutLoad) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto                  project_a = BuildPackedProject(temp_dir_, "project_a");
  const auto                  removed_b = BuildPackedProject(temp_dir_, "project_b");

  ApplicationModuleHost host;
  RegisterRecentPair(*host.project(), project_a, removed_b);
  std::filesystem::remove(removed_b);

  EXPECT_FALSE(host.project()->PreviewProject(PathToQString(removed_b)));
  EXPECT_FALSE(host.project()->ProjectLoading());
  EXPECT_EQ(RecentEntryIndex(*host.project(), project_a), 0);
  EXPECT_EQ(host.project()->RecentProjects().size(), 1);
  EXPECT_FALSE(host.project()->PreviewErrorMessage().isEmpty());
}

TEST_F(WelcomePreviewTests, PreviewOfLoadedProjectDoesNotReload) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto                  project_a = BuildPackedProject(temp_dir_, "project_a");

  ApplicationModuleHost host;
  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(project_a)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));

  QSignalSpy load_spy(host.project(), &ProjectModule::ProjectLoadStateChanged);
  QSignalSpy project_spy(host.project(), &ProjectModule::ProjectChanged);
  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(project_a)));
  ProcessEvents(200);

  EXPECT_FALSE(host.project()->ProjectLoading());
  EXPECT_EQ(load_spy.count(), 0);
  EXPECT_EQ(project_spy.count(), 0);
  EXPECT_TRUE(IsLoadedPackage(host, project_a));
}

TEST_F(WelcomePreviewTests, SecondPreviewWhileLoadingIsRejected) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto                  project_a = BuildPackedProject(temp_dir_, "project_a");
  const auto                  project_b = BuildPackedProject(temp_dir_, "project_b");

  ApplicationModuleHost host;
  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(project_a)));
  ASSERT_TRUE(host.project()->ProjectLoading());

  EXPECT_FALSE(host.project()->PreviewProject(PathToQString(project_b)));
  EXPECT_TRUE(IsWelcomeProject(host, project_a));

  ASSERT_TRUE(WaitForProjectLoadIdle(host));
  EXPECT_TRUE(IsLoadedPackage(host, project_a));
}

TEST_F(WelcomePreviewTests, PreviewOverviewCountsPhotosEditedAndCaptureRange) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto package = BuildPackedProject(temp_dir_, "overview", [](ProjectService& project) {
    const auto first = AddSyntheticPhoto(project, {L"first.dng", "2026-08-12 10:00:00"});
    const auto last  = AddSyntheticPhoto(project, {L"last.dng", "2026-08-20 18:30:00"});
    AddSyntheticPhoto(project, {L"undated.dng", ""});
    project.GetSleeveService()->Sync();
    // Two commits on one root count as one edited photo; a root without a commit is not edited.
    AddEditHistoryRows(project, first, 2);
    AddEditHistoryRows(project, last, 0);
  });

  ApplicationModuleHost host;
  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(package)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));
  ASSERT_TRUE(host.project()->ServiceReady()) << host.project()->ServiceMessage().toStdString();

  const QVariantMap overview = host.project()->ProjectOverview();
  EXPECT_EQ(overview.value("photoCount").toULongLong(), 3U);
  EXPECT_EQ(overview.value("editedPhotoCount").toULongLong(), 1U);
  EXPECT_EQ(overview.value("earliestCaptureDate").toDate(), QDate(2026, 8, 12));
  EXPECT_EQ(overview.value("latestCaptureDate").toDate(), QDate(2026, 8, 20));
}

TEST_F(WelcomePreviewTests, PreviewOverviewOfEmptyProjectHasNoCaptureRange) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto                  package = BuildPackedProject(temp_dir_, "empty_overview");

  ApplicationModuleHost host;
  EXPECT_TRUE(host.project()->ProjectOverview().isEmpty());
  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(package)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));

  const QVariantMap overview = host.project()->ProjectOverview();
  ASSERT_FALSE(overview.isEmpty());
  EXPECT_EQ(overview.value("photoCount").toULongLong(), 0U);
  EXPECT_EQ(overview.value("editedPhotoCount").toULongLong(), 0U);
  EXPECT_FALSE(overview.value("earliestCaptureDate").toDate().isValid());
  EXPECT_FALSE(overview.value("latestCaptureDate").toDate().isValid());
}

TEST_F(WelcomePreviewTests, ProjectOverviewExcludesImagesWithoutFileBinding) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto package = BuildPackedProject(temp_dir_, "unbound", [](ProjectService& project) {
    AddSyntheticPhoto(project, {L"bound_a.dng", "2025-01-02 03:04:05"});
    AddSyntheticPhoto(project, {L"bound_b.dng", "2025-01-03 03:04:05"});
    AddUnboundImage(project, L"unbound.dng");
    const auto image_rows =
        StorageTestAccess::GetDatabase(*project.GetStorage()).GetConnectionGuard();
    duckdb_result result;
    ASSERT_EQ(duckdb_query(image_rows.conn_, "SELECT COUNT(*) FROM Image;", &result),
              DuckDBSuccess);
    EXPECT_EQ(duckdb_value_int64(&result, 0, 0), 3);
    duckdb_destroy_result(&result);
  });

  ApplicationModuleHost host;
  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(package)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));

  EXPECT_EQ(host.project()->ProjectOverview().value("photoCount").toULongLong(), 2U);
}

TEST_F(WelcomePreviewTests, PreviewPopulatesFirstThumbnailRowsInLibraryOrder) {
  ScopedRecentProjectSettings settings(temp_dir_);
  const auto package = BuildPackedProject(temp_dir_, "cover_order", [](ProjectService& project) {
    AddSyntheticPhoto(project, {L"photo_1.dng", "2025-01-01 00:00:00"});
    AddSyntheticPhoto(project, {L"photo_2.dng", "2025-01-02 00:00:00"});
    AddSyntheticPhoto(project, {L"photo_3.dng", "2025-01-03 00:00:00"});
    AddSyntheticPhoto(project, {L"photo_4.dng", "2025-01-04 00:00:00"});
  });

  ApplicationModuleHost host;
  ASSERT_TRUE(host.project()->PreviewProject(PathToQString(package)));
  ASSERT_TRUE(WaitForProjectLoadIdle(host));

  const auto root_id = host.folders()->CurrentFolderElementId();
  ASSERT_TRUE(root_id.has_value());
  const auto expected =
      host.project()->handler().project()->GetAlbumBrowseService()->ListFilesInFolderById(
          *root_id, 0, 3);
  ASSERT_EQ(expected.size(), 3U);

  const auto& model = host.library()->model();
  ASSERT_GE(model.rowCount(), 3);
  const QVariantList cover_rows = model.getThumbnailStatesInRange(0, 2);
  ASSERT_EQ(cover_rows.size(), 3);
  for (int row = 0; row < 3; ++row) {
    EXPECT_EQ(model.getItemAt(row).value("elementId").toUInt(), expected[row].element_id_);
    EXPECT_EQ(cover_rows[row].toMap().value("elementId").toUInt(), expected[row].element_id_);
    EXPECT_EQ(cover_rows[row].toMap().value("imageId").toUInt(), expected[row].image_id_);
  }
}

}  // namespace
}  // namespace alcedo::ui::test
