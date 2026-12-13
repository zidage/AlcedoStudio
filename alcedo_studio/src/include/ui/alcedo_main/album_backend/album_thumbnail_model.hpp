//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QAbstractListModel>
#include <QHash>
#include <QString>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <cstdint>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

#include "type/type.hpp"
#include "ui/alcedo_main/album_backend/album_types.hpp"

namespace alcedo::ui {

class AlbumThumbnailModel : public QAbstractListModel {
  Q_OBJECT
  Q_PROPERTY(int count READ count NOTIFY countChanged)
  Q_PROPERTY(int totalCount READ totalCountInt NOTIFY totalCountChanged)
  Q_PROPERTY(bool hasMore READ hasMore NOTIFY hasMoreChanged)
  Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)

 public:
  enum Roles {
    ElementId = Qt::UserRole + 1,
    FileId,
    ImageId,
    FolderId,
    ScopeType,
    FileName,
    CameraModel,
    Extension,
    Iso,
    Aperture,
    FocalLength,
    CaptureDate,
    ImportDate,
    Rating,
    IsHdr,
    Tags,
    Accent,
    ThumbUrl,
    ThumbLoading,
    ThumbMissingSource,
    ThumbErrorText,
    IsEdited,
    EditedAt,
    EditVersionName,
    AspectRatio,  ///< Width / height of the oriented photo; 0 when unknown.
    ColorLabels,  ///< Color label code bits (bit k = ColorLabel k), an int.
    DeleteMark,
  };

  explicit AlbumThumbnailModel(QObject* parent = nullptr);

  int rowCount(const QModelIndex& parent = QModelIndex()) const override;
  QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  QHash<int, QByteArray> roleNames() const override;
  /// The role names of this model (roleNames), also for models that forward its roles.
  static auto RoleNameTable() -> QHash<int, QByteArray>;
  /// Value of @p role for @p item, as data() returns it for a row of the item. A model that
  /// forwards these roles reads the values of an empty row from a default AlbumItem.
  QVariant                roleValue(const AlbumItem& item, int role) const;

  int count() const { return static_cast<int>(rows_.size()); }
  int totalCountInt() const { return static_cast<int>(total_count_); }
  bool hasMore() const { return has_more_; }
  bool loading() const { return loading_; }

  void setHasMore(bool v);
  void setLoading(bool v);

  /// Full reset — emits modelReset. Use for folder/filter/language changes.
  void resetModel(const std::vector<AlbumItem>& items, size_t totalCount);

  /// Start a reset whose rows are installed later by endReplace. Between the two calls the
  /// model keeps exposing the old rows to views; other owners of the same accepted result
  /// install their data in that window.
  void                    beginReplace();
  /// Install @p items and end the reset that beginReplace started. @p hasMore says whether
  /// later rows exist (it is not derived from @p totalCount in the grouped mode).
  void                    endReplace(std::vector<AlbumItem> items, size_t totalCount, bool hasMore);
  /// Install unique producer photo values silently during a reset. Move the thumbnail state
  /// of remaining File IDs into those values. No independent copy of live photo state remains.
  void installItems(std::vector<AlbumItem> items, size_t totalCount, bool hasMore);
  /// Merge producer page values with retained rows through the owner, moving the retained
  /// AlbumItems rather than copying them. Every requested ID must be loaded or supplied.
  void installPageItems(std::vector<AlbumItem> items, const std::vector<sl_element_id_t>& order,
                        size_t totalCount, bool hasMore);
  /// End the reset after other accepted owners are complete, then emit property changes.
  void endReplace();
  /// Scoped read, valid until the next model mutation on the GUI thread.
  [[nodiscard]] auto itemByFile(sl_element_id_t id) const -> const AlbumItem*;
  /// Append producer values on the GUI thread. The optional synchronous callback installs
  /// related owners after the rows are ready and before completion notifications.
  /// It must not throw or change these rows.
  void appendPage(std::vector<AlbumItem> newItems, std::function<void()> install_other_owners = {});

  /**
   * @brief Change the rows in place to the photos @p elementIds in that order, without a model
   *        reset (an import or a delete in the shown result).
   *
   * @details A loaded row whose photo stays keeps its item, with its thumbnail state. Rows of
   * photos that left, and rows that changed their order, are removed in contiguous runs; then
   * the photos that are not loaded are inserted in contiguous runs from @p newItems (keyed by
   * element id). Every id of @p elementIds must be loaded or in @p newItems.
   * The optional synchronous callback installs related owners after the rows are ready and
   * before property completion notifications. It must not throw or change these rows.
   */
  void applyOrder(const std::vector<sl_element_id_t>&                   elementIds,
                  const std::unordered_map<sl_element_id_t, AlbumItem>& newItems, size_t totalCount,
                  bool hasMore, std::function<void()> install_other_owners = {});

  /// Patch thumbnail state for a single row — emits dataChanged.
  void updateThumbnailState(sl_element_id_t elementId, const QString& thumbUrl, bool loading,
                            bool missingSource, const QString& errorText);

  /// Patch rating for the currently loaded row — emits dataChanged for Rating only.
  bool updateRating(sl_element_id_t elementId, image_id_t imageId, int rating);

  /// Patch the color labels and the Delete mark of the loaded row of @p elementId. Emits
  /// dataChanged for ColorLabels and DeleteMark. Returns false when the row is not loaded or did
  /// not change.
  bool updateMarks(sl_element_id_t elementId, image_id_t imageId, ColorLabelMask colorLabels,
                   bool deleteMark);

  /// Patch the edit state of the loaded row of @p elementId: the head commit time of the active
  /// Version (empty when unedited) and its display name. Emits dataChanged for IsEdited,
  /// EditedAt, and EditVersionName. Returns false when the row is not loaded or did not change.
  bool updateEditState(sl_element_id_t elementId, image_id_t imageId,
                       std::optional<std::int64_t> editedAtNs, const QString& versionName);

  /// Patch HDR export marker for the currently loaded row — emits dataChanged for IsHdr only.
  bool updateHdrFlag(sl_element_id_t elementId, image_id_t imageId, bool isHdr);

  /// QML helper: return a QVariantMap for the row at @p index, or empty map.
  Q_INVOKABLE QVariantMap getItemAt(int index) const;

  /// QML helper: return selection payloads for the loaded rows inside an index range.
  Q_INVOKABLE QVariantList getItemsInRange(int firstIndex, int lastIndex) const;

  /// QML helper: return `{elementId, imageId, thumbUrl, thumbLoading}` for the loaded rows
  /// inside an index range. Reads the thumbnail state that the grid delegates show.
  Q_INVOKABLE QVariantList getThumbnailStatesInRange(int firstIndex, int lastIndex) const;

  /// Lookup row index by elementId. Returns -1 if not found.
  Q_INVOKABLE int rowByElementId(uint elementId) const;

  /// Raw access for library/controller collaborators.
  const std::vector<AlbumItem>& items() const { return rows_; }
  size_t totalCount() const { return total_count_; }

 signals:
  void countChanged();
  void totalCountChanged();
  void hasMoreChanged();
  void loadingChanged();
  void thumbnailUpdated(uint elementId, const QString& thumbUrl, bool loading, bool missingSource,
                        const QString& errorText);

 private:
  bool                   replace_total_changed_ = false;
  bool                   replace_more_changed_  = false;
  void rebuildElementIdIndex();
  /// Move existing thumbnail scalars into fresh producer values before replacing photo rows.
  void                   preserveThumbnailState(std::vector<AlbumItem>& items);
  /// Install final owner-produced row values without another preservation pass or signal.
  void                   installRows(std::vector<AlbumItem> items, size_t totalCount, bool hasMore);

  std::vector<AlbumItem> rows_{};
  std::unordered_map<sl_element_id_t, int> element_id_to_row_{};
  size_t total_count_ = 0;
  bool has_more_ = false;
  bool loading_ = false;
  bool                                     replacing_   = false;
};

}  // namespace alcedo::ui
