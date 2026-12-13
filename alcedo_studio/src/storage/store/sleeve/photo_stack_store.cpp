//  Copyright 2026 Alcedo Studio contributors
//  SPDX-License-Identifier: Apache-2.0

#include "storage/store/sleeve/photo_stack_store.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <utility>

#include "sleeve/sleeve_element/sleeve_element.hpp"
#include "storage/mapper/duckorm/duckdb_expr.hpp"
#include "storage/mapper/duckorm/duckdb_orm.hpp"
#include "storage/mapper/duckorm/duckdb_statement.hpp"
#include "storage/mapper/sleeve/photo_stack_mapper.hpp"

namespace alcedo {
namespace {
namespace expr = duckorm::expr;

/// Minimal query outputs, scoped to the operation; never written back as stored stack state.
struct FileIdRow {
  std::int64_t file_id;
  using Columns = duckorm::RowColumns<&FileIdRow::file_id>;
};
struct StackIdRow {
  std::string stack_id;
  using Columns = duckorm::RowColumns<&StackIdRow::stack_id>;
};

/// Reject noncanonical UUID text without introducing a Qt dependency in storage.
void ValidateStackId(const std::string& id) {
  if (id.size() != 36) {
    throw std::invalid_argument("Photo stack ID must be a canonical UUID");
  }
  for (std::size_t i = 0; i < id.size(); ++i) {
    const bool valid = (i == 8 || i == 13 || i == 18 || i == 23)
                           ? id[i] == '-'
                           : ((id[i] >= '0' && id[i] <= '9') || (id[i] >= 'a' && id[i] <= 'f'));
    if (!valid) {
      throw std::invalid_argument("Photo stack ID must be a canonical UUID");
    }
  }
}

/// Preserve first occurrence of explicit targets, without copying an owner-held object.
auto UniqueFiles(std::span<const sl_element_id_t> ids) -> std::vector<sl_element_id_t> {
  std::unordered_set<sl_element_id_t> seen;
  std::vector<sl_element_id_t>        result;
  for (const auto id : ids) {
    if (seen.insert(id).second) {
      result.push_back(id);
    }
  }
  return result;
}

/// Check persisted BIGINT IDs before conversion to the application's File ID type.
auto FileId(std::int64_t id) -> sl_element_id_t {
  if (id < 0 || static_cast<std::uint64_t>(id) > std::numeric_limits<sl_element_id_t>::max()) {
    throw std::runtime_error("Photo stack contains a File ID outside the supported range");
  }
  return static_cast<sl_element_id_t>(id);
}

/// Read the cover first, then saved order. This also reads projects saved before cover moves
/// changed member positions, without mutating their rows during a read.
auto MemberIds(duckdb_connection conn, const std::string& id) -> std::vector<sl_element_id_t> {
  std::vector<sl_element_id_t> result;
  for (const auto& row : duckorm::query<FileIdRow>(
           conn,
           {"SELECT m.file_id FROM PhotoStackMember m JOIN PhotoStack s USING (stack_id) "
            "WHERE m.stack_id = ? ORDER BY (m.file_id = s.cover_file_id) DESC, m.member_order",
            {id}})) {
    result.push_back(FileId(row.file_id));
  }
  return result;
}

/// Apply an order of validated member IDs on the caller's transaction. Reinsert avoids unique
/// position conflicts during shifts. Only IDs are read; no photo or stack state is mirrored.
void WriteMemberOrder(duckdb_connection& conn, const std::string& stack,
                      std::span<const sl_element_id_t> ids) {
  PhotoStackMemberMapper members(conn);
  members.RemoveStack(stack);
  for (std::size_t i = 0; i < ids.size(); ++i)
    members.Insert(ids[i], stack, static_cast<std::int64_t>(i));
}

/// Require every target to be a live File with exactly one binding to an existing Image.
void ValidateFiles(duckdb_connection conn, std::span<const sl_element_id_t> ids) {
  if (ids.empty()) {
    return;
  }
  auto query = expr::raw(
      "SELECT e.id FROM Element e JOIN FileImage fi ON fi.file_id = e.id "
      "LEFT JOIN Image i ON i.id = fi.image_id WHERE ");
  query.append(expr::in_list(expr::col("e.id"), ids));
  query.append(expr::raw(" AND e.type = "));
  query.append(expr::param(static_cast<std::int64_t>(ElementType::FILE)));
  query.append(expr::raw(" GROUP BY e.id HAVING COUNT(*) = 1 AND COUNT(i.id) = 1"));
  if (duckorm::query<FileIdRow>(conn, query).size() != ids.size()) {
    throw std::invalid_argument("Photo stack target is missing or has no valid File image binding");
  }
}

/// Check the same persisted invariants for one stack or every header, with one grouped query.
/// The caller holds the connection lock and transaction; this read never repairs stored rows.
void ValidateRelations(duckdb_connection conn, const std::string* stack_id = nullptr,
                       const duckorm::SqlFragment* stack_ids = nullptr) {
  auto query = expr::raw(
      "SELECT s.stack_id FROM PhotoStack s LEFT JOIN PhotoStackMember m "
      "ON m.stack_id = s.stack_id");
  if (stack_id) {
    query.append(expr::raw(" WHERE s.stack_id = "));
    query.append(expr::param(*stack_id));
  }
  if (stack_ids) {
    query.sql_.append(" WHERE s.stack_id IN (");
    query.append(*stack_ids);
    query.sql_.append(")");
  }
  query.append(
      expr::raw(" GROUP BY s.stack_id, s.cover_file_id HAVING COUNT(m.file_id) < 2 "
                "OR COUNT(DISTINCT m.member_order) <> COUNT(m.file_id) OR MIN(m.member_order) < 0 "
                "OR COUNT(*) FILTER (WHERE m.file_id = s.cover_file_id) <> 1 "
                "OR COUNT(*) FILTER (WHERE m.file_id < 0 OR m.file_id > "));
  query.append(expr::param(static_cast<std::int64_t>(std::numeric_limits<sl_element_id_t>::max())));
  query.append(
      expr::raw(") > 0 OR COUNT(*) FILTER (WHERE NOT EXISTS (SELECT 1 FROM Element e "
                "JOIN FileImage fi ON fi.file_id = e.id LEFT JOIN Image i ON i.id = fi.image_id "
                "WHERE e.id = m.file_id AND e.type = "));
  query.append(expr::param(static_cast<std::int64_t>(ElementType::FILE)));
  query.append(
      expr::raw(" GROUP BY e.id HAVING COUNT(*) = 1 AND COUNT(i.id) = 1)) > 0 "
                "ORDER BY s.stack_id LIMIT 1"));
  const auto invalid = duckorm::query<StackIdRow>(conn, query);
  if (!invalid.empty()) {
    throw std::runtime_error("Invalid persisted photo stack relation: " + invalid.front().stack_id);
  }
}

/// Validate the complete affected relation on this connection; return only its saved cover ID.
auto ValidateStack(duckdb_connection conn, const std::string& id) -> sl_element_id_t {
  ValidateStackId(id);
  const auto cover = duckorm::select_int64(
      conn, {"SELECT cover_file_id FROM PhotoStack WHERE stack_id = ?", {id}});
  if (!cover) {
    throw std::invalid_argument("Unknown photo stack: " + id);
  }
  ValidateRelations(conn, &id);
  return FileId(*cover);
}

/// Find and validate the source stacks of explicit Files before any mutation.
auto SourceStacks(duckdb_connection conn, std::span<const sl_element_id_t> ids)
    -> std::vector<std::string> {
  std::vector<std::string> result;
  if (!ids.empty()) {
    auto query = expr::raw("SELECT DISTINCT stack_id FROM PhotoStackMember WHERE ");
    query.append(expr::in_list(expr::col("file_id"), ids));
    query.append(expr::raw(" ORDER BY stack_id"));
    for (auto& row : duckorm::query<StackIdRow>(conn, query)) {
      ValidateStack(conn, row.stack_id);
      result.push_back(std::move(row.stack_id));
    }
  }
  return result;
}

/// Own one command's result and deduplication indices. Each ID is inserted once, without
/// rebuilding an index of previous output. No connection or live stack state is retained.
class PhotoStackChangeBuilder {
 public:
  explicit PhotoStackChangeBuilder(std::string stack_id = {}) {
    change_.stack_id = std::move(stack_id);
  }

  /// Capture affected saved members before a membership may disappear, in first-use order.
  void RecordStack(duckdb_connection conn, const std::string& id) {
    if (!stack_ids_.insert(id).second) {
      return;
    }
    change_.changed_stack_ids.push_back(id);
    for (const auto file : MemberIds(conn, id)) {
      RecordFile(file);
    }
  }

  /// Include an explicit new or moved File once in the command's ordered output.
  void RecordFile(sl_element_id_t file) {
    if (file_ids_.insert(file).second) {
      change_.changed_file_ids.push_back(file);
    }
  }

  /// Transfer the completed result to the transaction caller; call only once per command.
  auto Finish() -> PhotoStackChange { return std::move(change_); }

 private:
  PhotoStackChange                    change_;
  std::unordered_set<std::string>     stack_ids_;
  std::unordered_set<sl_element_id_t> file_ids_;
};

/// Repair a source after explicit removal, within the caller's still-uncommitted transaction.
void RepairStack(duckdb_connection& conn, const std::string& id) {
  const auto       count = duckorm::select_int64(
                               conn, {"SELECT COUNT(*) FROM PhotoStackMember WHERE stack_id = ?", {id}})
                               .value();
  PhotoStackMapper stacks(conn);
  if (count < 2) {
    PhotoStackMemberMapper(conn).RemoveStack(id);
    stacks.Remove(id);
  } else {
    const auto retained_cover =
        duckorm::select_int64(
            conn,
            {"SELECT COUNT(*) FROM PhotoStack s JOIN PhotoStackMember m "
             "ON m.stack_id = s.stack_id AND m.file_id = s.cover_file_id WHERE s.stack_id = ?",
             {id}})
            .value();
    if (retained_cover == 0) {
      stacks.SetCover(id,
                      FileId(duckorm::select_int64(
                                 conn, {"SELECT file_id FROM PhotoStackMember WHERE stack_id = ? "
                                        "ORDER BY member_order LIMIT 1",
                                        {id}})
                                 .value()));
    }
  }
}

/// Remove selected memberships and repair each already-validated source on one connection.
void Detach(duckdb_connection& conn, std::span<const sl_element_id_t> ids,
            const std::vector<std::string>& sources) {
  PhotoStackMemberMapper(conn).RemoveFiles(ids);
  for (const auto& source : sources) {
    RepairStack(conn, source);
  }
}

/// Scope connection, serialization, and transaction to one owner operation; publish after commit.
template <typename Operation>
auto InTransaction(Database& database, Operation operation) {
  auto                 guard = database.GetConnectionGuard();
  auto                 lock  = guard.Lock();
  duckorm::Transaction transaction(guard.conn_);
  auto                 result = operation(guard.conn_);
  transaction.commit();
  return result;
}
}  // namespace

auto PhotoStackStore::CreateStack(const std::string&               stack_id,
                                  std::span<const sl_element_id_t> file_ids,
                                  sl_element_id_t cover_file_id) -> PhotoStackChange {
  return InTransaction(database_, [&](duckdb_connection& conn) {
    ValidateStackId(stack_id);
    auto ids = UniqueFiles(file_ids);
    if (ids.size() < 2 || std::find(ids.begin(), ids.end(), cover_file_id) == ids.end()) {
      throw std::invalid_argument("A photo stack requires two unique Files and a selected cover");
    }
    ValidateFiles(conn, ids);
    if (duckorm::select_int64(conn,
                              {"SELECT COUNT(*) FROM PhotoStack WHERE stack_id = ?", {stack_id}})
            .value() != 0) {
      throw std::invalid_argument("Photo stack ID already exists: " + stack_id);
    }
    const auto sources = SourceStacks(conn, ids);
    if (sources.size() == 1) {
      const auto                                current = MemberIds(conn, sources.front());
      const std::unordered_set<sl_element_id_t> current_ids(current.begin(), current.end());
      if (current.size() == ids.size() &&
          std::all_of(ids.begin(), ids.end(), [&](auto id) { return current_ids.contains(id); })) {
        return PhotoStackChange{.stack_id = sources.front()};
      }
    }
    PhotoStackChangeBuilder change(stack_id);
    for (const auto& source : sources) {
      change.RecordStack(conn, source);
    }
    Detach(conn, ids, sources);
    const auto cover = std::find(ids.begin(), ids.end(), cover_file_id);
    std::rotate(ids.begin(), cover, std::next(cover));
    PhotoStackMapper(conn).Insert(stack_id, cover_file_id);
    PhotoStackMemberMapper members(conn);
    for (std::size_t i = 0; i < ids.size(); ++i) {
      members.Insert(ids[i], stack_id, static_cast<std::int64_t>(i));
    }
    change.RecordStack(conn, stack_id);
    return change.Finish();
  });
}

auto PhotoStackStore::AddMembers(const std::string&               stack_id,
                                 std::span<const sl_element_id_t> file_ids) -> PhotoStackChange {
  return InTransaction(database_, [&](duckdb_connection& conn) {
    ValidateStack(conn, stack_id);
    auto ids = UniqueFiles(file_ids);
    ValidateFiles(conn, ids);
    const auto                                current = MemberIds(conn, stack_id);
    const std::unordered_set<sl_element_id_t> current_ids(current.begin(), current.end());
    std::erase_if(ids, [&](auto id) { return current_ids.contains(id); });
    if (ids.empty()) {
      return PhotoStackChange{.stack_id = stack_id};
    }
    const auto sources = SourceStacks(conn, ids);
    const auto last =
        duckorm::select_int64(
            conn, {"SELECT MAX(member_order) FROM PhotoStackMember WHERE stack_id = ?", {stack_id}})
            .value();
    if (ids.size() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max() - last)) {
      throw std::invalid_argument("Photo stack member order exceeds the supported range");
    }
    PhotoStackChangeBuilder change(stack_id);
    change.RecordStack(conn, stack_id);
    for (const auto& source : sources) {
      change.RecordStack(conn, source);
    }
    Detach(conn, ids, sources);
    PhotoStackMemberMapper              members(conn);
    auto                                order = last;
    for (const auto id : ids) {
      members.Insert(id, stack_id, ++order);
      change.RecordFile(id);
    }
    return change.Finish();
  });
}

auto PhotoStackStore::RemoveMembers(std::span<const sl_element_id_t> file_ids) -> PhotoStackChange {
  return InTransaction(database_, [&](duckdb_connection& conn) {
    const auto ids = UniqueFiles(file_ids);
    ValidateFiles(conn, ids);
    const auto       sources = SourceStacks(conn, ids);
    PhotoStackChangeBuilder change;
    for (const auto& source : sources) {
      change.RecordStack(conn, source);
    }
    Detach(conn, ids, sources);
    return change.Finish();
  });
}

auto PhotoStackStore::UngroupStack(const std::string& stack_id) -> PhotoStackChange {
  return InTransaction(database_, [&](duckdb_connection& conn) {
    ValidateStack(conn, stack_id);
    PhotoStackChangeBuilder change(stack_id);
    change.RecordStack(conn, stack_id);
    PhotoStackMemberMapper(conn).RemoveStack(stack_id);
    PhotoStackMapper(conn).Remove(stack_id);
    return change.Finish();
  });
}

auto PhotoStackStore::SetCover(const std::string& stack_id, sl_element_id_t file_id)
    -> PhotoStackChange {
  return InTransaction(database_, [&](duckdb_connection& conn) {
    const auto cover = ValidateStack(conn, stack_id);
    auto       ids    = MemberIds(conn, stack_id);
    const auto member = std::find(ids.begin(), ids.end(), file_id);
    if (member == ids.end()) {
      throw std::invalid_argument("Photo stack cover must belong to that stack");
    }
    PhotoStackChangeBuilder change(stack_id);
    if (cover != file_id) {
      change.RecordStack(conn, stack_id);
      std::rotate(ids.begin(), member, std::next(member));
      WriteMemberOrder(conn, stack_id, ids);
      PhotoStackMapper(conn).SetCover(stack_id, file_id);
    }
    return change.Finish();
  });
}

auto PhotoStackStore::MoveMember(sl_element_id_t file_id, PhotoStackMove direction)
    -> PhotoStackChange {
  return InTransaction(database_, [&](duckdb_connection& conn) {
    if (direction != PhotoStackMove::kEarlier && direction != PhotoStackMove::kLater) {
      throw std::invalid_argument("Unknown photo stack move direction");
    }
    const std::array ids{file_id};
    ValidateFiles(conn, ids);
    const auto sources = SourceStacks(conn, ids);
    if (sources.empty()) {
      return PhotoStackChange{};
    }
    const auto&             stack_id = sources.front();
    PhotoStackChangeBuilder change(stack_id);
    auto                    ordered = MemberIds(conn, stack_id);
    auto       index = static_cast<std::size_t>(std::find(ordered.begin(), ordered.end(), file_id) -
                                                ordered.begin());
    if ((direction == PhotoStackMove::kEarlier && index == 0) ||
        (direction == PhotoStackMove::kLater && index + 1 == ordered.size())) {
      return change.Finish();
    }
    const auto neighbor = direction == PhotoStackMove::kEarlier ? index - 1 : index + 1;
    change.RecordStack(conn, stack_id);
    std::swap(ordered[index], ordered[neighbor]);
    WriteMemberOrder(conn, stack_id, ordered);
    PhotoStackMapper(conn).SetCover(stack_id, ordered.front());
    return change.Finish();
  });
}

auto PhotoStackStore::SplitStack(const std::string& stack_id, const std::string& new_stack_id,
                                 sl_element_id_t file_id) -> PhotoStackChange {
  return InTransaction(database_, [&](duckdb_connection& conn) {
    ValidateStack(conn, stack_id);
    ValidateStackId(new_stack_id);
    const auto members = MemberIds(conn, stack_id);
    const auto first   = std::find(members.begin(), members.end(), file_id);
    if (first == members.end())
      throw std::invalid_argument("Photo stack split point must belong to the stack");
    PhotoStackChangeBuilder change(stack_id);
    if (first == members.begin()) return change.Finish();
    if (duckorm::select_int64(
            conn, {"SELECT COUNT(*) FROM PhotoStack WHERE stack_id = ?", {new_stack_id}})
            .value() != 0)
      throw std::invalid_argument("Photo stack ID already exists: " + new_stack_id);
    const auto right = std::span<const sl_element_id_t>(members).subspan(first - members.begin());
    change.RecordStack(conn, stack_id);
    PhotoStackMemberMapper mapper(conn);
    mapper.RemoveFiles(right);
    RepairStack(conn, stack_id);
    if (right.size() >= 2) {
      PhotoStackMapper(conn).Insert(new_stack_id, file_id);
      for (size_t i = 0; i < right.size(); ++i)
        mapper.Insert(right[i], new_stack_id, static_cast<int64_t>(i));
      change.RecordStack(conn, new_stack_id);
    }
    return change.Finish();
  });
}

auto PhotoStackStore::ReadActionOptions(std::span<const sl_element_id_t> ids,
                                        const std::string& stack, sl_element_id_t clicked)
    -> PhotoStackActionOptions {
  return InTransaction(database_, [&](duckdb_connection& conn) {
    auto files = UniqueFiles(ids);
    ValidateFiles(conn, files);
    PhotoStackActionOptions options;
    options.group = files.size() >= 2;
    if (!files.empty()) {
      auto query = expr::raw("SELECT DISTINCT stack_id FROM PhotoStackMember WHERE ");
      query.append(expr::in_list(expr::col("file_id"), std::span<const sl_element_id_t>(files)));
      const auto stacks = duckorm::query<StackIdRow>(conn, query);
      options.remove    = !stacks.empty();
      if (stacks.size() == 1) {
        auto members = MemberIds(conn, stacks.front().stack_id);
        auto sorted  = files;
        std::sort(members.begin(), members.end());
        std::sort(sorted.begin(), sorted.end());
        if (sorted == members) options.group = false;
      }
    }
    if (!stack.empty()) {
      ValidateRelations(conn, &stack);
      const auto members = MemberIds(conn, stack);
      options.add        = std::any_of(files.begin(), files.end(), [&](auto file) {
        return std::find(members.begin(), members.end(), file) == members.end();
      });
      const auto member  = std::find(members.begin(), members.end(), clicked);
      options.split      = member != members.end() && member != members.begin();
      if (files.size() == 1 && files.front() == clicked && member != members.end()) {
        options.earlier = member != members.begin();
        options.later   = std::next(member) != members.end();
      }
    }
    return options;
  });
}

auto PhotoStackStore::OrderCommandFiles(std::span<const sl_element_id_t> ids)
    -> std::vector<sl_element_id_t> {
  return InTransaction(database_, [&](duckdb_connection& conn) {
    auto files = UniqueFiles(ids);
    ValidateFiles(conn, files);
    auto query = expr::raw(
        "SELECT e.id FROM Element e LEFT JOIN PhotoStackMember m ON m.file_id = e.id "
        "LEFT JOIN PhotoStack s ON s.stack_id = m.stack_id WHERE ");
    query.append(expr::in_list(expr::col("e.id"), std::span<const sl_element_id_t>(files)));
    query.sql_.append(
        " ORDER BY m.stack_id NULLS LAST, "
        "(m.file_id = s.cover_file_id) DESC, m.member_order, e.id");
    std::vector<sl_element_id_t> result;
    for (const auto& row : duckorm::query<FileIdRow>(conn, query))
      result.push_back(FileId(row.file_id));
    return result;
  });
}

auto PhotoStackStore::ReadMemberIds(const std::string& stack_id) -> std::vector<sl_element_id_t> {
  return InTransaction(database_, [&](duckdb_connection& conn) {
    ValidateStack(conn, stack_id);
    return MemberIds(conn, stack_id);
  });
}

void PhotoStackStore::ValidateAll() {
  auto                 guard = database_.GetConnectionGuard();
  auto                 lock  = guard.Lock();
  duckorm::Transaction transaction(guard.conn_);
  const auto           orphan = duckorm::query<StackIdRow>(
      guard.conn_, expr::raw("SELECT m.stack_id FROM PhotoStackMember m LEFT JOIN PhotoStack s "
                             "ON s.stack_id = m.stack_id WHERE s.stack_id IS NULL LIMIT 1"));
  if (!orphan.empty()) {
    throw std::runtime_error("Photo stack membership has no saved stack: " +
                             orphan.front().stack_id);
  }
  for (const auto& row :
       duckorm::query<StackIdRow>(guard.conn_, expr::raw("SELECT stack_id FROM PhotoStack"))) {
    try {
      ValidateStackId(row.stack_id);
    } catch (const std::invalid_argument& error) {
      throw std::runtime_error("Invalid persisted photo stack ID: " + row.stack_id + ": " +
                               error.what());
    }
  }
  ValidateRelations(guard.conn_);
  transaction.commit();
}

void PhotoStackStore::RemoveFileMemberships(duckdb_connection&               connection,
                                            std::span<const sl_element_id_t> file_ids) {
  const auto sources = SourceStacks(connection, file_ids);
  Detach(connection, file_ids, sources);
}

void PhotoStackStore::ValidateFileStacks(duckdb_connection&          connection,
                                         const duckorm::SqlFragment& file_ids) {
  auto ids = expr::raw("SELECT DISTINCT m.stack_id FROM PhotoStackMember m WHERE m.file_id IN (");
  ids.append(file_ids);
  ids.sql_.append(")");
  auto headers = expr::raw("SELECT selected.stack_id FROM (");
  headers.append(ids);
  headers.sql_.append(
      ") selected LEFT JOIN PhotoStack s ON s.stack_id = selected.stack_id "
      "WHERE s.stack_id IS NULL LIMIT 1");
  if (const auto orphan = duckorm::query<StackIdRow>(connection, headers); !orphan.empty()) {
    throw std::runtime_error("Photo stack membership has no saved stack: " +
                             orphan.front().stack_id);
  }
  for (const auto& row : duckorm::query<StackIdRow>(connection, ids)) {
    try {
      ValidateStackId(row.stack_id);
    } catch (const std::invalid_argument& error) {
      throw std::runtime_error("Invalid persisted photo stack ID: " + row.stack_id + ": " +
                               error.what());
    }
  }
  ValidateRelations(connection, nullptr, &ids);
}

auto PhotoStackStore::ExpectedRowsAfterFileRemoval(std::string_view                 table,
                                                   std::span<const sl_element_id_t> file_ids)
    -> std::optional<duckorm::SqlFragment> {
  if (table != "PhotoStack" && table != "PhotoStackMember") {
    return std::nullopt;
  }
  auto query = expr::raw("WITH remaining AS (SELECT * FROM PhotoStackMember WHERE NOT (");
  query.append(expr::in_list(expr::col("file_id"), file_ids));
  query.append(expr::raw(
      ")), surviving AS (SELECT stack_id, arg_min(file_id, member_order) AS first_file_id "
      "FROM remaining GROUP BY stack_id HAVING count(*) >= 2) "));
  if (table == "PhotoStackMember") {
    query.append(
        expr::raw("SELECT m.file_id, m.stack_id, m.member_order FROM remaining m "
                  "JOIN surviving s ON m.stack_id = s.stack_id"));
  } else {
    query.append(
        expr::raw("SELECT s.stack_id, coalesce(cover.file_id, kept.first_file_id) AS cover_file_id "
                  "FROM PhotoStack s JOIN surviving kept ON kept.stack_id = s.stack_id "
                  "LEFT JOIN remaining cover ON cover.stack_id = s.stack_id AND cover.file_id = "
                  "s.cover_file_id"));
  }
  return query;
}

}  // namespace alcedo
