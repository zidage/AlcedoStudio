//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <duckdb.h>

#include <codecvt>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

#include "storage/store/store_types.hpp"
#include "type/type.hpp"
#include "utils/queue/queue.hpp"

namespace altraw {
class Database {
 private:
  duckdb_database                       db_;
  std::shared_ptr<std::recursive_mutex> db_lock_;

  file_path_t                           db_path_;

  bool                                  initialized_;

  constexpr static const char*          init_table_query =
      "CREATE TABLE Sleeve (id BIGINT PRIMARY KEY);"
      // Image search columns (file_stem ... exif_search_words) are written by ImageMapper from
      // the Image on every insert and update; see image_search_columns.hpp. Search, stats,
      // and the thumbnail filter read them instead of the metadata JSON.
      "CREATE TABLE Image (id BIGINT PRIMARY KEY, image_path TEXT, file_name TEXT, type INTEGER, "
      "metadata JSON,"
      "file_stem VARCHAR NOT NULL DEFAULT '',"
      "file_ext VARCHAR NOT NULL DEFAULT '',"
      "capture_at TIMESTAMP,"
      "capture_date DATE,"
      "camera_make VARCHAR NOT NULL DEFAULT '',"
      "camera_model VARCHAR NOT NULL DEFAULT '',"
      "lens VARCHAR NOT NULL DEFAULT '',"
      "iso INTEGER,"
      "focal_mm DOUBLE,"
      "aperture DOUBLE,"
      "rating INTEGER NOT NULL DEFAULT 0,"
      "pixel_count BIGINT,"
      "file_search_text VARCHAR NOT NULL DEFAULT '',"
      "exif_search_text VARCHAR NOT NULL DEFAULT '',"
      "exif_search_words VARCHAR NOT NULL DEFAULT '',"
      // Library marks (#768): color label code bits (bit k = ColorLabel k) and the Delete mark.
      // Last, in the order image_marks_migration_query appends them to older databases.
      "color_labels UTINYINT NOT NULL DEFAULT 0,"
      "delete_mark BOOLEAN NOT NULL DEFAULT FALSE);"
      "CREATE TABLE SleeveRoot (id BIGINT PRIMARY KEY);"
      // mount_id: the MountRoot.id of a mounted element, NULL for an ordinary element. Last, in
      // the order mount_schema_query appends it to older databases.
      "CREATE TABLE Element (id BIGINT PRIMARY KEY, type INTEGER, element_name TEXT, added_time "
      "TIMESTAMP, modified_time "
      "TIMESTAMP, "
      "ref_count BIGINT, mount_id BIGINT);"
      "CREATE TABLE FolderContent (folder_id BIGINT NOT NULL, element_id BIGINT NOT NULL, "
      "PRIMARY KEY(folder_id, element_id));"
      "CREATE INDEX idx_folder_content_folder ON FolderContent(folder_id);"
      "CREATE INDEX idx_folder_content_element ON FolderContent(element_id);"
      "CREATE TABLE FileImage (file_id BIGINT, image_id BIGINT);"
      "CREATE TABLE ComboFolder (combo_id BIGINT, folder_id BIGINT);"
      "CREATE TABLE Filter (combo_id BIGINT, type INTEGER, data JSON);"
      "CREATE TABLE PipelineParam(file_id BIGINT PRIMARY KEY, param_json JSON);"
      // Mini-Git commit graph: immutable commits, Version refs, and per-image edit state.
      "CREATE TABLE EditCommit ("
      "commit_hash VARCHAR PRIMARY KEY,"
      "root_id VARCHAR NOT NULL,"
      "first_parent_hash VARCHAR,"
      "second_parent_hash VARCHAR,"
      "created_at_ns UBIGINT NOT NULL,"
      "kind INTEGER NOT NULL,"
      "edit_payload JSON NOT NULL);"
      "CREATE INDEX idx_edit_commit_first_parent ON EditCommit(first_parent_hash);"
      "CREATE INDEX idx_edit_commit_second_parent ON EditCommit(second_parent_hash);"
      "CREATE INDEX idx_edit_commit_root ON EditCommit(root_id);"
      "CREATE TABLE VersionRef ("
      "version_id VARCHAR PRIMARY KEY,"
      "element_id BIGINT NOT NULL,"
      "display_name VARCHAR NOT NULL,"
      "head_commit_hash VARCHAR,"
      "created_at_unix BIGINT NOT NULL,"
      "updated_at_unix BIGINT NOT NULL);"
      "CREATE INDEX idx_version_ref_element ON VersionRef(element_id);"
      "CREATE TABLE ImageEditState ("
      "element_id BIGINT PRIMARY KEY,"
      "root_id VARCHAR NOT NULL,"
      "active_version_id VARCHAR NOT NULL,"
      "materialized_head_commit_hash VARCHAR,"
      "materialized_transaction_chain_hash VARCHAR NOT NULL,"
      "serialized_pipeline_state JSON,"
      "project_schema_version INTEGER NOT NULL);"
      "CREATE TABLE PipelineRoot ("
      "root_id VARCHAR PRIMARY KEY,"
      "element_id BIGINT UNIQUE NOT NULL,"
      "serialized_pipeline_state JSON NOT NULL);";

  // Project file 0.10.0 databases have no library mark columns (#768). ADD COLUMN appends them
  // after exif_search_words, the order of init_table_query, and fills every row with the
  // default. DuckDB adds no NOT NULL constraint to an existing table; ImageMapper always writes a
  // value.
  constexpr static const char* image_marks_migration_query =
      "ALTER TABLE Image ADD COLUMN IF NOT EXISTS color_labels UTINYINT DEFAULT 0;"
      "ALTER TABLE Image ADD COLUMN IF NOT EXISTS delete_mark BOOLEAN DEFAULT FALSE;";

  // Mounted folders (project file 0.12.0, Mounted Folder Plan MF1). Project file 0.10.0 and
  // 0.11.0 databases have no Element.mount_id column: ADD COLUMN appends it after ref_count, the
  // order of init_table_query, and every existing element reads NULL (an ordinary element).
  // MountRoot holds one row per mount; SourceFile holds the recorded source of a file element
  // (state 0 = present, 1 = missing; missing_since is set exactly for a missing file).
  // ElementStore removes the SourceFile row with its file element. Runs on every open.
  // MountRoot.volume_name (#1076) is the last read display name of the volume, NULL when the
  // volume has none. Project files written before it have no column: ADD COLUMN appends it after
  // last_scan_at, the order of the CREATE TABLE, and every existing mount reads NULL until its
  // next scan reaches the volume.
  constexpr static const char* mount_schema_query =
      "ALTER TABLE Element ADD COLUMN IF NOT EXISTS mount_id BIGINT;"
      "CREATE TABLE IF NOT EXISTS MountRoot ("
      "id BIGINT PRIMARY KEY,"
      "root_folder_id BIGINT NOT NULL,"
      "volume_identity VARCHAR,"
      "root_path TEXT NOT NULL,"
      "last_scan_at TIMESTAMP,"
      "volume_name VARCHAR);"
      "ALTER TABLE MountRoot ADD COLUMN IF NOT EXISTS volume_name VARCHAR;"
      "CREATE TABLE IF NOT EXISTS SourceFile ("
      "element_id BIGINT PRIMARY KEY,"
      "byte_size BIGINT NOT NULL,"
      "modified_ns BIGINT NOT NULL,"
      "fingerprint VARCHAR NOT NULL,"
      "fingerprint_version INTEGER NOT NULL,"
      "state UTINYINT NOT NULL,"
      "missing_since TIMESTAMP);"
      "CREATE TABLE IF NOT EXISTS SourceFileChanged (element_id BIGINT PRIMARY KEY);";

  constexpr static const char* semantic_table_query =
      "CREATE TABLE IF NOT EXISTS SemanticModel ("
      "model_key VARCHAR PRIMARY KEY,"
      "model_id VARCHAR NOT NULL,"
      "revision VARCHAR NOT NULL,"
      "embedding_dim INTEGER NOT NULL,"
      "image_size INTEGER NOT NULL,"
      "engine_id VARCHAR,"
      "profile_id VARCHAR,"
      "supported_text_languages_json JSON,"
      "prompt_config_hash VARCHAR,"
      "asset_manifest_json JSON,"
      "active BOOLEAN NOT NULL DEFAULT FALSE,"
      "created_at TIMESTAMP DEFAULT current_timestamp);"
      "CREATE TABLE IF NOT EXISTS SemanticImageEmbedding ("
      "file_id BIGINT NOT NULL,"
      "image_id BIGINT NOT NULL,"
      "model_key VARCHAR NOT NULL,"
      "embedding FLOAT[512] NOT NULL,"
      "embedding_dim INTEGER NOT NULL,"
      "thumbnail_resolution INTEGER NOT NULL,"
      "generated_at TIMESTAMP DEFAULT current_timestamp,"
      "status VARCHAR NOT NULL,"
      "error VARCHAR,"
      "PRIMARY KEY(file_id, model_key));"
      "CREATE INDEX IF NOT EXISTS idx_semantic_embedding_model_file "
      "ON SemanticImageEmbedding(model_key, file_id);"
      "CREATE TABLE IF NOT EXISTS SemanticImageEmbedding768 ("
      "file_id BIGINT NOT NULL,"
      "image_id BIGINT NOT NULL,"
      "model_key VARCHAR NOT NULL,"
      "embedding FLOAT[768] NOT NULL,"
      "embedding_dim INTEGER NOT NULL,"
      "thumbnail_resolution INTEGER NOT NULL,"
      "generated_at TIMESTAMP DEFAULT current_timestamp,"
      "status VARCHAR NOT NULL,"
      "error VARCHAR,"
      "PRIMARY KEY(file_id, model_key));"
      "CREATE INDEX IF NOT EXISTS idx_semantic_embedding768_model_file "
      "ON SemanticImageEmbedding768(model_key, file_id);"
      "CREATE TABLE IF NOT EXISTS SemanticImageLabel ("
      "file_id BIGINT NOT NULL,"
      "model_key VARCHAR NOT NULL,"
      "label VARCHAR NOT NULL,"
      "score DOUBLE NOT NULL,"
      "second_label VARCHAR,"
      "second_score DOUBLE,"
      "margin DOUBLE,"
      "confident BOOLEAN NOT NULL,"
      "top_scores JSON,"
      "updated_at TIMESTAMP DEFAULT current_timestamp,"
      "PRIMARY KEY(file_id, model_key));"
      "CREATE INDEX IF NOT EXISTS idx_semantic_label_model_label "
      "ON SemanticImageLabel(model_key, label);"
      "CREATE TABLE IF NOT EXISTS SemanticLabelQuery ("
      "prompt_config_hash VARCHAR NOT NULL,"
      "label VARCHAR NOT NULL,"
      "query_text VARCHAR NOT NULL,"
      "created_at TIMESTAMP DEFAULT current_timestamp,"
      "PRIMARY KEY(prompt_config_hash, label));"
      "CREATE TABLE IF NOT EXISTS SemanticLabelPrototype ("
      "model_key VARCHAR NOT NULL,"
      "label VARCHAR NOT NULL,"
      "prompt_config_hash VARCHAR NOT NULL,"
      "embedding FLOAT[512] NOT NULL,"
      "PRIMARY KEY(model_key, label, prompt_config_hash));"
      "CREATE TABLE IF NOT EXISTS SemanticLabelPrototype768 ("
      "model_key VARCHAR NOT NULL,"
      "label VARCHAR NOT NULL,"
      "prompt_config_hash VARCHAR NOT NULL,"
      "embedding FLOAT[768] NOT NULL,"
      "PRIMARY KEY(model_key, label, prompt_config_hash));";

  constexpr static const char* semantic_migration_query =
      "ALTER TABLE SemanticModel ADD COLUMN IF NOT EXISTS engine_id VARCHAR;"
      "ALTER TABLE SemanticModel ADD COLUMN IF NOT EXISTS profile_id VARCHAR;"
      "ALTER TABLE SemanticModel ADD COLUMN IF NOT EXISTS supported_text_languages_json JSON;"
      "ALTER TABLE SemanticModel ADD COLUMN IF NOT EXISTS active BOOLEAN DEFAULT FALSE;"
      "UPDATE SemanticModel SET active = TRUE "
      "WHERE model_key = ("
      "SELECT model_key FROM SemanticModel "
      "WHERE NOT EXISTS (SELECT 1 FROM SemanticModel WHERE active = TRUE) "
      "ORDER BY created_at DESC, model_key DESC LIMIT 1);";

  // Mini-Git commit-graph tables. CREATE IF NOT EXISTS keeps the existing-DB open path
  // aligned with fresh projects; incompatible older project packages are rejected by
  // project_file_version 0.10.0 before history is loaded. Root and checkpoint JSON
  // store full PipelineDocument JSON from EncodePipelineRootState /
  // EncodePipelineDocumentCheckpoint, not CPU parameter tables.
  constexpr static const char* commit_graph_table_query =
      "CREATE TABLE IF NOT EXISTS EditCommit ("
      "commit_hash VARCHAR PRIMARY KEY,"
      "root_id VARCHAR NOT NULL,"
      "first_parent_hash VARCHAR,"
      "second_parent_hash VARCHAR,"
      "created_at_ns UBIGINT NOT NULL,"
      "kind INTEGER NOT NULL,"
      "edit_payload JSON NOT NULL);"
      "CREATE INDEX IF NOT EXISTS idx_edit_commit_first_parent ON EditCommit(first_parent_hash);"
      "CREATE INDEX IF NOT EXISTS idx_edit_commit_second_parent ON EditCommit(second_parent_hash);"
      "CREATE INDEX IF NOT EXISTS idx_edit_commit_root ON EditCommit(root_id);"
      "CREATE TABLE IF NOT EXISTS VersionRef ("
      "version_id VARCHAR PRIMARY KEY,"
      "element_id BIGINT NOT NULL,"
      "display_name VARCHAR NOT NULL,"
      "head_commit_hash VARCHAR,"
      "created_at_unix BIGINT NOT NULL,"
      "updated_at_unix BIGINT NOT NULL);"
      "CREATE INDEX IF NOT EXISTS idx_version_ref_element ON VersionRef(element_id);"
      "CREATE TABLE IF NOT EXISTS ImageEditState ("
      "element_id BIGINT PRIMARY KEY,"
      "root_id VARCHAR NOT NULL,"
      "active_version_id VARCHAR NOT NULL,"
      "materialized_head_commit_hash VARCHAR,"
      "materialized_transaction_chain_hash VARCHAR NOT NULL,"
      "serialized_pipeline_state JSON,"
      "project_schema_version INTEGER NOT NULL);"
      "CREATE TABLE IF NOT EXISTS PipelineRoot ("
      "root_id VARCHAR PRIMARY KEY,"
      "element_id BIGINT UNIQUE NOT NULL,"
      "serialized_pipeline_state JSON NOT NULL);"
      // Author of an agent commit. A commit without a row belongs to the user. The commit hash
      // does not include these values.
      "CREATE TABLE IF NOT EXISTS EditCommitAttribution ("
      "commit_hash VARCHAR PRIMARY KEY,"
      "author VARCHAR NOT NULL,"
      "note VARCHAR);";

  // R8 coverage of AI Segmentation Masks: one content-addressed row per asset key (MaskAssetStore).
  // `data` is the zlib stream of the tightly packed pixels. A row never changes after its first
  // write; the clean-close cleanup deletes rows that no stored history refers to. CREATE IF NOT
  // EXISTS adds the table to an existing project database without a version change.
  constexpr static const char* mask_asset_table_query =
      "CREATE TABLE IF NOT EXISTS MaskAsset ("
      "asset_key VARCHAR PRIMARY KEY,"
      "format_version INTEGER NOT NULL,"
      "width INTEGER NOT NULL,"
      "height INTEGER NOT NULL,"
      "bounds_x FLOAT NOT NULL,"
      "bounds_y FLOAT NOT NULL,"
      "bounds_w FLOAT NOT NULL,"
      "bounds_h FLOAT NOT NULL,"
      "pixel_byte_count BIGINT NOT NULL,"
      "codec VARCHAR NOT NULL,"
      "data BLOB NOT NULL);";

  // Phase 5f: AI image understanding + rating annotation tables. CREATE IF NOT EXISTS
  // so this runs migration-safely on BOTH the fresh-DB and existing-DB paths (see
  // InitializeDB). Foreign key is file_id = the Sleeve element id / inode, the same key
  // the CLIP embeddings bind to (not the image id). PRIMARY KEY (file_id, task_id)
  // makes insert_or_replace enforce "at most one row per pair", hence at most one
  // active-for-search understanding per (file_id, task_id). Every text column is NOT
  // NULL DEFAULT '' so the duckorm select path (which would turn a NULL cell into
  // string(nullptr) and crash) never sees a NULL text value; updated_at is excluded from
  // inserts and re-stamped on each upsert, so it doubles as last-write time. Rating is
  // NOT part of full-text search: it is stored here only, and the search-document
  // builder (sleeve_filter_service) intentionally reads the understanding table alone.
  // caption_search_text (caption + scene) and tags_search_text (tags) are the folded search
  // text that AiStore writes on each upsert (see utils/string/search_text.hpp).
  // AiImageFtsDocument (the BM25 index body) and AiImageSearchText (the folded text of all
  // active understandings of a file) hold one row per file. AiStore writes both when an
  // understanding is upserted or removed and rebuilds them when the project opens; library
  // search reads AiImageSearchText instead of aggregating AiImageUnderstanding per query.
  constexpr static const char* ai_annotation_table_query =
      "CREATE TABLE IF NOT EXISTS AiImageUnderstanding ("
      "file_id BIGINT NOT NULL,"
      "task_id VARCHAR NOT NULL DEFAULT '',"
      "provider_id VARCHAR NOT NULL DEFAULT '',"
      "model_id VARCHAR NOT NULL DEFAULT '',"
      "prompt_profile_id VARCHAR NOT NULL DEFAULT '',"
      "rendition_kind VARCHAR NOT NULL DEFAULT '',"
      "caption VARCHAR NOT NULL DEFAULT '',"
      "tags_json VARCHAR NOT NULL DEFAULT '',"
      "scene VARCHAR NOT NULL DEFAULT '',"
      "confidence DOUBLE NOT NULL DEFAULT 0.0,"
      "active BOOLEAN NOT NULL DEFAULT TRUE,"
      "caption_search_text VARCHAR NOT NULL DEFAULT '',"
      "tags_search_text VARCHAR NOT NULL DEFAULT '',"
      "updated_at TIMESTAMP DEFAULT current_timestamp,"
      "PRIMARY KEY (file_id, task_id));"
      "CREATE INDEX IF NOT EXISTS idx_ai_understanding_file_active "
      "ON AiImageUnderstanding(file_id, active);"
      "CREATE TABLE IF NOT EXISTS AiImageFtsDocument ("
      "file_id BIGINT PRIMARY KEY,"
      "body VARCHAR NOT NULL DEFAULT '',"
      "updated_at TIMESTAMP DEFAULT current_timestamp);"
      "CREATE TABLE IF NOT EXISTS AiImageSearchText ("
      "file_id BIGINT PRIMARY KEY,"
      "caption_search_text VARCHAR NOT NULL DEFAULT '',"
      "tags_search_text VARCHAR NOT NULL DEFAULT '');"
      "CREATE TABLE IF NOT EXISTS AiImageRating ("
      "file_id BIGINT NOT NULL,"
      "task_id VARCHAR NOT NULL DEFAULT '',"
      "provider_id VARCHAR NOT NULL DEFAULT '',"
      "model_id VARCHAR NOT NULL DEFAULT '',"
      "prompt_profile_id VARCHAR NOT NULL DEFAULT '',"
      "rendition_kind VARCHAR NOT NULL DEFAULT '',"
      "rating INTEGER NOT NULL DEFAULT 0,"
      "rubric_id VARCHAR NOT NULL DEFAULT '',"
      "rubric_version VARCHAR NOT NULL DEFAULT '',"
      "reasons VARCHAR NOT NULL DEFAULT '',"
      "active BOOLEAN NOT NULL DEFAULT TRUE,"
      "updated_at TIMESTAMP DEFAULT current_timestamp,"
      "PRIMARY KEY (file_id, task_id));"
      "CREATE INDEX IF NOT EXISTS idx_ai_rating_file_active "
      "ON AiImageRating(file_id, active);";

  // Idempotent table creation also migrates supported databases without stack tables to empty
  // stacks. ProjectService checks the metadata version before opening this database and
  // validates stored relations through the stack owner before it exposes project services.
  constexpr static const char* photo_stack_table_query =
      "CREATE TABLE IF NOT EXISTS PhotoStack ("
      "stack_id VARCHAR PRIMARY KEY, cover_file_id BIGINT NOT NULL);"
      "CREATE TABLE IF NOT EXISTS PhotoStackMember ("
      "file_id BIGINT PRIMARY KEY, stack_id VARCHAR NOT NULL,"
      "member_order BIGINT NOT NULL CHECK (member_order >= 0),"
      "UNIQUE (stack_id, member_order));"
      "CREATE INDEX IF NOT EXISTS idx_photo_stack_member_stack ON PhotoStackMember(stack_id);";

  void PopulateSemanticLabelQueries(duckdb_connection conn);

 public:
  enum class Access { kReadWrite, kReadOnly };
  /// Read-only opens an existing database and skips schema initialization and default inserts.
  explicit Database(const file_path_t& db_path, Access access = Access::kReadWrite);
  ~Database();

  void InitializeDB();

  auto GetConnectionGuard() -> ConnectionGuard;
};
};  // namespace altraw
