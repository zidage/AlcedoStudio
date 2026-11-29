//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "storage/store/database.hpp"

#include <duckdb.h>
#include <utf8.h>

#include <filesystem>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

#include "storage/mapper/duckorm/duckdb_expr.hpp"
#include "storage/mapper/duckorm/duckdb_orm.hpp"
#include "storage/store/semantic/semantic_label_config.hpp"
#include "utf8/checked.h"
#include "utils/string/convert.hpp"

namespace alcedo {
namespace {
// Run a multi-statement DDL string (for example `ai_annotation_table_query`) and throw on the
// first failing statement. Both open paths run the CREATE ... IF NOT EXISTS strings, so an
// existing database gains new tables in place.
void RunDdl(duckdb_connection conn, const char* query) {
  duckorm::execute(conn, duckorm::expr::raw(query));
}
/// Replace the old Delete mark in its original column position before the mapper reads Image.
void MigratePhotoFlag(duckorm::Connection conn) {
  struct ImageFlagColumns {
    int64_t legacy  = 0;
    int64_t current = 0;
    using Columns   = duckorm::RowColumns<&ImageFlagColumns::legacy, &ImageFlagColumns::current>;
  };
  const auto columns =
      duckorm::query_one<ImageFlagColumns>(
          conn, duckorm::expr::raw("SELECT COUNT(*) FILTER (WHERE column_name = 'delete_mark'), "
                                   "COUNT(*) FILTER (WHERE column_name = 'photo_flag') "
                                   "FROM information_schema.columns WHERE table_name = 'Image'"))
          .value();
  if (columns.current != 0) {
    if (columns.legacy != 0) {
      throw std::runtime_error("Image contains both legacy Delete marks and photo flags");
    }
    return;
  }
  duckorm::Transaction transaction(conn);
  if (columns.legacy != 0) {
    RunDdl(conn,
           "ALTER TABLE Image ALTER COLUMN delete_mark DROP DEFAULT;"
           "ALTER TABLE Image ALTER COLUMN delete_mark SET DATA TYPE UTINYINT "
           "USING (CASE WHEN delete_mark THEN 2 ELSE 0 END);"
           "ALTER TABLE Image RENAME COLUMN delete_mark TO photo_flag;"
           "ALTER TABLE Image ALTER COLUMN photo_flag SET DEFAULT 0;"
           "ALTER TABLE Image ALTER COLUMN photo_flag SET NOT NULL;");
  } else {
    RunDdl(conn,
           "ALTER TABLE Image ADD COLUMN photo_flag UTINYINT DEFAULT 0;"
           "ALTER TABLE Image ALTER COLUMN photo_flag SET NOT NULL;");
  }
  transaction.commit();
}
}  // namespace

/**
 * @brief Construct a new Database::Database object
 *
 * @param db_path
 */
Database::Database(file_path_t& db_path)
    : db_lock_(std::make_shared<std::recursive_mutex>()), db_path_(db_path), initialized_(false) {
  if (std::filesystem::exists(db_path)) {
    initialized_ = true;
  }
  InitializeDB();
}

/**
 * @brief Destroy the Database::Database object
 *
 */
Database::~Database() { duckdb_close(&db_); }

/**
 * @brief Get a connection guard for the database.
 *
 * @return ConnectionGuard
 */
auto Database::GetConnectionGuard() -> ConnectionGuard {
  ConnectionGuard guard{{}, db_lock_};

  if (duckdb_connect(db_, &guard.conn_) != DuckDBSuccess) {
    throw std::runtime_error("DB cannot be connected");
  }

  return guard;
}

/**
 * @brief Initialize the database by creating necessary tables.
 *
 */
void Database::InitializeDB() {
  // SQL query to create the necessary tables

  std::string utf8_str = conv::ToBytes(db_path_.wstring());
  auto        state    = duckdb_open(utf8_str.c_str(), &db_);
  if (state != DuckDBSuccess) {
    throw std::runtime_error("DB cannot be opened or created");
  }

  auto guard   = GetConnectionGuard();
  auto db_lock = guard.Lock();
  if (!initialized_) {
    RunDdl(guard.conn_, init_table_query);
  }
  RunDdl(guard.conn_, image_marks_migration_query);
  MigratePhotoFlag(guard.conn_);
  RunDdl(guard.conn_, mount_schema_query);
  RunDdl(guard.conn_, semantic_table_query);
  RunDdl(guard.conn_, semantic_migration_query);
  RunDdl(guard.conn_, ai_annotation_table_query);
  RunDdl(guard.conn_, commit_graph_table_query);
  RunDdl(guard.conn_, mask_asset_table_query);
  PopulateSemanticLabelQueries(guard.conn_);
  initialized_ = true;
}

void Database::PopulateSemanticLabelQueries(duckdb_connection conn) {
  namespace expr = duckorm::expr;
  // One statement for all default rows of both languages: a prepared statement per row costs
  // a round trip each on every project open.
  auto statement = expr::raw(
      "INSERT OR REPLACE INTO SemanticLabelQuery (prompt_config_hash, label, query_text) VALUES ");
  bool       first_row            = true;
  const auto append_label_queries = [&statement, &first_row](SemanticLabelLanguage language) {
    const std::string prompt_hash = SemanticPromptConfigHashForLanguage(language);
    for (const auto& label_query : DefaultSemanticPhotographyLabelQueries(language)) {
      statement.append(expr::raw(first_row ? "(" : ", ("));
      statement.append(expr::param(prompt_hash));
      statement.append(expr::raw(", "));
      statement.append(expr::param(std::string(label_query.label)));
      statement.append(expr::raw(", "));
      statement.append(expr::param(std::string(label_query.query)));
      statement.append(expr::raw(")"));
      first_row = false;
    }
  };
  append_label_queries(SemanticLabelLanguage::kEnglish);
  append_label_queries(SemanticLabelLanguage::kChinese);
  if (first_row) {
    return;
  }
  duckorm::execute(conn, statement);
}

};  // namespace alcedo
