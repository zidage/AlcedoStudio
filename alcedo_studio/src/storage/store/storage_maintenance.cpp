//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "storage/store/storage_maintenance.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "storage/mapper/duckorm/duckdb_expr.hpp"
#include "storage/mapper/duckorm/duckdb_orm.hpp"
#include "storage/mapper/duckorm/duckdb_statement.hpp"
#include "storage/store/duckdb_extension.hpp"
#include "utils/string/convert.hpp"

namespace alcedo {
namespace {

namespace expr = duckorm::expr;

/// The tables of the diagnostics summary and their key columns, in the order of the summary.
struct SummaryTable {
  const char* name;
  const char* key_column;  ///< nullptr when the table has no single key column
};

constexpr SummaryTable kSummaryTables[] = {
    {"Sleeve", "id"},
    {"Image", "id"},
    {"SleeveRoot", "id"},
    {"Element", "id"},
    {"FolderContent", nullptr},
    {"FileImage", "file_id"},
    {"PhotoStack", "stack_id"},
    {"PhotoStackMember", "file_id"},
    {"ComboFolder", "combo_id"},
    {"Filter", "combo_id"},
    {"VersionRef", "version_id"},
    {"EditCommit", "commit_hash"},
    {"ImageEditState", "element_id"},
    {"PipelineParam", "file_id"},
    {"SemanticModel", nullptr},
    {"SemanticImageEmbedding", "file_id"},
    {"SemanticImageEmbedding768", "file_id"},
    {"SemanticImageLabel", "file_id"},
    {"SemanticLabelQuery", nullptr},
    {"SemanticLabelPrototype", nullptr},
    {"SemanticLabelPrototype768", nullptr},
};

/// Row count and key range of one summary table (ReadDataSummary).
struct TableSummaryRow {
  int64_t                rows = 0;
  std::optional<int64_t> min_key;
  std::optional<int64_t> max_key;

  using Columns = duckorm::RowColumns<&TableSummaryRow::rows, &TableSummaryRow::min_key,
                                      &TableSummaryRow::max_key>;
};

/// A table and one of its columns that holds an id (ReadLargestStoredIds).
struct IdColumn {
  const char* table;
  const char* column;
};

constexpr IdColumn kElementIdColumns[] = {
    {"Element", "id"},
    {"FolderContent", "folder_id"},
    {"FolderContent", "element_id"},
    {"FileImage", "file_id"},
    {"ComboFolder", "folder_id"},
    {"PipelineParam", "file_id"},
    {"VersionRef", "element_id"},
    {"ImageEditState", "element_id"},
    {"PipelineRoot", "element_id"},
    {"MountRoot", "root_folder_id"},
    {"SourceFile", "element_id"},
    {"SemanticImageEmbedding", "file_id"},
    {"SemanticImageEmbedding768", "file_id"},
    {"SemanticImageLabel", "file_id"},
    {"AiImageUnderstanding", "file_id"},
    {"AiImageFtsDocument", "file_id"},
    {"AiImageSearchText", "file_id"},
    {"AiImageRating", "file_id"},
};

constexpr IdColumn kImageIdColumns[] = {
    {"Image", "id"},
    {"FileImage", "image_id"},
    {"SemanticImageEmbedding", "image_id"},
    {"SemanticImageEmbedding768", "image_id"},
};

struct StoredIdBoundsRow {
  int64_t element_id = 0;
  int64_t image_id   = 0;

  using Columns = duckorm::RowColumns<&StoredIdBoundsRow::element_id, &StoredIdBoundsRow::image_id>;
};

/// One HNSW index of the database (DropHnswIndexesOfOlderProject).
struct HnswIndexRow {
  std::string schema_name;
  std::string index_name;

  using Columns = duckorm::RowColumns<&HnswIndexRow::schema_name, &HnswIndexRow::index_name>;
};

constexpr std::string_view kHnswIndexCondition =
    "WHERE lower(COALESCE(sql, '')) LIKE '%using hnsw%'";

auto QuoteIdentifier(std::string_view name) -> std::string {
  std::string quoted = "\"";
  for (const char ch : name) {
    if (ch == '"') {
      quoted.push_back('"');
    }
    quoted.push_back(ch);
  }
  quoted.push_back('"');
  return quoted;
}

/// MIN or MAX of @p column as BIGINT. The summary of earlier releases read the cell with
/// duckdb_value_int64, which gives 0 for a text that is not a number and NULL only for a NULL
/// cell; this expression gives the same values.
auto KeyBoundExpression(std::string_view aggregate, std::string_view column) -> std::string {
  const auto bound = std::format("{}({})", aggregate, QuoteIdentifier(column));
  return std::format(
      "CASE WHEN {0} IS NULL THEN NULL ELSE COALESCE(TRY_CAST({0} AS BIGINT), 0) END", bound);
}

/// GREATEST over the MAX of each column, 0 for a column without a value.
template <std::size_t N>
auto LargestIdExpression(const IdColumn (&columns)[N]) -> std::string {
  std::string expression = "GREATEST(";
  for (std::size_t index = 0; index < N; ++index) {
    if (index > 0) {
      expression += ", ";
    }
    expression +=
        std::format("COALESCE((SELECT MAX({}) FROM {}), 0)", QuoteIdentifier(columns[index].column),
                    QuoteIdentifier(columns[index].table));
  }
  expression += ")::BIGINT";
  return expression;
}

/// Run @p sql without binds. Throws std::runtime_error that names @p step.
void RunStep(duckdb_connection& conn, std::string_view sql, std::string_view step) {
  try {
    duckorm::execute(conn, expr::raw(sql));
  } catch (const std::exception& e) {
    throw std::runtime_error(std::format("DuckDB {} failed: {}", step, e.what()));
  }
}

auto HasHnswIndex(duckdb_connection& conn) -> bool {
  try {
    const auto count = duckorm::scalar<int64_t>(
        conn,
        expr::raw(std::format("SELECT COUNT(*) FROM duckdb_indexes() {}", kHnswIndexCondition)));
    return count.value_or(0) > 0;
  } catch (const std::exception& e) {
    throw std::runtime_error(std::format("DuckDB query HNSW indexes failed: {}", e.what()));
  }
}

/// Load the packaged vss extension, which DuckDB needs to bind or drop an existing HNSW index.
void LoadVssExtension(duckdb_connection& conn) {
  std::string load_error;
  if (!LoadPackagedDuckDbExtension(conn, "vss", &load_error)) {
    throw std::runtime_error("DuckDB requires the VSS extension for existing HNSW indexes.\n" +
                             load_error);
  }
}

/// Read a required text value and name the query in the error returned to the save caller.
auto ReadRequiredText(duckdb_connection& conn, std::string_view sql, std::string_view name)
    -> std::string {
  std::optional<std::string> value;
  try {
    value = duckorm::select_string(conn, expr::raw(sql));
  } catch (const std::exception& e) {
    throw std::runtime_error(std::format("DuckDB query {} failed: {}", name, e.what()));
  }
  if (!value.has_value() || value->empty()) {
    throw std::runtime_error(std::format("DuckDB query {} returned no value.", name));
  }
  return *value;
}

}  // namespace

StorageMaintenance::StorageMaintenance(Database& database) : database_(database) {}

auto StorageMaintenance::ReadSnapshotDataSummary(const std::filesystem::path& snapshot_path)
    -> std::vector<StorageTableSummary> {
  Database snapshot(snapshot_path, Database::Access::kReadOnly);
  return StorageMaintenance(snapshot).ReadDataSummary();
}

auto StorageMaintenance::ReadDataSummary() -> std::vector<StorageTableSummary> {
  auto                             guard = database_.GetConnectionGuard();
  auto                             lock  = guard.Lock();

  std::vector<StorageTableSummary> summary;
  for (const auto& table : kSummaryTables) {
    std::string bounds = "NULL::BIGINT, NULL::BIGINT";
    if (table.key_column != nullptr) {
      bounds = std::format("{}, {}", KeyBoundExpression("MIN", table.key_column),
                           KeyBoundExpression("MAX", table.key_column));
    }
    std::optional<TableSummaryRow> row;
    try {
      row = duckorm::query_one<TableSummaryRow>(
          guard.conn_, expr::raw(std::format("SELECT COUNT(*), {} FROM {}", bounds,
                                             QuoteIdentifier(table.name))));
    } catch (const std::exception&) {
      // The table does not exist in this database (an older project): it has no entry.
      continue;
    }
    if (!row.has_value()) {
      continue;
    }
    summary.push_back(StorageTableSummary{
        .table = table.name, .rows = row->rows, .min_key = row->min_key, .max_key = row->max_key});
  }
  return summary;
}

auto StorageMaintenance::ReadLargestStoredIds() -> StoredIdBounds {
  auto                             guard = database_.GetConnectionGuard();
  auto                             lock  = guard.Lock();

  std::optional<StoredIdBoundsRow> row;
  try {
    row = duckorm::query_one<StoredIdBoundsRow>(
        guard.conn_, expr::raw(std::format("SELECT {}, {};", LargestIdExpression(kElementIdColumns),
                                           LargestIdExpression(kImageIdColumns))));
  } catch (const std::exception& e) {
    throw std::runtime_error(
        std::format("DuckDB read of the largest stored ids failed: {}", e.what()));
  }
  if (!row.has_value()) {
    throw std::runtime_error("DuckDB read of the largest stored ids returned no row.");
  }
  return StoredIdBounds{.element_id = row->element_id, .image_id = row->image_id};
}

void StorageMaintenance::DropHnswIndexesOfOlderProject() {
  auto guard = database_.GetConnectionGuard();
  auto lock  = guard.Lock();
  if (!HasHnswIndex(guard.conn_)) {
    return;
  }
  LoadVssExtension(guard.conn_);

  std::vector<HnswIndexRow> indexes;
  try {
    indexes = duckorm::query<HnswIndexRow>(
        guard.conn_,
        expr::raw(std::format("SELECT schema_name, index_name FROM duckdb_indexes() {} "
                              "ORDER BY schema_name, index_name;",
                              kHnswIndexCondition)));
  } catch (const std::exception& e) {
    throw std::runtime_error(std::format("DuckDB query HNSW indexes failed: {}", e.what()));
  }
  for (const auto& index : indexes) {
    RunStep(guard.conn_,
            std::format("DROP INDEX IF EXISTS {}.{};", QuoteIdentifier(index.schema_name),
                        QuoteIdentifier(index.index_name)),
            "drop HNSW index");
  }
}

void StorageMaintenance::Checkpoint() {
  auto guard = database_.GetConnectionGuard();
  auto lock  = guard.Lock();
  duckorm::execute(guard.conn_, expr::raw("CHECKPOINT"));
}

void StorageMaintenance::WriteSnapshot(const std::filesystem::path& snapshot_path) {
  auto guard = database_.GetConnectionGuard();
  auto lock  = guard.Lock();

  if (HasHnswIndex(guard.conn_)) {
    LoadVssExtension(guard.conn_);
  }
  const auto path_literal   = expr::escape_string(conv::ToBytes(snapshot_path.generic_wstring()));
  const auto source_catalog = QuoteIdentifier(
      ReadRequiredText(guard.conn_, "SELECT current_catalog();", "current catalog"));

  RunStep(guard.conn_, "CHECKPOINT;", "checkpoint");
  const auto previous_compression = ReadRequiredText(
      guard.conn_, "SELECT current_setting('force_compression');", "compression setting");
  const auto restore_compression =
      std::format("SET force_compression = '{}';", expr::escape_string(previous_compression));
  RunStep(guard.conn_,
          std::format("ATTACH '{}' AS pack_snapshot (STORAGE_VERSION 'v1.5.0');", path_literal),
          "attach snapshot");

  // force_compression applies to all connections on this database. Restore it under the same
  // lock even when the copy fails. A detach can flush the destination, so attempt it first.
  std::string failure;
  const auto  run_and_report_failure = [&failure](const auto& step) {
    try {
      step();
    } catch (const std::exception& error) {
      if (!failure.empty()) {
        failure += '\n';
      }
      failure += error.what();
    }
  };
  run_and_report_failure([&] {
    RunStep(guard.conn_, "SET force_compression = 'zstd';", "select Zstandard compression");
    RunStep(guard.conn_, std::format("COPY FROM DATABASE {} TO pack_snapshot;", source_catalog),
            "copy database");
    RunStep(guard.conn_, "CHECKPOINT pack_snapshot;", "checkpoint snapshot");
  });
  run_and_report_failure([&] { RunStep(guard.conn_, "DETACH pack_snapshot;", "detach snapshot"); });
  run_and_report_failure(
      [&] { RunStep(guard.conn_, restore_compression, "restore compression setting"); });
  if (!failure.empty()) {
    throw std::runtime_error(failure);
  }
}

}  // namespace alcedo
