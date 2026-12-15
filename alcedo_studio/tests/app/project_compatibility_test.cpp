//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// A project written by an earlier build opens and renders unchanged
// (raster_image_input_plan.md, section 7.4).
//
// tests/resources/compat/raw_project_abdb000c8.alcd was packed by build abdb000c8 (main before
// raster input). It holds one CI RAW image with one exposure commit. The JSON beside it records
// the committed document. The current build reads that document as ALDRT and renders it on
// Vulkan.
//
// tests/resources/compat/raw_project_0_3_8_open_drt.alcd was written by Alcedo Studio 0.3.8 (the
// release install of main cc4154892, through alcedo-cli on Vulkan): it imported the same CI RAW
// image and wrote five `odt` history rows on the import root: look Arriba, tonescale Custom,
// Rec.2020 with ST 2084 at 1000 nits, method ACES 2.0, and method OpenDRT again
// (aldrt_display_transform_plan.md, phase AL4, step 4).

#include <duckdb.h>
#include <gtest/gtest.h>

#include <QString>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "../support/storage_test_access.hpp"
#include "app/pipeline_root_state.hpp"
#include "app/pipeline_service.hpp"
#include "app/project_package_backend.hpp"
#include "app/project_service.hpp"
#include "edit/geometry/render_request.hpp"
#include "edit/graph/aldrt_params.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/image_geometry_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/history/commit_graph.hpp"
#include "edit/history/edit_commit_attribution.hpp"
#include "edit/history/edit_commit.hpp"
#include "edit/history/mini_git_working_history.hpp"
#include "edit/history/pipeline_document_checkpoint.hpp"
#include "edit/history/pipeline_edit_batch.hpp"
#include "edit/mask/mask_asset.hpp"
#include "edit/pipeline/pipeline_accelerator.hpp"
#include "edit/pipeline/pipeline_executor.hpp"
#include "edit/runtime/pipeline_apply_request.hpp"
#include "image/color_label.hpp"
#include "image/image.hpp"
#include "image/image_buffer.hpp"
#include "image/raster_color_description.hpp"
#include "json.hpp"
#include "resources/compat/project_version_reader_012.hpp"
#include "sleeve/storage.hpp"
#include "storage/store/edit_history/commit_graph_store.hpp"
#include "support/default_document_render_backend.hpp"
#include "support/project_compat_render.hpp"
#include "support/storage_invariants.hpp"
#include "support/stored_open_drt_params.hpp"
#include "support/test_temp_directory.hpp"
#include "utils/clock/time_provider.hpp"
#include "utils/string/convert.hpp"

namespace alcedo {
namespace {

auto CompatDir() -> std::filesystem::path { return ALCEDO_COMPAT_FIXTURE_DIR; }

/// The fixture stores the RAW path of the machine that wrote it. Point it at this checkout.
void RewriteImagePath(const std::filesystem::path& db_path, const std::filesystem::path& raw_path) {
  duckdb_database   database;
  duckdb_connection connection;
  ASSERT_EQ(duckdb_open(db_path.string().c_str(), &database), DuckDBSuccess);
  ASSERT_EQ(duckdb_connect(database, &connection), DuckDBSuccess);
  duckdb_prepared_statement statement;
  ASSERT_EQ(duckdb_prepare(connection, "UPDATE Image SET image_path = ?", &statement),
            DuckDBSuccess);
  const auto path_bytes = conv::ToBytes(raw_path.wstring());
  ASSERT_EQ(duckdb_bind_varchar(statement, 1, path_bytes.c_str()), DuckDBSuccess);
  duckdb_result result;
  ASSERT_EQ(duckdb_execute_prepared(statement, &result), DuckDBSuccess);
  EXPECT_EQ(duckdb_rows_changed(&result), 1u);
  duckdb_destroy_result(&result);
  duckdb_destroy_prepare(&statement);
  duckdb_disconnect(&connection);
  duckdb_close(&database);
}

#ifdef HAVE_VULKAN
void ExpectVulkanDisplayPixels(const cv::Mat& pixels) {
  ASSERT_FALSE(pixels.empty());
  ASSERT_EQ(pixels.type(), CV_32FC4);
  EXPECT_EQ(std::max(pixels.cols, pixels.rows), test::kCompatibilityRenderMaxEdge);
  EXPECT_TRUE(cv::checkRange(pixels, true, nullptr, -1.0e-5, 1.00001));
  cv::Scalar mean;
  cv::Scalar deviation;
  cv::meanStdDev(pixels, mean, deviation);
  EXPECT_GT(std::max({deviation[0], deviation[1], deviation[2]}), 0.0);
}
#endif

TEST(ProjectCompatibilityTest, EarlierProjectKeepsItsCommittedDocumentAndRendersOnVulkan) {
  const test::TestTempDirectory temp_dir;
  TimeProvider::Refresh();
  nlohmann::json expected;
  {
    std::ifstream in(CompatDir() / "raw_project_abdb000c8.json", std::ios::binary);
    ASSERT_TRUE(in.is_open());
    expected = nlohmann::json::parse(in);
  }
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "ci_rawfiles" /
                        expected.at("raw_fixture").get<std::string>();
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "CI RAW fixture is missing (Git LFS): " << raw_path.string();
  }

  const auto      workspace = temp_dir.Path() / "alcedo_project_compat";
  std::error_code ec;
  std::filesystem::remove_all(workspace, ec);
  std::filesystem::path db_path;
  std::filesystem::path meta_path;
  QString               error;
  ASSERT_TRUE(project_pack::UnpackProjectToWorkspace(CompatDir() / "raw_project_abdb000c8.alcd",
                                                     workspace, QStringLiteral("Compat"), &db_path,
                                                     &meta_path, &error))
      << error.toStdString();
  RewriteImagePath(db_path, raw_path);

  const auto element_id = expected.at("element_id").get<sl_element_id_t>();
  const auto image_id   = expected.at("image_id").get<image_id_t>();
  {
    ProjectService      project(db_path, meta_path);
    PipelineMgmtService pipelines(project.GetStorage());
    const auto          snapshot = pipelines.AcquireCommittedSnapshot(element_id);
    ASSERT_NE(snapshot, nullptr);
    EXPECT_EQ(snapshot->Document().ToJson(), expected.at("committed_document"));
    EXPECT_FALSE(snapshot->Document().Develop()->Params().RasterInput().has_value());

#ifdef HAVE_VULKAN
    // The document reads as ALDRT, which renders on Vulkan only (ALDRT plan, phase AL4).
    ExpectVulkanDisplayPixels(test::RenderCommittedElement(
        pipelines, *project.GetImagePoolService(), element_id, image_id));
#endif
  }
  std::filesystem::remove_all(workspace, ec);
}

TEST(ProjectCompatibilityTest, OldProjectCommitsReadAsUserAndSaveAnAgentCommit) {
  const test::TestTempDirectory temp_dir;
  TimeProvider::Refresh();
  nlohmann::json expected;
  {
    std::ifstream in(CompatDir() / "raw_project_abdb000c8.json", std::ios::binary);
    ASSERT_TRUE(in.is_open());
    expected = nlohmann::json::parse(in);
  }
  const auto workspace = temp_dir.Path() / "alcedo_project_compat_attribution";
  std::error_code ec;
  std::filesystem::remove_all(workspace, ec);
  std::filesystem::path db_path;
  std::filesystem::path meta_path;
  QString               error;
  ASSERT_TRUE(project_pack::UnpackProjectToWorkspace(CompatDir() / "raw_project_abdb000c8.alcd",
                                                     workspace, QStringLiteral("Compat"), &db_path,
                                                     &meta_path, &error))
      << error.toStdString();
  const auto element_id = expected.at("element_id").get<sl_element_id_t>();

  SetParameterChange change;
  change.target.owner_kind             = PipelineParameterOwnerKind::ColorGrade;
  change.target.node_id                = NodeId{"grade.primary"};
  change.target.adjustment_instance_id = AdjustmentInstanceId{"grade.primary.contrast"};
  change.target.field_key              = "contrast";
  change.before_value                  = nlohmann::json{{"contrast", 0.0}};
  change.after_value                   = nlohmann::json{{"contrast", 12.0}};
  change.before_enabled                = true;
  change.after_enabled                 = true;
  auto batch = PipelineEditBatch::Make(PipelineEditOperationKind::SetParameter, {change},
                                       "history.operation.set_parameter");

  commit_hash_t agent_hash{};
  std::size_t   commit_count = 0;
  {
    ProjectService   project(db_path, meta_path);
    auto guard = StorageTestAccess::GetDatabase(*project.GetStorage()).GetConnectionGuard();
    auto             lock  = guard.Lock();
    CommitGraphStore store(guard.conn_);
    auto             loaded = store.LoadGraph(element_id);
    ASSERT_TRUE(loaded.has_value());
    ASSERT_GT(loaded->CommitCount(), 0u);
    EXPECT_TRUE(loaded->GetAllCommitAttributions().empty())
        << "the commits of an old project are the user's";

    auto                  graph = std::make_shared<CommitGraph>(std::move(*loaded));
    MiniGitWorkingHistory history(graph, std::make_shared<MiniGitJournal>());
    const auto            prepared = history.PrepareAppendEdit(
        std::move(batch),
        EditCommitAttribution{std::string(kEditCommitAuthorAgent), "compat edit"});
    ASSERT_TRUE(prepared.ready) << prepared.error;
    const auto appended = history.PublishPreparedEdit(prepared);
    ASSERT_TRUE(appended.committed) << appended.error;
    agent_hash   = appended.commit->GetCommitHash();
    commit_count = graph->CommitCount();
    ASSERT_NO_THROW(store.Materialize(graph->CaptureMaterialization()));
  }
  {
    ProjectService   project(db_path, meta_path);
    auto guard = StorageTestAccess::GetDatabase(*project.GetStorage()).GetConnectionGuard();
    auto             lock  = guard.Lock();
    CommitGraphStore store(guard.conn_);
    const auto       reloaded = store.LoadGraph(element_id);
    ASSERT_TRUE(reloaded.has_value());
    EXPECT_EQ(reloaded->CommitCount(), commit_count);
    EXPECT_EQ(reloaded->GetAllCommitAttributions().size(), 1u);
    const auto* attribution = reloaded->FindCommitAttribution(agent_hash);
    ASSERT_NE(attribution, nullptr);
    EXPECT_EQ(attribution->author_, kEditCommitAuthorAgent);
    EXPECT_EQ(attribution->note_, "compat edit");
    test::ExpectStorageInvariants(*project.GetStorage());
  }
  std::filesystem::remove_all(workspace, ec);
}

/// Value of a one-cell query on the database file at @p db_path, opened without the project.
auto QueryDatabaseFileInt64(const std::filesystem::path& db_path, const std::string& sql)
    -> std::int64_t {
  duckdb_database   database;
  duckdb_connection connection;
  EXPECT_EQ(duckdb_open(db_path.string().c_str(), &database), DuckDBSuccess);
  EXPECT_EQ(duckdb_connect(database, &connection), DuckDBSuccess);
  duckdb_result result;
  EXPECT_EQ(duckdb_query(connection, sql.c_str(), &result), DuckDBSuccess) << sql;
  const auto value = duckdb_value_int64(&result, 0, 0);
  duckdb_destroy_result(&result);
  duckdb_disconnect(&connection);
  duckdb_close(&database);
  return value;
}

constexpr const char* kMaskAssetTableCountSql =
    "SELECT COUNT(*) FROM information_schema.tables WHERE table_name = 'MaskAsset';";

/// 32 x 24 two-region R8 asset.
auto MakeCompatMaskAsset() -> MaskAsset {
  MaskAsset asset;
  asset.descriptor.extent           = {32, 24};
  asset.descriptor.reference_bounds = NormalizedRect{0.125f, 0.25f, 0.5f, 0.5f};
  asset.pixels.assign(32 * 24, 0);
  for (std::size_t y = 2; y < 10; ++y) {
    for (std::size_t x = 3; x < 12; ++x) {
      asset.pixels[y * 32 + x] = 255;
    }
  }
  for (std::size_t y = 14; y < 22; ++y) {
    for (std::size_t x = 18; x < 30; ++x) {
      asset.pixels[y * 32 + x] = 128;
    }
  }
  asset.key = MakeMaskAssetKey(asset.descriptor, asset.pixels);
  return asset;
}

// SM5.1 M10 and D19: a project database written before the MaskAsset table gains the table at
// open and keeps its rows; no project version change is needed.
TEST(ProjectCompatibilityTest, ExistingProjectDatabaseGetsTheMaskAssetTable) {
  const test::TestTempDirectory temp_dir;
  TimeProvider::Refresh();
  const auto workspace = temp_dir.Path() / "alcedo_project_compat_mask_asset";
  std::error_code ec;
  std::filesystem::remove_all(workspace, ec);
  std::filesystem::path db_path;
  std::filesystem::path meta_path;
  QString               error;
  ASSERT_TRUE(project_pack::UnpackProjectToWorkspace(CompatDir() / "raw_project_abdb000c8.alcd",
                                                     workspace, QStringLiteral("Compat"), &db_path,
                                                     &meta_path, &error))
      << error.toStdString();
  ASSERT_EQ(QueryDatabaseFileInt64(db_path, kMaskAssetTableCountSql), 0)
      << "the fixture must predate the MaskAsset table";
  const auto commit_count = QueryDatabaseFileInt64(db_path, "SELECT COUNT(*) FROM EditCommit;");
  const auto image_count  = QueryDatabaseFileInt64(db_path, "SELECT COUNT(*) FROM Image;");
  ASSERT_GT(commit_count, 0);

  const auto asset = MakeCompatMaskAsset();
  {
    ProjectService      project(db_path, meta_path);
    PipelineMgmtService pipelines(project.GetStorage());
    pipelines.PutMaskAsset(asset);
    EXPECT_EQ(pipelines.ReadMaskAsset(asset.key).pixels, asset.pixels);
  }
  EXPECT_EQ(QueryDatabaseFileInt64(db_path, kMaskAssetTableCountSql), 1);
  EXPECT_EQ(QueryDatabaseFileInt64(db_path, "SELECT COUNT(*) FROM MaskAsset;"), 1);
  EXPECT_EQ(QueryDatabaseFileInt64(db_path, "SELECT COUNT(*) FROM EditCommit;"), commit_count);
  EXPECT_EQ(QueryDatabaseFileInt64(db_path, "SELECT COUNT(*) FROM Image;"), image_count);
  std::filesystem::remove_all(workspace, ec);
}

// SM5.1 M10: Save packs the DuckDB file, so the asset rows travel with the .alcd package.
TEST(ProjectCompatibilityTest, PackedProjectKeepsMaskAssetRows) {
  const test::TestTempDirectory temp_dir;
  TimeProvider::Refresh();
  const auto source_workspace = temp_dir.Path() / "alcedo_project_compat_mask_pack_source";
  const auto unpacked_workspace = temp_dir.Path() / "alcedo_project_compat_mask_pack_unpacked";
  const auto packed_path = temp_dir.Path() / "alcedo_project_compat_mask_pack.alcd";
  std::error_code ec;
  std::filesystem::remove_all(source_workspace, ec);
  std::filesystem::remove_all(unpacked_workspace, ec);
  std::filesystem::remove(packed_path, ec);
  std::filesystem::path db_path;
  std::filesystem::path meta_path;
  QString               error;
  ASSERT_TRUE(project_pack::UnpackProjectToWorkspace(CompatDir() / "raw_project_abdb000c8.alcd",
                                                     source_workspace, QStringLiteral("Compat"),
                                                     &db_path, &meta_path, &error))
      << error.toStdString();

  const auto asset = MakeCompatMaskAsset();
  {
    auto                project = std::make_shared<ProjectService>(db_path, meta_path);
    PipelineMgmtService pipelines(project->GetStorage());
    pipelines.PutMaskAsset(asset);
    std::filesystem::path snapshot_path;
    ASSERT_TRUE(project_pack::BuildTempDbSnapshotPath(&snapshot_path, &error))
        << error.toStdString();
    ASSERT_TRUE(project_pack::CreateLiveDbSnapshot(project, snapshot_path, &error))
        << error.toStdString();
    ASSERT_TRUE(project_pack::WritePackedProject(packed_path, meta_path, snapshot_path, &error))
        << error.toStdString();
    std::filesystem::remove(snapshot_path, ec);
  }

  std::filesystem::path unpacked_db_path;
  std::filesystem::path unpacked_meta_path;
  ASSERT_TRUE(project_pack::UnpackProjectToWorkspace(packed_path, unpacked_workspace,
                                                     QStringLiteral("Compat"), &unpacked_db_path,
                                                     &unpacked_meta_path, &error))
      << error.toStdString();
  {
    ProjectService      project(unpacked_db_path, unpacked_meta_path);
    PipelineMgmtService pipelines(project.GetStorage());
    const auto          read = pipelines.ReadMaskAsset(asset.key);
    EXPECT_EQ(read.descriptor, asset.descriptor);
    EXPECT_EQ(read.pixels, asset.pixels);
  }
  std::filesystem::remove_all(source_workspace, ec);
  std::filesystem::remove_all(unpacked_workspace, ec);
  std::filesystem::remove(packed_path, ec);
}

/// Text of a one-cell query on the database file at @p db_path, opened without the project.
auto QueryDatabaseFileText(const std::filesystem::path& db_path, const std::string& sql)
    -> std::string {
  duckdb_database   database;
  duckdb_connection connection;
  EXPECT_EQ(duckdb_open(db_path.string().c_str(), &database), DuckDBSuccess);
  EXPECT_EQ(duckdb_connect(database, &connection), DuckDBSuccess);
  duckdb_result result;
  EXPECT_EQ(duckdb_query(connection, sql.c_str(), &result), DuckDBSuccess) << sql;
  std::string value;
  if (char* cell = duckdb_value_varchar(&result, 0, 0); cell != nullptr) {
    value = cell;
    duckdb_free(cell);
  }
  duckdb_destroy_result(&result);
  duckdb_disconnect(&connection);
  duckdb_close(&database);
  return value;
}

auto ReadProjectFileVersion(const std::filesystem::path& meta_path) -> std::string {
  std::ifstream in(meta_path, std::ios::binary);
  EXPECT_TRUE(in.is_open());
  return nlohmann::json::parse(in).at("project_file_version").get<std::string>();
}

constexpr const char* kImageMarkColumnCountSql =
    "SELECT COUNT(*) FROM duckdb_columns() WHERE table_name = 'Image' "
    "AND column_name IN ('color_labels', 'delete_mark');";
constexpr const char* kRootIdsSql =
    "SELECT string_agg(element_id || ':' || root_id, ',' ORDER BY element_id) FROM PipelineRoot;";
constexpr const char* kEditStateRootIdsSql =
    "SELECT string_agg(element_id || ':' || root_id, ',' ORDER BY element_id) "
    "FROM ImageEditState;";
constexpr const char* kMountColumnCountSql =
    "SELECT COUNT(*) FROM duckdb_columns() WHERE table_name = 'Element' "
    "AND column_name = 'mount_id';";
constexpr const char* kMountTableCountSql =
    "SELECT COUNT(*) FROM duckdb_tables() WHERE table_name IN ('MountRoot', 'SourceFile');";
constexpr const char* kMountedElementCountSql =
    "SELECT COUNT(*) FROM Element WHERE mount_id IS NOT NULL;";

TEST(ProjectCompatibilityTest, AcceptedProjectKeepsCanonicalRootBytesAndCommitHash) {
  const test::TestTempDirectory temp_dir;
  TimeProvider::Refresh();
  const auto    fixture_dir = CompatDir();
  std::ifstream expected_input(fixture_dir / "raw_project_abdb000c8.json", std::ios::binary);
  ASSERT_TRUE(expected_input.is_open());
  const auto            expected   = nlohmann::json::parse(expected_input);
  const auto            element_id = expected.at("element_id").get<sl_element_id_t>();

  std::filesystem::path db_path;
  std::filesystem::path meta_path;
  QString               error;
  ASSERT_TRUE(project_pack::UnpackProjectToWorkspace(
      fixture_dir / "raw_project_abdb000c8.alcd", temp_dir.Path() / "workspace",
      QStringLiteral("Compat"), &db_path, &meta_path, &error))
      << error.toStdString();

  constexpr const char* kRootBytesSql =
      "SELECT serialized_pipeline_state::VARCHAR FROM PipelineRoot";
  constexpr const char* kCommitHashesSql =
      "SELECT string_agg(commit_hash, ',' ORDER BY commit_hash) FROM EditCommit";
  ASSERT_EQ(QueryDatabaseFileInt64(db_path, "SELECT count(*) FROM PipelineRoot"), 1);
  const auto root_ids      = QueryDatabaseFileText(db_path, kRootIdsSql);
  const auto root_bytes    = QueryDatabaseFileText(db_path, kRootBytesSql);
  const auto commit_hashes = QueryDatabaseFileText(db_path, kCommitHashesSql);
  ASSERT_FALSE(root_ids.empty());
  ASSERT_FALSE(root_bytes.empty());
  ASSERT_FALSE(commit_hashes.empty());
  ASSERT_EQ(nlohmann::json::parse(root_bytes).dump(), root_bytes);

  {
    ProjectService      project(db_path, meta_path);
    PipelineMgmtService pipelines(project.GetStorage());
    const auto          committed = pipelines.AcquireCommittedSnapshot(element_id);
    ASSERT_NE(committed, nullptr);
    EXPECT_EQ(committed->Document().ToJson(), expected.at("committed_document"));
    project.SaveProject(meta_path);
  }
  {
    ProjectService      reopened(db_path, meta_path);
    PipelineMgmtService pipelines(reopened.GetStorage());
    const auto          committed = pipelines.AcquireCommittedSnapshot(element_id);
    ASSERT_NE(committed, nullptr);
    EXPECT_EQ(committed->Document().ToJson(), expected.at("committed_document"));
  }
  EXPECT_EQ(QueryDatabaseFileText(db_path, kRootIdsSql), root_ids);
  EXPECT_EQ(QueryDatabaseFileText(db_path, kRootBytesSql), root_bytes);
  EXPECT_EQ(QueryDatabaseFileText(db_path, kCommitHashesSql), commit_hashes);
}

// #769: a 0.10.0 project opens, gains the library mark columns with empty marks, keeps its root
// ids, stores marks, and saves with the current project metadata revision.
TEST(ProjectCompatibilityTest, Version010ProjectGainsLibraryMarksAndKeepsRootIds) {
  const test::TestTempDirectory temp_dir;
  TimeProvider::Refresh();
  nlohmann::json expected;
  {
    std::ifstream in(CompatDir() / "raw_project_abdb000c8.json", std::ios::binary);
    ASSERT_TRUE(in.is_open());
    expected = nlohmann::json::parse(in);
  }
  const auto      workspace = temp_dir.Path() / "alcedo_project_compat_marks";
  std::error_code ec;
  std::filesystem::remove_all(workspace, ec);
  std::filesystem::path db_path;
  std::filesystem::path meta_path;
  QString               error;
  ASSERT_TRUE(project_pack::UnpackProjectToWorkspace(CompatDir() / "raw_project_abdb000c8.alcd",
                                                     workspace, QStringLiteral("Compat"), &db_path,
                                                     &meta_path, &error))
      << error.toStdString();
  ASSERT_EQ(ReadProjectFileVersion(meta_path), "0.10.0");
  ASSERT_EQ(QueryDatabaseFileInt64(db_path, kImageMarkColumnCountSql), 0)
      << "the fixture must predate the library mark columns";
  const auto root_ids       = QueryDatabaseFileText(db_path, kRootIdsSql);
  const auto edit_state_ids = QueryDatabaseFileText(db_path, kEditStateRootIdsSql);
  ASSERT_FALSE(root_ids.empty());

  const auto image_id = expected.at("image_id").get<image_id_t>();
  {
    ProjectService project(db_path, meta_path);
    EXPECT_EQ(ReadProjectFileVersion(meta_path), kProjectFileVersion);
    auto           image_pool = project.GetImagePoolService();
    EXPECT_EQ(image_pool->Read<int>(image_id,
                                    [](const std::shared_ptr<Image>& image) {
                                      return static_cast<int>(image->color_labels_);
                                    }),
              0);
    EXPECT_FALSE(image_pool->Read<bool>(
        image_id, [](const std::shared_ptr<Image>& image) { return image->delete_mark_; }));

    image_pool->Write_NoSync<void>(image_id, [](const std::shared_ptr<Image>& image) {
      image->SetColorLabel(ColorLabel::kGreen, true);
      image->SetColorLabel(ColorLabel::kGray, true);
      image->SetDeleteMark(true);
    });
    EXPECT_TRUE(image_pool->SyncWithStorage().failed_images_.empty());
    project.SaveProject(meta_path);
  }

  EXPECT_EQ(ReadProjectFileVersion(meta_path), kProjectFileVersion);
  EXPECT_EQ(QueryDatabaseFileInt64(db_path, "SELECT COUNT(*) FROM PhotoStack"), 0);
  EXPECT_EQ(QueryDatabaseFileInt64(db_path, "SELECT COUNT(*) FROM PhotoStackMember"), 0);
  EXPECT_EQ(QueryDatabaseFileInt64(db_path, kImageMarkColumnCountSql), 2);
  EXPECT_EQ(QueryDatabaseFileInt64(db_path, kMountedElementCountSql), 0);
  EXPECT_EQ(QueryDatabaseFileInt64(
                db_path, "SELECT color_labels FROM Image WHERE id = " + std::to_string(image_id)),
            ColorLabelBit(ColorLabel::kGreen) | ColorLabelBit(ColorLabel::kGray));
  EXPECT_EQ(QueryDatabaseFileInt64(db_path, "SELECT CAST(delete_mark AS BIGINT) FROM Image WHERE "
                                            "id = " + std::to_string(image_id)),
            1);
  EXPECT_EQ(QueryDatabaseFileText(db_path, kRootIdsSql), root_ids);
  EXPECT_EQ(QueryDatabaseFileText(db_path, kEditStateRootIdsSql), edit_state_ids);

  // The saved project opens again with the marks.
  {
    ProjectService project(db_path, meta_path);
    EXPECT_EQ(project.GetImagePoolService()->Read<int>(
                  image_id,
                  [](const std::shared_ptr<Image>& image) {
                    return static_cast<int>(image->color_labels_);
                  }),
              ColorLabelBit(ColorLabel::kGreen) | ColorLabelBit(ColorLabel::kGray));
    EXPECT_TRUE(project.GetImagePoolService()->Read<bool>(
        image_id, [](const std::shared_ptr<Image>& image) { return image->delete_mark_; }));
    test::ExpectStorageInvariants(*project.GetStorage());
  }
  std::filesystem::remove_all(workspace, ec);
}

TEST(ProjectCompatibilityTest, StackMetadataIsRejectedByTheVersion012Reader) {
  EXPECT_TRUE(test::version_012::ProjectVersionIsSupported("0.10.0"));
  EXPECT_TRUE(test::version_012::ProjectVersionIsSupported("0.11.0"));
  EXPECT_TRUE(test::version_012::ProjectVersionIsSupported("0.12.0"));
  EXPECT_FALSE(test::version_012::ProjectVersionIsSupported("0.13.0"));
  EXPECT_FALSE(test::version_012::ProjectVersionIsSupported("0.16.0"));
  EXPECT_FALSE(test::version_012::ProjectVersionIsSupported(kProjectFileVersion));
  EXPECT_EQ(kPackedProjectFormatVersion, 7);
  EXPECT_EQ(kCropRotateDocumentFormatVersion, 7);
  EXPECT_EQ(kImageEditSchemaVersion, 5);
  EXPECT_EQ(kCommitFormatVersion, 5);
  EXPECT_EQ(kChainFormatVersion, 5);
  EXPECT_EQ(kRootStateFormatVersion, 5);
  EXPECT_EQ(kCheckpointStateFormatVersion, 5);
  EXPECT_EQ(kMiniGitJournalRecordFormatVersion, 7);
  EXPECT_EQ(kAdjustmentTransferSchema, "alcedo.adjustment_transfer.v7");
}

/// The DRT params of the node `drt` of @p document JSON.
auto DrtParamsOf(const nlohmann::json& document) -> nlohmann::json {
  for (const auto& node : document.at("nodes")) {
    if (node.at("id") == "drt") return node.at("params");
  }
  ADD_FAILURE() << "the document has no node drt";
  return {};
}

/// Unpack the 0.3.8 fixture to @p workspace and point its image at the CI RAW file.
void UnpackVersion038Project(const std::filesystem::path& workspace, std::filesystem::path* db_path,
                             std::filesystem::path* meta_path) {
  std::error_code ec;
  std::filesystem::remove_all(workspace, ec);
  QString error;
  ASSERT_TRUE(project_pack::UnpackProjectToWorkspace(
      CompatDir() / "raw_project_0_3_8_open_drt.alcd", workspace, QStringLiteral("Compat"), db_path,
      meta_path, &error))
      << error.toStdString();
  RewriteImagePath(*db_path, std::filesystem::path(TEST_IMG_PATH) / "ci_rawfiles" /
                                 "tag @ryanbreitkreutz - free raws from @signatureeditsco "
                                 "-_DSC0135.ARW");
}

constexpr sl_element_id_t kVersion038ElementId = 1;

// ALDRT plan, section 2.3: the root of a 0.3.8 document (method `open_drt`) decodes with full
// validation, its root id is the stored one, and it reads as ALDRT with its stored OpenDRT object.
TEST(ProjectCompatibilityTest, StoredOpenDrtRootDecodesAsAldrtAndKeepsItsRootId) {
  const test::TestTempDirectory temp_dir;
  TimeProvider::Refresh();
  std::filesystem::path db_path;
  std::filesystem::path meta_path;
  UnpackVersion038Project(temp_dir.Path() / "alcedo_project_compat_038", &db_path, &meta_path);
  const auto root_ids = QueryDatabaseFileText(db_path, kRootIdsSql);
  const auto stored_root_id =
      QueryDatabaseFileText(db_path, "SELECT root_id FROM ImageEditState WHERE element_id = " +
                                         std::to_string(kVersion038ElementId));
  ASSERT_FALSE(stored_root_id.empty());
  {
    ProjectService project(db_path, meta_path);
    auto guard = StorageTestAccess::GetDatabase(*project.GetStorage()).GetConnectionGuard();
    auto lock  = guard.Lock();
    CommitGraphStore store(guard.conn_);
    const auto       loaded = store.LoadGraph(kVersion038ElementId);
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->GetRootId().ToString(), stored_root_id);
    const auto encoded =
        store.GetRootSerializedPipelineState(kVersion038ElementId, loaded->GetRootId());
    ASSERT_TRUE(encoded.has_value());
    const auto root = TryDecodeRootState(*encoded, kVersion038ElementId, loaded->GetRootId());
    ASSERT_TRUE(root.has_value()) << "the root does not serialize to its stored bytes";
    const auto drt = root->document.Drt()->Params().Params();
    EXPECT_EQ(drt.method, DrtMethod::Aldrt);
    ASSERT_TRUE(drt.stored_open_drt_json.has_value());
    EXPECT_EQ(drt.stored_open_drt_json->at("look_preset"), "standard");
    EXPECT_EQ(DrtParamsOf(root->document.ToJson()).at("method"), "open_drt");
    // The five history rows of field odt.
    EXPECT_EQ(loaded->CommitCount(), 5u);
  }
  {
    ProjectService project(db_path, meta_path);
    project.SaveProject(meta_path);
  }
  EXPECT_EQ(QueryDatabaseFileText(db_path, kRootIdsSql), root_ids);
}

// The committed head of the 0.3.8 document reads as ALDRT with the stored encoding and
// preserves the OpenDRT parameters on serialization.
TEST(ProjectCompatibilityTest, StoredOpenDrtDocumentKeepsEncodingSpaceEotfAndPeak) {
  const test::TestTempDirectory temp_dir;
  TimeProvider::Refresh();
  std::filesystem::path db_path;
  std::filesystem::path meta_path;
  UnpackVersion038Project(temp_dir.Path() / "alcedo_project_compat_038_head", &db_path, &meta_path);
  ProjectService      project(db_path, meta_path);
  PipelineMgmtService pipelines(project.GetStorage());
  const auto          snapshot = pipelines.AcquireCommittedSnapshot(kVersion038ElementId);
  ASSERT_NE(snapshot, nullptr);
  const auto drt = snapshot->Document().Drt()->Params().Params();
  EXPECT_EQ(drt.method, DrtMethod::Aldrt);
  EXPECT_EQ(drt.encoding_space, DrtColorSpace::Rec2020);
  EXPECT_EQ(drt.encoding_eotf, DrtEotf::St2084);
  EXPECT_FLOAT_EQ(drt.peak_luminance, 1000.0f);
  EXPECT_EQ(drt.aldrt, AldrtStoredDefaults());
  ASSERT_TRUE(drt.stored_open_drt_json.has_value());
  EXPECT_EQ(drt.stored_open_drt_json->at("look_preset"), "arriba");
  EXPECT_EQ(drt.stored_open_drt_json->at("tonescale_preset"), "custom");
  const auto params = DrtParamsOf(snapshot->Document().ToJson());
  EXPECT_EQ(params.at("method"), "open_drt");
  EXPECT_EQ(params.at("encoding_eotf"), "st2084");
}

#ifdef HAVE_VULKAN
TEST(ProjectCompatibilityTest, MigratedOpenDrtRendersFinitePqPixelsOnVulkan) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "ci_rawfiles" /
                        "tag @ryanbreitkreutz - free raws from @signatureeditsco -_DSC0135.ARW";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "CI RAW fixture is missing (Git LFS): " << raw_path.string();
  }
  const test::TestTempDirectory temp_dir;
  TimeProvider::Refresh();
  std::filesystem::path db_path;
  std::filesystem::path meta_path;
  ASSERT_NO_FATAL_FAILURE(UnpackVersion038Project(
      temp_dir.Path() / "alcedo_project_compat_038_vulkan", &db_path, &meta_path));
  ProjectService       project(db_path, meta_path);
  PipelineMgmtService  pipelines(project.GetStorage());
  constexpr image_id_t kImageId = 1;
  ExpectVulkanDisplayPixels(test::RenderCommittedElement(pipelines, *project.GetImagePoolService(),
                                                         kVersion038ElementId, kImageId));
}
#endif

#ifdef HAVE_VULKAN
TEST(ProjectCompatibilityTest, StoredOpenDrtRootRendersItsCropOnVulkan) {
  constexpr int  kWidth  = 64;
  constexpr int  kHeight = 48;
  const cv::Rect crop{kWidth / 4, kHeight / 4, kWidth / 2, kHeight / 2};
  cv::Mat        raster(kHeight, kWidth, CV_8UC3);
  for (int y = 0; y < raster.rows; ++y) {
    auto* row = raster.ptr<cv::Vec3b>(y);
    for (int x = 0; x < raster.cols; ++x) {
      const auto level = static_cast<std::uint8_t>(20 + 2 * x + y);
      row[x]           = cv::Vec3b{level, level, level};
    }
  }
  std::vector<std::uint8_t> png;
  ASSERT_TRUE(cv::imencode(".png", raster, png));
  const auto color =
      ResolveRasterColorDescription(std::as_bytes(std::span{png}), RasterFileKind::Png);
  auto document = CreateDefaultRasterPipelineDocument(color);
  document.Drt()->Params().LoadJson(test::DefaultOpenDrtParamsOfBeforeJson());
  document.Geometry().SetCropRect({0.25f, 0.25f, 0.5f, 0.5f});

  constexpr sl_element_id_t kElementId = 1;
  const auto                root_id    = ComputeRootId(kElementId, document, std::nullopt);
  const auto                encoded = EncodePipelineRootState(kElementId, document, std::nullopt);
  EXPECT_EQ(DrtParamsOf(encoded.at("pipeline_document")).at("method"), "open_drt");
  const auto stored   = encoded.dump();
  const auto restored = DecodePipelineRootState(nlohmann::json::parse(stored), root_id);
  ASSERT_EQ(restored.document.Drt()->Params().Params().method, DrtMethod::Aldrt);
  EXPECT_EQ(EncodePipelineRootState(kElementId, restored.document, std::nullopt).dump(), stored);

  const auto committed = PipelineGraphSnapshot::Committed(restored.document.Freeze(), kElementId,
                                                          PipelineLineageId::Next(), std::nullopt,
                                                          ComputeRootChainHash(root_id));
  const auto input     = std::make_shared<ImageBuffer>(std::move(png));
  const auto executor  = test::MakeDefaultDocumentRenderExecutor(ExecutorRole::Batch);
  PipelineApplyRequest request;
  request.role                         = ExecutorRole::Batch;
  request.decode_res                   = DecodeRes::FULL;
  request.geometry.resolution.max_edge = 0;
  request.geometry.resolution.quality  = RenderQuality::Export;
  request.require_host_output          = true;

  const auto cropped                   = executor->ApplyImage(*committed, input, request);
  request.geometry.document_geometry   = DocumentGeometryUse::ReferenceSource;
  const auto full                      = executor->ApplyImage(*committed, input, request);
  ASSERT_NE(cropped.pixels, nullptr);
  ASSERT_NE(full.pixels, nullptr);
  ASSERT_TRUE(cropped.pixels->cpu_data_valid_);
  ASSERT_TRUE(full.pixels->cpu_data_valid_);
  const auto& cropped_pixels = cropped.pixels->GetCPUData();
  const auto& full_pixels    = full.pixels->GetCPUData();
  ASSERT_EQ(cropped_pixels.size(), crop.size());
  ASSERT_EQ(full_pixels.size(), cv::Size(kWidth, kHeight));
  ASSERT_EQ(cropped_pixels.type(), CV_32FC4);
  ASSERT_EQ(full_pixels.type(), CV_32FC4);
  EXPECT_TRUE(cv::checkRange(cropped_pixels, true, nullptr, 0.0, 1.001));
  EXPECT_TRUE(cv::checkRange(full_pixels, true, nullptr, 0.0, 1.001));
  EXPECT_LT(cropped_pixels.at<cv::Vec4f>(0, 0)[0],
            cropped_pixels.at<cv::Vec4f>(crop.height - 1, crop.width - 1)[0]);
  EXPECT_LE(cv::norm(cropped_pixels, full_pixels(crop), cv::NORM_INF), 1e-3);
}
#endif

/// Element ids of the comma-separated text of kElementIdsSql.
auto ParseElementIds(const std::string& text) -> std::vector<sl_element_id_t> {
  std::vector<sl_element_id_t> ids;
  std::size_t                  begin = 0;
  while (begin < text.size()) {
    const auto end = std::min(text.find(',', begin), text.size());
    ids.push_back(static_cast<sl_element_id_t>(std::stoul(text.substr(begin, end - begin))));
    begin = end + 1;
  }
  return ids;
}

constexpr const char* kElementIdsSql =
    "SELECT string_agg(CAST(id AS VARCHAR), ',' ORDER BY id) FROM Element;";

// #983 (Mounted Folder Plan, MF1): a 0.11.0 project opens, gains Element.mount_id with NULL for
// each element and the empty mount tables, keeps the edit history root id of its image and its
// library marks, and saves with the current metadata version. tests/resources/compat/raw_project_016c3535b.alcd was
// written by build 016c3535b (project file 0.11.0): it opened raw_project_abdb000c8.alcd, set the
// Green label on image 1, saved, and packed the project.
TEST(ProjectCompatibilityTest, Version011ProjectGainsMountColumnAndKeepsRootIds) {
  const test::TestTempDirectory temp_dir;
  TimeProvider::Refresh();
  nlohmann::json expected;
  {
    std::ifstream in(CompatDir() / "raw_project_abdb000c8.json", std::ios::binary);
    ASSERT_TRUE(in.is_open());
    expected = nlohmann::json::parse(in);
  }
  const auto      workspace = temp_dir.Path() / "alcedo_project_compat_mount";
  std::error_code ec;
  std::filesystem::remove_all(workspace, ec);
  std::filesystem::path db_path;
  std::filesystem::path meta_path;
  QString               error;
  ASSERT_TRUE(project_pack::UnpackProjectToWorkspace(CompatDir() / "raw_project_016c3535b.alcd",
                                                     workspace, QStringLiteral("Compat"), &db_path,
                                                     &meta_path, &error))
      << error.toStdString();
  ASSERT_EQ(ReadProjectFileVersion(meta_path), "0.11.0");
  ASSERT_EQ(QueryDatabaseFileInt64(db_path, kMountColumnCountSql), 0)
      << "the fixture must predate the mount id column";
  ASSERT_EQ(QueryDatabaseFileInt64(db_path, kMountTableCountSql), 0)
      << "the fixture must predate the mount tables";
  ASSERT_EQ(QueryDatabaseFileInt64(db_path, kImageMarkColumnCountSql), 2)
      << "a 0.11.0 project has the library mark columns";
  const auto root_ids       = QueryDatabaseFileText(db_path, kRootIdsSql);
  const auto edit_state_ids = QueryDatabaseFileText(db_path, kEditStateRootIdsSql);
  const auto element_ids    = ParseElementIds(QueryDatabaseFileText(db_path, kElementIdsSql));
  ASSERT_FALSE(root_ids.empty());
  ASSERT_GE(element_ids.size(), 2u) << "the fixture holds the library root and one file";

  const auto element_id = expected.at("element_id").get<sl_element_id_t>();
  const auto image_id   = expected.at("image_id").get<image_id_t>();
  const auto stored_root_id =
      QueryDatabaseFileText(db_path, "SELECT root_id FROM ImageEditState WHERE element_id = " +
                                         std::to_string(element_id));
  {
    ProjectService project(db_path, meta_path);
    auto&          elements = project.GetStorage()->GetElementStore();
    for (const auto id : element_ids) {
      EXPECT_EQ(elements.GetElementById(id)->mount_id_, std::nullopt) << "element " << id;
    }
    EXPECT_TRUE(project.GetStorage()->GetMountStore().ReadMountRoots().empty());
    EXPECT_EQ(project.GetStorage()->GetMountStore().ReadSourceFile(element_id), std::nullopt);
    EXPECT_EQ(project.GetImagePoolService()->Read<int>(
                  image_id,
                  [](const std::shared_ptr<Image>& image) {
                    return static_cast<int>(image->color_labels_);
                  }),
              ColorLabelBit(ColorLabel::kGreen));

    // The history loads with full validation, and its root id is the stored one.
    auto guard = StorageTestAccess::GetDatabase(*project.GetStorage()).GetConnectionGuard();
    auto lock  = guard.Lock();
    CommitGraphStore store(guard.conn_);
    const auto       loaded = store.LoadGraph(element_id);
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->GetRootId().ToString(), stored_root_id);
    EXPECT_TRUE(store.GetRootSerializedPipelineState(element_id, loaded->GetRootId()).has_value());
  }
  {
    ProjectService project(db_path, meta_path);
    project.SaveProject(meta_path);
  }

  EXPECT_EQ(ReadProjectFileVersion(meta_path), kProjectFileVersion);
  EXPECT_EQ(QueryDatabaseFileInt64(db_path, kMountColumnCountSql), 1);
  EXPECT_EQ(QueryDatabaseFileInt64(db_path, kMountTableCountSql), 2);
  EXPECT_EQ(QueryDatabaseFileInt64(db_path, kMountedElementCountSql), 0);
  EXPECT_EQ(QueryDatabaseFileText(db_path, kRootIdsSql), root_ids);
  EXPECT_EQ(QueryDatabaseFileText(db_path, kEditStateRootIdsSql), edit_state_ids);

  // The saved project opens again.
  {
    ProjectService project(db_path, meta_path);
    EXPECT_EQ(project.GetStorage()->GetElementStore().GetElementById(element_id)->mount_id_,
              std::nullopt);
    test::ExpectStorageInvariants(*project.GetStorage());
  }
  std::filesystem::remove_all(workspace, ec);
}
}  // namespace
}  // namespace alcedo
