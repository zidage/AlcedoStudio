//  Copyright 2026 Alcedo Studio contributors
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "sleeve/photo_stack.hpp"
#include "storage/mapper/duckorm/duckdb_expr.hpp"
#include "storage/store/database.hpp"

namespace alcedo {

/**
 * @brief Sole owner of persisted photo-stack membership, order, and saved cover.
 *
 * Each call opens a connection, takes the database lock, and uses one transaction.
 * Complete input and affected-stack validation precedes writes. Writes commit together,
 * including source-stack repair. Invalid input throws std::invalid_argument; a command on a
 * damaged stack or an SQL failure throws std::runtime_error with the diagnostic. No failed
 * write changes rows. Damaged stacks (#1535): for the other commands and the library reads,
 * the members of a damaged stack are ordinary photos; a File that a command moves or deletes
 * leaves its damaged stack, which is repaired by the same rule as a valid source.
 * The Database must outlive this store. Results belong to callers; no stack state is cached.
 */
class PhotoStackStore {
 public:
  explicit PhotoStackStore(Database& database) : database_(database) {}
  /// Create from first-occurrence ordered IDs (at least two live Files). A complete existing
  /// stack is a no-op. Otherwise move the selected cover first, retain other input order,
  /// reassign only these Files, and repair their source stacks.
  auto CreateStack(const std::string& stack_id, std::span<const sl_element_id_t> file_ids,
                   sl_element_id_t cover_file_id) -> PhotoStackChange;
  /// Append only new members in input order, retaining the target cover and existing order.
  auto AddMembers(const std::string& stack_id, std::span<const sl_element_id_t> file_ids)
      -> PhotoStackChange;
  /// Remove only explicit memberships. Promote a removed cover by saved order; dissolve <2.
  auto RemoveMembers(std::span<const sl_element_id_t> file_ids) -> PhotoStackChange;
  /// Remove an entire stack's organization, preserving all photos and album links.
  auto UngroupStack(const std::string& stack_id) -> PhotoStackChange;
  /// Move a member to the front and persist it as cover, retaining the other members' order.
  /// Unchanged cover returns a no-op. Reject nonmembers; order and cover commit together.
  auto SetCover(const std::string& stack_id, sl_element_id_t file_id) -> PhotoStackChange;
  /// Swap a member with its neighbor; the first member becomes cover in the same transaction.
  /// An endpoint or unstacked File is a no-op.
  auto MoveMember(sl_element_id_t file_id, PhotoStackMove direction) -> PhotoStackChange;
  /// Split saved order before file_id. The left retains its ID/cover when possible; the right
  /// uses new_stack_id and file_id as cover. Singleton sides become ordinary photos. The first
  /// member is a no-op; invalid/nonmember input or SQL failure leaves both sides unchanged.
  auto        SplitStack(const std::string& stack_id, const std::string& new_stack_id,
                         sl_element_id_t file_id) -> PhotoStackChange;
  /// Validate explicit targets and compute menu availability without exposing stored rows.
  auto ReadActionOptions(std::span<const sl_element_id_t> ids, const std::string& stack,
                         sl_element_id_t clicked) -> PhotoStackActionOptions;
  /// Order validated explicit targets by stack UUID, saved position, then unstacked File ID.
  auto OrderCommandFiles(std::span<const sl_element_id_t> ids) -> std::vector<sl_element_id_t>;
  /// Read validated cover-first member order; accept older independent cover positions.
  /// Unknown stacks are errors, never empty successes. This read changes no stored rows.
  auto ReadMemberIds(const std::string& stack_id) -> std::vector<sl_element_id_t>;
  /// Read every damaged stack, with the cause, in stack ID order, under one read transaction
  /// (#1535). Project open reports them. Changes no covers, memberships, or positions.
  auto        FindDamagedStacks() -> std::vector<DamagedPhotoStack>;
  /// Read-only SQL SELECT (stack_id, cause) of the damaged stacks among @p stack_ids, a SELECT
  /// of one stack ID column. Library reads exclude these stacks on their own transaction.
  static auto DamagedStacksQuery(const duckorm::SqlFragment& stack_ids) -> duckorm::SqlFragment;
  /// Remove memberships before File deletion on the caller's locked transaction connection.
  /// Repair covers or dissolve the affected stacks, damaged ones too. Opens no connection or
  /// transaction; the caller must retain live File bindings until this method returns.
  static void RemoveFileMemberships(duckdb_connection&               connection,
                                    std::span<const sl_element_id_t> file_ids);
  /// Read-only SQL projection of the stack table rows expected after removing @p file_ids.
  /// Maintenance hashes these rows before removal. Returns no query for other tables.
  static auto ExpectedRowsAfterFileRemoval(std::string_view                 table,
                                           std::span<const sl_element_id_t> file_ids)
      -> std::optional<duckorm::SqlFragment>;

 private:
  Database& database_;
};

}  // namespace alcedo
