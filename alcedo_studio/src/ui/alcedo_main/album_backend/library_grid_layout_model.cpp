//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/library_grid_layout_model.hpp"

#include <qqml.h>

#include <QString>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace altraw::ui {
namespace {

const QList<int> kTileRoles{LibraryGridLayoutModel::TileX, LibraryGridLayoutModel::TileY,
                            LibraryGridLayoutModel::TileWidth, LibraryGridLayoutModel::TileHeight};

auto             Finite(qreal value) -> qreal { return std::isfinite(value) ? value : 0.0; }

auto ClampedGeometry(qreal viewWidth, qreal rowHeight, qreal spacing, qreal captionHeight)
    -> JustifiedLayoutGeometry {
  return JustifiedLayoutGeometry{
      std::max<qreal>(0.0, Finite(viewWidth)), std::max<qreal>(0.0, Finite(rowHeight)),
      std::max<qreal>(0.0, Finite(spacing)), std::max<qreal>(0.0, Finite(captionHeight))};
}

auto ClampedClassicGeometry(qreal viewWidth, qreal cellWidth, qreal cellHeight, qreal cellGap)
    -> ClassicGridGeometry {
  return ClassicGridGeometry{
      std::max<qreal>(0.0, Finite(viewWidth)), std::max<qreal>(0.0, Finite(cellWidth)),
      std::max<qreal>(0.0, Finite(cellHeight)), std::max<qreal>(0.0, Finite(cellGap))};
}

}  // namespace

LibraryGridLayoutModel::LibraryGridLayoutModel(QObject* parent) : QAbstractListModel(parent) {}

int LibraryGridLayoutModel::rowCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : static_cast<int>(slot_photo_.size());
}

int LibraryGridLayoutModel::slotOfIndex(int index) const {
  if (index < first_ || index >= first_ + window_count_) {
    return -1;
  }
  return window_slot_[static_cast<size_t>(index - first_)];
}

auto LibraryGridLayoutModel::TileAt(int index) const -> std::optional<JustifiedTileRect> {
  return classic_ ? grid_.TileRect(index) : layout_.TileRect(index);
}

auto LibraryGridLayoutModel::IndexRangeAt(double y0, double y1) const
    -> JustifiedRowLayout::IndexRange {
  return classic_ ? grid_.IndexRangeForY(y0, y1) : layout_.IndexRangeForY(y0, y1);
}

auto LibraryGridLayoutModel::RowPitch() const -> double {
  return classic_ ? grid_.geometry().cell_height
                  : geometry_.row_height + geometry_.caption_height + geometry_.spacing;
}

QVariant LibraryGridLayoutModel::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) {
    return {};
  }
  const int source_row = slot_photo_[static_cast<size_t>(index.row())];
  if (role == PhotoIndex) {
    return source_row;
  }
  if (role == TileX || role == TileY || role == TileWidth || role == TileHeight) {
    const auto tile = source_row >= 0 ? TileAt(source_row) : std::nullopt;
    if (!tile.has_value()) {
      return 0.0;
    }
    switch (role) {
      case TileX:
        return tile->x;
      case TileY:
        return tile->y;
      case TileWidth:
        return tile->width;
      default:
        return tile->height;
    }
  }
  auto* model = sourceModel();
  if (!model) {
    return {};
  }
  if (source_row < 0) {
    // An empty slot: typed values, so that the required properties of its delegate stay valid.
    if (role == LibraryDisplayModel::OccurrenceKey) {
      return QString{};
    }
    static const AlbumItem kEmptyItem{};
    return AlbumThumbnailModel::roleValue(kEmptyItem, role);
  }
  return model->data(model->index(source_row, 0), role);
}

QHash<int, QByteArray> LibraryGridLayoutModel::roleNames() const {
  auto names = source_ ? source_->roleNames() : AlbumThumbnailModel::RoleNameTable();
  names.insert(PhotoIndex, "photoIndex");
  names.insert(TileX, "tileX");
  names.insert(TileY, "tileY");
  names.insert(TileWidth, "tileWidth");
  names.insert(TileHeight, "tileHeight");
  return names;
}

auto LibraryGridLayoutModel::sourceModel() const -> QAbstractListModel* { return source_.data(); }

void LibraryGridLayoutModel::setSource(QObject* source) {
  auto* model = qobject_cast<QAbstractListModel*>(source);
  if (model == source_.data()) {
    return;
  }
  for (const auto& connection : source_connections_) {
    QObject::disconnect(connection);
  }
  source_connections_.clear();
  DropSlotHold();
  beginResetModel();
  source_ = model;
  if (model) {
    source_connections_ = {
        connect(model, &QAbstractItemModel::modelAboutToBeReset, this,
                [this]() { beginResetModel(); }),
        connect(model, &QAbstractItemModel::modelReset, this,
                &LibraryGridLayoutModel::OnSourceReset),
        connect(model, &QAbstractItemModel::rowsInserted, this,
                &LibraryGridLayoutModel::OnSourceRowsInserted),
        connect(model, &QAbstractItemModel::rowsRemoved, this,
                &LibraryGridLayoutModel::OnSourceRowsRemoved),
        connect(model, &QAbstractItemModel::dataChanged, this,
                &LibraryGridLayoutModel::OnSourceDataChanged),
    };
  }
  if (auto* photos = qobject_cast<AlbumThumbnailModel*>(model))
    source_connections_.push_back(
        connect(photos, &AlbumThumbnailModel::totalCountChanged, this, [this] {
          ++tiles_revision_;
          emit tilesChanged();
        }));
  RebuildLayout();
  PlaceWindowInOrder();
  endResetModel();
  ++tiles_revision_;
  emit sourceChanged();
  emit tilesChanged();
  emit windowChanged();
}

int LibraryGridLayoutModel::SourceCount() const {
  if (const auto* display = qobject_cast<LibraryDisplayModel*>(source_.data()))
    return static_cast<int>(display->LoadedEnd());
  return source_ ? source_->rowCount() : 0;
}

auto LibraryGridLayoutModel::AspectRatioAt(int source_row) const -> double {
  auto* model = sourceModel();
  if (!model || source_row < 0 || source_row >= SourceCount()) {
    return 0.0;
  }
  return model->data(model->index(source_row), AlbumThumbnailModel::AspectRatio).toDouble();
}

auto LibraryGridLayoutModel::AspectRatios(int first, int last) const -> std::vector<double> {
  std::vector<double> out;
  if (last < first) {
    return out;
  }
  out.reserve(static_cast<size_t>(last - first + 1));
  for (int row = first; row <= last; ++row) {
    out.push_back(AspectRatioAt(row));
  }
  return out;
}

void LibraryGridLayoutModel::RebuildLayout() {
  auto* model = sourceModel();
  // The classic cells cover every occurrence of the source; the justified rows its loaded ones.
  grid_.SetItemCount(model ? model->rowCount() : 0);
  layout_.Reset(model && !classic_ ? AspectRatios(0, SourceCount() - 1) : std::vector<double>{});
}

void LibraryGridLayoutModel::setClassic(bool classic) {
  if (classic == classic_) {
    return;
  }
  classic_ = classic;
  DropSlotHold();
  beginResetModel();
  RebuildLayout();
  PlaceWindowInOrder();
  endResetModel();
  ++tiles_revision_;
  emit geometryChanged();
  emit tilesChanged();
  emit windowChanged();
}

void LibraryGridLayoutModel::ApplyGeometry(const JustifiedLayoutGeometry& geometry) {
  if (!layout_.SetGeometry(geometry)) {
    return;
  }
  geometry_ = geometry;
  emit geometryChanged();
  if (!classic_) {
    UpdateWindow(WindowChange::kTiles);
  }
}

void LibraryGridLayoutModel::ApplyClassicGeometry(const ClassicGridGeometry& geometry) {
  if (!grid_.SetGeometry(geometry)) {
    return;
  }
  emit geometryChanged();
  if (classic_) {
    UpdateWindow(WindowChange::kTiles);
  }
}

void LibraryGridLayoutModel::setViewWidth(qreal value) {
  auto geometry       = geometry_;
  geometry.view_width = std::max<qreal>(0.0, Finite(value));
  ApplyGeometry(geometry);
  auto cells       = grid_.geometry();
  cells.view_width = geometry.view_width;
  ApplyClassicGeometry(cells);
}

void LibraryGridLayoutModel::setRowHeight(qreal value) {
  auto geometry       = geometry_;
  geometry.row_height = std::max<qreal>(0.0, Finite(value));
  ApplyGeometry(geometry);
}

void LibraryGridLayoutModel::setSpacing(qreal value) {
  auto geometry    = geometry_;
  geometry.spacing = std::max<qreal>(0.0, Finite(value));
  ApplyGeometry(geometry);
}

void LibraryGridLayoutModel::setCaptionHeight(qreal value) {
  auto geometry           = geometry_;
  geometry.caption_height = std::max<qreal>(0.0, Finite(value));
  ApplyGeometry(geometry);
}

void LibraryGridLayoutModel::setGeometry(qreal viewWidth, qreal rowHeight, qreal spacing,
                                         qreal captionHeight) {
  ApplyGeometry(ClampedGeometry(viewWidth, rowHeight, spacing, captionHeight));
}

void LibraryGridLayoutModel::setClassicGeometry(qreal viewWidth, qreal cellWidth, qreal cellHeight,
                                                qreal cellGap) {
  ApplyClassicGeometry(ClampedClassicGeometry(viewWidth, cellWidth, cellHeight, cellGap));
}

qreal LibraryGridLayoutModel::setGeometryAnchored(qreal viewWidth, qreal rowHeight, qreal spacing,
                                                  qreal captionHeight, int anchorIndex,
                                                  qreal anchorFraction, qreal anchorViewportY) {
  const auto geometry      = ClampedGeometry(viewWidth, rowHeight, spacing, captionHeight);
  const bool tiles_changed = layout_.SetGeometry(geometry);
  if (tiles_changed) {
    geometry_ = geometry;
    emit geometryChanged();
  }
  qreal y = viewport_y_;
  if (const auto tile = layout_.TileRect(anchorIndex); tile.has_value()) {
    y = tile->y + std::clamp<qreal>(Finite(anchorFraction), 0.0, 1.0) * tile->height -
        Finite(anchorViewportY);
  }
  y = std::clamp<qreal>(y, 0.0, std::max<qreal>(0.0, contentHeight() - viewport_height_));
  if (y != viewport_y_) {
    viewport_y_ = y;
    emit viewportChanged();
  }
  UpdateWindow(tiles_changed ? WindowChange::kTiles : WindowChange::kViewport);
  return viewport_y_;
}

qreal LibraryGridLayoutModel::setClassicGeometryAnchored(qreal viewWidth, qreal cellWidth,
                                                         qreal cellHeight, qreal cellGap,
                                                         int anchorIndex, qreal anchorFraction,
                                                         qreal anchorViewportY) {
  const bool tiles_changed =
      grid_.SetGeometry(ClampedClassicGeometry(viewWidth, cellWidth, cellHeight, cellGap));
  if (tiles_changed) {
    emit geometryChanged();
  }
  qreal y = viewport_y_;
  if (const auto tile = grid_.TileRect(anchorIndex); tile.has_value()) {
    y = tile->y + std::clamp<qreal>(Finite(anchorFraction), 0.0, 1.0) * tile->height -
        Finite(anchorViewportY);
  }
  y = std::clamp<qreal>(y, 0.0, std::max<qreal>(0.0, contentHeight() - viewport_height_));
  if (y != viewport_y_) {
    viewport_y_ = y;
    emit viewportChanged();
  }
  UpdateWindow(tiles_changed ? WindowChange::kTiles : WindowChange::kViewport);
  return viewport_y_;
}

void LibraryGridLayoutModel::setViewportY(qreal value) {
  value = Finite(value);
  if (value == viewport_y_) {
    return;
  }
  viewport_y_ = value;
  emit viewportChanged();
  UpdateWindow(WindowChange::kViewport);
}

void LibraryGridLayoutModel::setViewportHeight(qreal value) {
  value = std::max<qreal>(0.0, Finite(value));
  if (value == viewport_height_) {
    return;
  }
  viewport_height_ = value;
  emit viewportChanged();
  UpdateWindow(WindowChange::kViewport);
}

void LibraryGridLayoutModel::setOverscan(qreal value) {
  value = std::max<qreal>(0.0, Finite(value));
  if (value == overscan_) {
    return;
  }
  overscan_ = value;
  emit viewportChanged();
  UpdateWindow(WindowChange::kViewport);
}

void LibraryGridLayoutModel::setMarkedPhotosOnly(bool value) {
  if (value == marked_photos_only_) {
    return;
  }
  marked_photos_only_ = value;
  if (slots_held_) {
    // releaseSlots makes the slots again.
    held_reset_ = true;
    emit markedPhotosChanged();
    return;
  }
  // The delegates of the photos without a mark go with the level that shows no text, and come
  // back with a level that shows text: the slots are made again.
  beginResetModel();
  PlaceWindowInOrder();
  endResetModel();
  emit markedPhotosChanged();
  emit windowChanged();
}

void LibraryGridLayoutModel::setMarkedElementIds(const QVariantMap& ids) {
  if (ids == marked_element_ids_) {
    return;
  }
  marked_element_ids_ = ids;
  emit markedPhotosChanged();
  if (marked_photos_only_) {
    UpdateWindow(WindowChange::kViewport);
  }
}

auto LibraryGridLayoutModel::WantsSlot(int photo) const -> bool {
  if (!marked_photos_only_) {
    return true;
  }
  auto* model = sourceModel();
  if (!model || photo < 0 || photo >= model->rowCount()) {
    return false;
  }
  const auto index = model->index(photo, 0);
  if (model->data(index, AlbumThumbnailModel::IsEdited).toBool() ||
      model->data(index, LibraryDisplayModel::StackTotal).toLongLong() > 1) {
    return true;
  }
  const auto element_id = model->data(index, AlbumThumbnailModel::ElementId).toUInt();
  return element_id != 0 && marked_element_ids_.contains(QString::number(element_id));
}

auto LibraryGridLayoutModel::contentHeight() const -> qreal {
  auto* model = sourceModel();
  if (!model) {
    return 0.0;
  }
  const int total = std::max(model->rowCount(), model->property("totalCount").toInt());
  return classic_ ? grid_.HeightOf(total) : layout_.EstimatedHeight(total);
}

auto LibraryGridLayoutModel::loadedHeight() const -> qreal {
  return classic_ ? grid_.HeightOf(SourceCount()) : layout_.LoadedHeight();
}

auto LibraryGridLayoutModel::layoutRowCount() const -> int {
  return classic_ ? (grid_.Usable() ? grid_.RowCount() : 0)
                  : static_cast<int>(layout_.rows().size());
}

auto LibraryGridLayoutModel::WantedWindow() const -> JustifiedRowLayout::IndexRange {
  if (viewport_height_ <= 0.0) {
    return {};
  }
  return IndexRangeAt(viewport_y_ - overscan_, viewport_y_ + viewport_height_ + overscan_);
}

void LibraryGridLayoutModel::PlaceWindowInOrder() {
  const auto wanted = WantedWindow();
  window_count_     = std::max(0, wanted.last - wanted.first + 1);
  first_            = window_count_ > 0 ? wanted.first : 0;
  slot_photo_.clear();
  window_slot_.assign(static_cast<size_t>(window_count_), -1);
  std::vector<int> photos;
  for (int i = 0; i < window_count_; ++i) {
    if (WantsSlot(first_ + i)) {
      photos.push_back(first_ + i);
    }
  }
  const bool pending = ChooseSlotPhotos(photos);
  for (const int photo : photos) {
    window_slot_[static_cast<size_t>(photo - first_)] = static_cast<int>(slot_photo_.size());
    slot_photo_.push_back(photo);
  }
  SetSlotsPending(pending);
}

auto LibraryGridLayoutModel::ChooseSlotPhotos(std::vector<int>& photos) const -> bool {
  if (fill_budget_ < 0 || static_cast<int>(photos.size()) <= fill_budget_) {
    return false;
  }
  // The photos nearest the middle of the viewport first: by row distance, then by column.
  const double middle_y = viewport_y_ + viewport_height_ / 2.0;
  const double middle_x = (classic_ ? grid_.geometry().view_width : geometry_.view_width) / 2.0;
  const auto   distance = [&](int photo) {
    const auto tile = TileAt(photo);
    if (!tile.has_value()) {
      return std::pair<double, double>{1e300, 1e300};
    }
    return std::pair<double, double>{std::abs(tile->y + tile->height / 2.0 - middle_y),
                                      std::abs(tile->x + tile->width / 2.0 - middle_x)};
  };
  std::vector<std::pair<std::pair<double, double>, int>> order;
  order.reserve(photos.size());
  for (const int photo : photos) {
    order.emplace_back(distance(photo), photo);
  }
  std::partial_sort(order.begin(), order.begin() + fill_budget_, order.end());
  photos.clear();
  for (int i = 0; i < fill_budget_; ++i) {
    photos.push_back(order[static_cast<size_t>(i)].second);
  }
  std::sort(photos.begin(), photos.end());
  return true;
}

void LibraryGridLayoutModel::SetSlotsPending(bool value) {
  if (value == slots_pending_) {
    return;
  }
  slots_pending_ = value;
  emit slotsPendingChanged();
}

void LibraryGridLayoutModel::holdSlots() {
  if (slots_held_) {
    return;
  }
  slots_held_ = true;
  held_change_.reset();
  held_reset_ = false;
  emit slotsHeldChanged();
}

void LibraryGridLayoutModel::releaseSlots(int budget) {
  if (!slots_held_) {
    return;
  }
  const auto change = held_change_;
  const bool reset  = held_reset_;
  DropSlotHold();
  fill_budget_ = budget;
  if (reset) {
    beginResetModel();
    PlaceWindowInOrder();
    endResetModel();
    emit windowChanged();
  } else if (change.has_value() || slots_pending_) {
    UpdateWindow(change.value_or(WindowChange::kViewport));
  }
  fill_budget_ = -1;
}

void LibraryGridLayoutModel::fillSlots(int budget) {
  if (!slots_pending_ || slots_held_) {
    return;
  }
  fill_budget_ = std::max(0, budget);
  UpdateWindow(WindowChange::kViewport);
  fill_budget_ = -1;
}

void LibraryGridLayoutModel::DropSlotHold() {
  if (!slots_held_) {
    return;
  }
  slots_held_ = false;
  held_change_.reset();
  held_reset_ = false;
  emit slotsHeldChanged();
}

void LibraryGridLayoutModel::UpdateWindow(WindowChange change) {
  if (slots_held_) {
    if (change != WindowChange::kPhotos) {
      // The queries answer for the new tiles; the slots and their tile roles wait.
      held_change_ = held_change_.has_value() ? std::max(*held_change_, change) : change;
      if (change != WindowChange::kViewport) {
        ++tiles_revision_;
        emit tilesChanged();
      }
      return;
    }
    // An index can name another photo: the slots follow the source at once.
    DropSlotHold();
  }
  const auto wanted    = WantedWindow();
  const int  new_count = std::max(0, wanted.last - wanted.first + 1);
  const int  new_first = new_count > 0 ? wanted.first : 0;
  const int  old_first = first_;
  const int  old_count = window_count_;
  const int  old_slots = rowCount();
  const auto finish    = [&]() {
    if (old_first != first_ || old_count != window_count_) {
      emit windowChanged();
    }
    if (change != WindowChange::kViewport) {
      ++tiles_revision_;
      emit tilesChanged();
    }
  };

  std::vector<char> wants(static_cast<size_t>(new_count), 0);
  int               wanted_slots = 0;
  for (int i = 0; i < new_count; ++i) {
    if (WantsSlot(new_first + i)) {
      wants[static_cast<size_t>(i)] = 1;
      ++wanted_slots;
    }
  }
  // A layout or source change that leaves fewer than half of the slots in use removes the slots
  // from the used count on; a photo in a removed slot moves to a kept one.
  const bool shrink        = change != WindowChange::kViewport && wanted_slots < old_slots / 2;
  const int  kept_slots    = shrink ? wanted_slots : old_slots;
  const auto in_new_window = [&](int photo) {
    return photo >= new_first && photo < new_first + new_count &&
           wants[static_cast<size_t>(photo - new_first)] != 0;
  };
  // A photo that leaves (or whose slot is removed) empties its slot; a photo that stays keeps it.
  std::vector<char> photo_changed(static_cast<size_t>(old_slots), 0);
  std::vector<int>  next_window_slot(static_cast<size_t>(new_count), -1);
  for (int slot = 0; slot < old_slots; ++slot) {
    const int photo = slot_photo_[static_cast<size_t>(slot)];
    if (photo < 0) continue;
    if (in_new_window(photo) && slot < kept_slots) {
      next_window_slot[static_cast<size_t>(photo - new_first)] = slot;
    } else {
      slot_photo_[static_cast<size_t>(slot)]   = -1;
      photo_changed[static_cast<size_t>(slot)] = 1;
    }
  }
  // A photo without a slot takes the lowest empty kept slot, or a new slot after the last one.
  // Under a fill budget only some of them do; the others wait for fillSlots.
  std::vector<int> unslotted;
  for (int photo = new_first; photo < new_first + new_count; ++photo) {
    if (next_window_slot[static_cast<size_t>(photo - new_first)] < 0 &&
        wants[static_cast<size_t>(photo - new_first)] != 0) {
      unslotted.push_back(photo);
    }
  }
  const bool       pending = ChooseSlotPhotos(unslotted);
  std::vector<int> empty_slots;
  for (int slot = 0; slot < kept_slots; ++slot) {
    if (slot_photo_[static_cast<size_t>(slot)] < 0) {
      empty_slots.push_back(slot);
    }
  }
  size_t           next_empty = 0;
  std::vector<int> appended;
  for (const int photo : unslotted) {
    auto& slot = next_window_slot[static_cast<size_t>(photo - new_first)];
    if (next_empty < empty_slots.size()) {
      slot                                     = empty_slots[next_empty++];
      slot_photo_[static_cast<size_t>(slot)]   = photo;
      photo_changed[static_cast<size_t>(slot)] = 1;
    } else {
      slot = old_slots + static_cast<int>(appended.size());
      appended.push_back(photo);
    }
  }
  const auto set_window = [&]() {
    first_        = new_first;
    window_count_ = new_count;
    window_slot_  = std::move(next_window_slot);
    slot_photo_.resize(static_cast<size_t>(kept_slots));
    slot_photo_.insert(slot_photo_.end(), appended.begin(), appended.end());
  };
  if (kept_slots < old_slots) {
    beginRemoveRows(QModelIndex(), kept_slots, old_slots - 1);
    set_window();
    endRemoveRows();
  } else if (!appended.empty()) {
    beginInsertRows(QModelIndex(), old_slots, old_slots + static_cast<int>(appended.size()) - 1);
    set_window();
    endInsertRows();
  } else {
    set_window();
  }

  // Slots that existed before and stay: every role when the photo of the slot changed (or an
  // index can name another photo), the tile roles when only the tiles moved, nothing otherwise.
  // Runs of slots with the same notification share one dataChanged.
  enum class Notify { kNone, kTiles, kAll };
  const auto notify_of = [&](int slot) {
    const bool has_photo = slot_photo_[static_cast<size_t>(slot)] >= 0;
    if (photo_changed[static_cast<size_t>(slot)] != 0 || change == WindowChange::kPhotos) {
      return Notify::kAll;
    }
    return change == WindowChange::kTiles && has_photo ? Notify::kTiles : Notify::kNone;
  };
  const int notified  = std::min(old_slots, kept_slots);
  int       run_first = 0;
  Notify    run       = Notify::kNone;
  for (int slot = 0; slot <= notified; ++slot) {
    const Notify notify = slot < notified ? notify_of(slot) : Notify::kNone;
    if (slot < notified && notify == run) {
      continue;
    }
    if (run != Notify::kNone && slot > run_first) {
      emit dataChanged(index(run_first, 0), index(slot - 1, 0),
                       run == Notify::kTiles ? kTileRoles : QList<int>{});
    }
    run_first = slot;
    run       = notify;
  }
  SetSlotsPending(pending);
  finish();
}

void LibraryGridLayoutModel::OnSourceReset() {
  DropSlotHold();
  RebuildLayout();
  // A reset installs another result (a filter, a search, a collection), which shows from its
  // first photo. The old viewport can lie below the end of a shorter result, where the window
  // has no photo.
  const bool viewport_moved = viewport_y_ != 0.0;
  viewport_y_               = 0.0;
  PlaceWindowInOrder();
  endResetModel();
  ++tiles_revision_;
  emit tilesChanged();
  emit windowChanged();
  if (viewport_moved) {
    emit viewportChanged();
    emit viewportReset();
  }
}

void LibraryGridLayoutModel::OnSourceRowsInserted(const QModelIndex& parent, int first, int last) {
  if (parent.isValid() || last < first) {
    return;
  }
  const int count = last - first + 1;
  for (auto& photo : slot_photo_) {
    if (photo >= first) photo += count;
  }
  if (classic_) {
    grid_.SetItemCount(sourceModel()->rowCount());
  } else if (qobject_cast<LibraryDisplayModel*>(source_.data())) {
    layout_.Reset(AspectRatios(0, SourceCount() - 1));
  } else {
    layout_.Insert(first, AspectRatios(first, last));
  }
  UpdateWindow(WindowChange::kPhotos);
}

void LibraryGridLayoutModel::OnSourceRowsRemoved(const QModelIndex& parent, int first, int last) {
  if (parent.isValid() || last < first) {
    return;
  }
  const int count = last - first + 1;
  for (auto& photo : slot_photo_) {
    if (photo >= first) photo = photo <= last ? -1 : photo - count;
  }
  if (classic_) {
    grid_.SetItemCount(sourceModel()->rowCount());
  } else if (qobject_cast<LibraryDisplayModel*>(source_.data())) {
    layout_.Reset(AspectRatios(0, SourceCount() - 1));
  } else {
    layout_.Remove(first, count);
  }
  UpdateWindow(WindowChange::kPhotos);
}

void LibraryGridLayoutModel::OnSourceDataChanged(const QModelIndex& top_left,
                                                 const QModelIndex& bottom_right,
                                                 const QList<int>&  roles) {
  if (!top_left.isValid() || !bottom_right.isValid()) {
    return;
  }
  if (roles.isEmpty() && qobject_cast<LibraryDisplayModel*>(source_.data())) {
    // A page publication can replace or evict many photos at once. Reflow them together.
    RebuildLayout();
    UpdateWindow(WindowChange::kPhotos);
    return;
  }
  const int first         = top_left.row();
  const int last          = bottom_right.row();
  bool      tiles_changed = false;
  if (!classic_) {
    // Display pages change within a model whose row count already includes unloaded rows.
    // Grow only the scalar geometry buffer when its loaded extent advances.
    const int loaded = SourceCount();
    if (loaded > layout_.ItemCount()) {
      layout_.Append(AspectRatios(layout_.ItemCount(), loaded - 1));
      tiles_changed = true;
    } else if (loaded < layout_.ItemCount()) {
      layout_.Remove(loaded, layout_.ItemCount() - loaded);
      tiles_changed = true;
    }
    if (roles.isEmpty() || roles.contains(AlbumThumbnailModel::AspectRatio)) {
      for (int row = first; row <= std::min(last, loaded - 1); ++row) {
        tiles_changed = layout_.SetAspectRatio(row, AspectRatioAt(row)) || tiles_changed;
      }
    }
  }
  // The slots of the photos of the window in the range, by runs of consecutive slots.
  const int forwarded_first = std::max(first, first_);
  const int forwarded_last  = std::min(last, first_ + window_count_ - 1);
  int       run_first       = -1;
  int       run_last        = -1;
  for (int photo = forwarded_first; photo <= forwarded_last; ++photo) {
    const int slot = window_slot_[static_cast<size_t>(photo - first_)];
    if (slot < 0) {
      continue;
    }
    if (run_first >= 0 && slot == run_last + 1) {
      run_last = slot;
      continue;
    }
    if (run_first >= 0) {
      emit dataChanged(index(run_first, 0), index(run_last, 0), roles);
    }
    run_first = slot;
    run_last  = slot;
  }
  if (run_first >= 0) {
    emit dataChanged(index(run_first, 0), index(run_last, 0), roles);
  }
  if (tiles_changed) {
    UpdateWindow(WindowChange::kTiles);
  } else if (marked_photos_only_ &&
             (roles.isEmpty() || roles.contains(AlbumThumbnailModel::IsEdited))) {
    // An edit mark that comes or goes gives or takes the slot of its photo.
    UpdateWindow(WindowChange::kViewport);
  }
}

QRectF LibraryGridLayoutModel::tileRect(int index) const {
  const auto tile = TileAt(index);
  return tile.has_value() ? QRectF(tile->x, tile->y, tile->width, tile->height) : QRectF{};
}

int LibraryGridLayoutModel::indexAt(qreal x, qreal y) const {
  return classic_ ? grid_.IndexAt(x, y) : layout_.IndexAt(x, y);
}

int LibraryGridLayoutModel::nearestIndex(qreal x, qreal y) const {
  return classic_ ? grid_.NearestIndex(x, y) : layout_.NearestIndex(x, y);
}

QVariantList LibraryGridLayoutModel::indicesInRect(qreal x, qreal y, qreal width,
                                                   qreal height) const {
  QVariantList out;
  const auto   indices = classic_ ? grid_.IndicesInRect(x, y, x + width, y + height)
                                  : layout_.IndicesInRect(x, y, x + width, y + height);
  for (const int index : indices) {
    out.push_back(index);
  }
  return out;
}

qreal LibraryGridLayoutModel::rowTopOfIndex(int index) const {
  return classic_ ? grid_.RowTop(index) : layout_.EstimatedRowTop(index);
}

int LibraryGridLayoutModel::indexAtY(qreal y) const {
  return classic_ ? grid_.IndexAtY(y) : layout_.EstimatedIndexAtY(y);
}

QVariantMap LibraryGridLayoutModel::indexRangeForY(qreal y0, qreal y1) const {
  const auto range = IndexRangeAt(y0, y1);
  return QVariantMap{{QStringLiteral("first"), range.first}, {QStringLiteral("last"), range.last}};
}

void RegisterLibraryGridLayoutQmlType() {
  qmlRegisterType<LibraryGridLayoutModel>("Alcedo.Main", 1, 0, "LibraryGridLayoutModel");
}

}  // namespace altraw::ui
