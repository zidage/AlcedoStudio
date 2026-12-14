//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "sleeve/sleeve_element/sleeve_element.hpp"
#include "storage/mapper/duckorm/duckdb_expr.hpp"
#include "storage/mapper/duckorm/duckdb_types.hpp"
#include "storage/mapper/mapper.hpp"
#include "type/type.hpp"

namespace alcedo {
/// One Element row (see the `Element` table in database.hpp), in table order:
/// id, type, element_name, added_time, modified_time, ref_count, mount_id.
struct ElementMapperParams {
  sl_element_id_t              id;
  uint32_t                     type;
  std::unique_ptr<std::string> element_name;
  std::unique_ptr<std::string> added_time;
  std::unique_ptr<std::string> modified_time;
  uint32_t                     ref_count;
  /// `Element.mount_id`: the mount of a mounted element; empty (NULL) for an ordinary element.
  std::optional<int64_t>       mount_id;
};

/**
 * @brief Single-table mapper for Sleeve Element rows and domain SleeveElement objects.
 */
class ElementMapper
    : public Mapper<ElementMapper, std::shared_ptr<SleeveElement>, ElementMapperParams,
                    sl_element_id_t>,
      public FieldReflectable<ElementMapper> {
 private:
  static constexpr uint32_t                                         field_count_      = 7;
  static constexpr const char*                                      table_name_       = "Element";
  static constexpr const char*                                      primary_key_column_ = "id";
  static constexpr std::array<duckorm::DuckFieldDesc, field_count_> field_descs_      = {
      FIELD(ElementMapperParams, id, UINT32),
      FIELD(ElementMapperParams, type, UINT32),
      FIELD(ElementMapperParams, element_name, VARCHAR),
      FIELD(ElementMapperParams, added_time, TIMESTAMP),
      FIELD(ElementMapperParams, modified_time, TIMESTAMP),
      FIELD(ElementMapperParams, ref_count, UINT32),
      FIELD(ElementMapperParams, mount_id, NULLABLE_INT64)};

 public:
  static auto FromRawData(std::vector<duckorm::VarTypes>&& data) -> ElementMapperParams;
  static auto ToParams(const std::shared_ptr<SleeveElement>& source) -> ElementMapperParams;
  /// The element of one stored row.
  /// @throws std::runtime_error that names the row id when the row has no name, a type that is
  ///         not a file or a folder, or a mount id outside the mount id range (#1526).
  static auto FromParams(ElementMapperParams&& param) -> std::shared_ptr<SleeveElement>;
  /// Apply a database row to an existing identity. Validate ID, type, and name before mutation.
  /// The caller owns synchronization; no child membership or image binding is changed here.
  static void RestoreFields(SleeveElement& element, const ElementMapperParams& param);

  auto        GetElementById(const sl_element_id_t id) -> std::shared_ptr<SleeveElement>;
  auto GetElementByName(const std::wstring& name) -> std::vector<std::shared_ptr<SleeveElement>>;
  auto GetElementByType(const ElementType type) -> std::vector<std::shared_ptr<SleeveElement>>;
  /// Elements of a full SELECT whose projection is the seven Element columns in table order.
  auto        GetElementsByQuery(const duckorm::SqlFragment& query)
      -> std::vector<std::shared_ptr<SleeveElement>>;

  friend struct FieldReflectable<ElementMapper>;
  using Mapper::Mapper;
};
}  // namespace alcedo
