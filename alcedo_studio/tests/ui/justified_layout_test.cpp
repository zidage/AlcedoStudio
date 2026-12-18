//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// Justified-rows Library layout (issue 745): the row geometry of JustifiedRowLayout, the window
// of LibraryGridLayoutModel over an AlbumThumbnailModel, and the stored layout choice of
// LibraryViewPreferences. Also the color label names of LibraryViewPreferences (issue 770).

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QRectF>
#include <QSettings>
#include <QSignalSpy>
#include <QStringList>
#include <QTemporaryDir>
#include <QTranslator>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <set>
#include <unordered_map>
#include <vector>

#include "ui/alcedo_main/album_backend/album_thumbnail_model.hpp"
#include "ui/alcedo_main/album_backend/album_types.hpp"
#include "ui/alcedo_main/album_backend/library_grid_layout_model.hpp"
#include "ui/alcedo_main/album_backend/justified_row_layout.hpp"
#include "ui/alcedo_main/album_backend/library_view_preferences.hpp"
#include "ui/alcedo_main/i18n.hpp"

namespace altraw::ui::test {
namespace {

constexpr double kWidth   = 1000.0;
constexpr double kTarget  = 200.0;
constexpr double kSpacing = 8.0;
constexpr double kCaption = 22.0;

auto Geometry(double width = kWidth, double target = kTarget) -> JustifiedLayoutGeometry {
  return JustifiedLayoutGeometry{width, target, kSpacing, kCaption};
}

/// Landscape, portrait, square, and panorama photos in a repeating order.
auto MixedAspectRatios(int count) -> std::vector<double> {
  const std::vector<double> pattern{1.5, 2.0 / 3.0, 1.0, 16.0 / 9.0, 0.75, 3.0, 1.5, 4.0 / 5.0};
  std::vector<double>       out;
  for (int i = 0; i < count; ++i) {
    out.push_back(pattern[static_cast<size_t>(i) % pattern.size()]);
  }
  return out;
}

auto Items(const std::vector<double>& aspect_ratios, int first_id = 1) -> std::vector<AlbumItem> {
  std::vector<AlbumItem> items;
  for (size_t i = 0; i < aspect_ratios.size(); ++i) {
    AlbumItem item;
    item.element_id   = static_cast<sl_element_id_t>(first_id + static_cast<int>(i));
    item.file_id      = item.element_id;
    item.image_id     = static_cast<image_id_t>(1000 + first_id + static_cast<int>(i));
    item.file_name    = QStringLiteral("photo-%1.dng").arg(item.element_id);
    item.aspect_ratio = aspect_ratios[i];
    items.push_back(item);
  }
  return items;
}

/// Every complete row: one photo height for all its tiles, tiles from x 0 to the view width
/// with kSpacing gaps, and tile widths in the ratio of the photo aspect ratios.
void ExpectJustifiedRows(const JustifiedRowLayout& layout, const std::vector<double>& aspects) {
  ASSERT_FALSE(layout.rows().empty());
  for (const auto& row : layout.rows()) {
    double x = 0.0;
    for (int k = 0; k < row.count; ++k) {
      const int  index = row.first + k;
      const auto tile  = layout.TileRect(index);
      ASSERT_TRUE(tile.has_value()) << index;
      EXPECT_DOUBLE_EQ(tile->y, row.top) << index;
      EXPECT_DOUBLE_EQ(tile->height, row.photo_height + kCaption) << index;
      EXPECT_NEAR(tile->x, x, 1e-6) << index;
      x = tile->x + tile->width + kSpacing;
      if (row.complete) {
        EXPECT_NEAR(
            tile->width / row.photo_height,
            std::clamp(aspects[static_cast<size_t>(index)], JustifiedRowLayout::kMinAspectRatio,
                       JustifiedRowLayout::kMaxAspectRatio),
            1e-6)
            << index;
      }
    }
    if (row.complete) {
      EXPECT_NEAR(x - kSpacing, kWidth, 1e-6) << "row of photo " << row.first;
    }
  }
}

TEST(JustifiedRowLayoutTest, CompleteRowsFillTheViewWidthWithOneHeightAndAspectProportionalTiles) {
  const auto         aspects = MixedAspectRatios(40);
  JustifiedRowLayout layout;
  layout.SetGeometry(Geometry());
  layout.Reset(aspects);

  ExpectJustifiedRows(layout, aspects);
  int laid_out = 0;
  for (const auto& row : layout.rows()) {
    laid_out += row.count;
    EXPECT_GE(row.photo_height, kTarget * JustifiedRowLayout::kMinRowHeightRatio);
    EXPECT_LE(row.photo_height, kTarget * JustifiedRowLayout::kMaxRowHeightRatio);
  }
  EXPECT_EQ(laid_out, 40);
  // Rows follow each other with one gap.
  for (size_t r = 1; r < layout.rows().size(); ++r) {
    const auto& previous = layout.rows()[r - 1];
    EXPECT_DOUBLE_EQ(layout.rows()[r].top,
                     previous.top + previous.photo_height + kCaption + kSpacing);
  }
  // The last row continues with the next page: target height, from the left edge.
  EXPECT_FALSE(layout.rows().back().complete);
  EXPECT_DOUBLE_EQ(layout.rows().back().photo_height, kTarget);
}

TEST(JustifiedRowLayoutTest, AppendedPageLaysOutOnlyTheLastRowAndTheRowsAfterIt) {
  const auto         aspects = MixedAspectRatios(60);
  JustifiedRowLayout layout;
  layout.SetGeometry(Geometry());
  layout.Reset(std::vector<double>(aspects.begin(), aspects.begin() + 30));
  const auto rows_before = layout.rows();
  ASSERT_GE(rows_before.size(), 2U);

  layout.Append(std::vector<double>(aspects.begin() + 30, aspects.end()));
  EXPECT_EQ(layout.first_changed_row(), static_cast<int>(rows_before.size()) - 1);
  for (size_t r = 0; r + 1 < rows_before.size(); ++r) {
    EXPECT_EQ(layout.rows()[r].first, rows_before[r].first);
    EXPECT_EQ(layout.rows()[r].count, rows_before[r].count);
    EXPECT_DOUBLE_EQ(layout.rows()[r].photo_height, rows_before[r].photo_height);
  }

  // The same photos in one page give the same rows.
  JustifiedRowLayout whole;
  whole.SetGeometry(Geometry());
  whole.Reset(aspects);
  ASSERT_EQ(whole.rows().size(), layout.rows().size());
  for (size_t r = 0; r < whole.rows().size(); ++r) {
    EXPECT_EQ(whole.rows()[r].first, layout.rows()[r].first);
    EXPECT_DOUBLE_EQ(whole.rows()[r].photo_height, layout.rows()[r].photo_height);
  }
}

TEST(JustifiedRowLayoutTest, InsertLaysOutFromTheRowOfTheInsertedPhoto) {
  const auto         aspects = MixedAspectRatios(40);
  JustifiedRowLayout layout;
  layout.SetGeometry(Geometry());
  layout.Reset(aspects);
  const auto rows_before = layout.rows();
  const int  row         = layout.RowOfIndex(20);
  ASSERT_GT(row, 0);

  layout.Insert(20, {1.0, 1.0});
  EXPECT_EQ(layout.first_changed_row(), row);
  for (int r = 0; r < row; ++r) {
    EXPECT_EQ(layout.rows()[static_cast<size_t>(r)].first,
              rows_before[static_cast<size_t>(r)].first);
  }
  EXPECT_EQ(layout.ItemCount(), 42);
  layout.Remove(20, 2);
  ASSERT_EQ(layout.rows().size(), rows_before.size());
  for (size_t r = 0; r < rows_before.size(); ++r) {
    EXPECT_EQ(layout.rows()[r].first, rows_before[r].first);
    EXPECT_DOUBLE_EQ(layout.rows()[r].photo_height, rows_before[r].photo_height);
  }
}

TEST(JustifiedRowLayoutTest, WidePanoramaRowKeepsTheMinimumHeightAndTheViewWidth) {
  // A narrow view: a 5:1 panorama at the view width would be 80 px high, under the 100 px minimum.
  constexpr double   kNarrow = 400.0;
  JustifiedRowLayout layout;
  layout.SetGeometry(Geometry(kNarrow));
  layout.Reset({5.0, 5.0, 1.5});
  ASSERT_GE(layout.rows().size(), 2U);
  const auto& first = layout.rows().front();
  EXPECT_EQ(first.count, 1);
  EXPECT_TRUE(first.complete);
  EXPECT_DOUBLE_EQ(first.photo_height, kTarget * JustifiedRowLayout::kMinRowHeightRatio);
  EXPECT_NEAR(layout.TileRect(0)->width, kNarrow, 1e-6);
}

TEST(JustifiedRowLayoutTest, UnknownAspectRatioUsesTheClassicThreeByTwoBox) {
  JustifiedRowLayout layout;
  layout.SetGeometry(Geometry(kWidth, 100.0));
  layout.Reset({0.0, -1.0, 1.5});
  const auto tile = layout.TileRect(0);
  ASSERT_TRUE(tile.has_value());
  // The last row keeps the target height: width = 1.5 * 100.
  EXPECT_DOUBLE_EQ(tile->width, 150.0);
  EXPECT_DOUBLE_EQ(layout.TileRect(1)->width, 150.0);
}

TEST(JustifiedRowLayoutTest, HitTestsFindTheTileAndTheGapsFindNone) {
  JustifiedRowLayout layout;
  layout.SetGeometry(Geometry());
  layout.Reset(MixedAspectRatios(30));
  const auto tile = *layout.TileRect(5);
  EXPECT_EQ(layout.IndexAt(tile.x + 1, tile.y + 1), 5);
  EXPECT_EQ(layout.IndexAt(tile.x + tile.width + kSpacing / 2, tile.y + 1), -1);
  EXPECT_EQ(layout.NearestIndex(tile.x + tile.width + kSpacing / 4, tile.y + 1), 5);
  const auto inside = layout.IndicesInRect(tile.x + 1, tile.y + 1, tile.x + 2, tile.y + 2);
  ASSERT_EQ(inside.size(), 1U);
  EXPECT_EQ(inside.front(), 5);
}

TEST(JustifiedRowLayoutTest, EstimatedHeightCoversThePhotosThatAreNotLoaded) {
  JustifiedRowLayout layout;
  layout.SetGeometry(Geometry());
  layout.Reset(std::vector<double>(50, 1.5));
  const double loaded = layout.LoadedHeight();
  EXPECT_DOUBLE_EQ(layout.EstimatedHeight(50), loaded);
  // 1000 px rows of 1.5 x 200 px photos with 8 px gaps hold 3 photos.
  const double pitch = kTarget + kCaption + kSpacing;
  EXPECT_DOUBLE_EQ(layout.EstimatedHeight(56), loaded + 2 * pitch);
  EXPECT_DOUBLE_EQ(layout.EstimatedRowTop(53), loaded + kSpacing + pitch);
  EXPECT_EQ(layout.EstimatedIndexAtY(loaded + kSpacing + pitch + 1), 53);
}

class LibraryGridLayoutModelTest : public ::testing::Test {
 protected:
  void SetUp() override {
    model_.setSource(&source_);
    model_.setGeometry(kWidth, kTarget, kSpacing, kCaption);
    model_.setViewportHeight(500);
  }

  AlbumThumbnailModel  source_;
  LibraryGridLayoutModel model_;
};

TEST_F(LibraryGridLayoutModelTest, WindowHoldsTheRowsNearTheViewportAndForwardsPhotoRoles) {
  source_.resetModel(Items(MixedAspectRatios(200)), 200);
  ASSERT_GT(model_.count(), 0);
  EXPECT_EQ(model_.firstIndex(), 0);
  const auto& layout = model_.layout();
  const auto  range  = layout.IndexRangeForY(0, 500);
  EXPECT_EQ(model_.count(), range.last - range.first + 1);

  const auto roles = model_.roleNames();
  EXPECT_EQ(roles.value(AlbumThumbnailModel::FileName), QByteArray("fileName"));
  EXPECT_EQ(roles.value(LibraryGridLayoutModel::TileWidth), QByteArray("tileWidth"));
  const auto index = model_.index(3, 0);
  EXPECT_EQ(model_.data(index, AlbumThumbnailModel::FileName).toString(),
            QStringLiteral("photo-4.dng"));
  EXPECT_EQ(model_.data(index, LibraryGridLayoutModel::PhotoIndex).toInt(), 3);
  EXPECT_DOUBLE_EQ(model_.data(index, LibraryGridLayoutModel::TileWidth).toDouble(),
                   layout.TileRect(3)->width);
  EXPECT_DOUBLE_EQ(model_.contentHeight(), layout.LoadedHeight());
}

/// Every photo of the window is in slot photo % rowCount, and every other slot is empty.
void ExpectSlotsHoldTheWindow(const LibraryGridLayoutModel& model) {
  ASSERT_GE(model.rowCount(), model.count());
  int shown = 0;
  for (int slot = 0; slot < model.rowCount(); ++slot) {
    const int photo = model.data(model.index(slot, 0), LibraryGridLayoutModel::PhotoIndex).toInt();
    if (photo < 0) {
      continue;
    }
    ++shown;
    EXPECT_GE(photo, model.firstIndex());
    EXPECT_LT(photo, model.firstIndex() + model.count());
    EXPECT_EQ(model.slotOfIndex(photo), slot);
  }
  EXPECT_EQ(shown, model.count());
}

// Issue 836: a scroll gives the slots of the photos that leave to the photos that enter; a photo
// that stays keeps its slot and its delegate gets no notification.
TEST_F(LibraryGridLayoutModelTest, ScrollKeepsTheSlotOfAPhotoThatStays) {
  source_.resetModel(Items(MixedAspectRatios(300)), 300);
  QSignalSpy  resets(&model_, &QAbstractItemModel::modelReset);
  QSignalSpy  removed(&model_, &QAbstractItemModel::rowsRemoved);
  QSignalSpy  changed(&model_, &QAbstractItemModel::dataChanged);

  const auto& rows = model_.layout().rows();
  ASSERT_GT(rows.size(), 4U);
  const int  stays        = rows[1].first;
  const int  stay_slot    = model_.slotOfIndex(stays);
  const auto stay_element = model_.data(model_.index(stay_slot, 0), AlbumThumbnailModel::ElementId);
  ASSERT_GE(stay_slot, 0);
  // One row down: the first row leaves, a new row enters at the end.
  model_.setViewportY(rows[1].top);
  EXPECT_EQ(resets.count(), 0);
  EXPECT_EQ(removed.count(), 0);
  EXPECT_EQ(model_.firstIndex(), rows[1].first);
  EXPECT_EQ(model_.slotOfIndex(rows[0].first), -1);
  EXPECT_EQ(model_.slotOfIndex(stays), stay_slot);
  EXPECT_EQ(model_.data(model_.index(stay_slot, 0), AlbumThumbnailModel::ElementId), stay_element);
  ASSERT_GE(changed.count(), 1);
  for (const auto& arguments : changed) {
    const int top    = arguments.at(0).value<QModelIndex>().row();
    const int bottom = arguments.at(1).value<QModelIndex>().row();
    EXPECT_FALSE(top <= stay_slot && stay_slot <= bottom) << top << ".." << bottom;
  }
  ExpectSlotsHoldTheWindow(model_);
}

// Issue 836: a window with fewer photos than slots leaves slots empty; an empty slot has no
// photo, a null tile, and typed role values, so that its delegate stays valid.
TEST_F(LibraryGridLayoutModelTest, EmptySlotHasNoPhotoAndTheValuesOfADefaultItem) {
  source_.resetModel(Items(MixedAspectRatios(300)), 300);
  const int slot_total = model_.rowCount();
  model_.setViewportHeight(150);
  EXPECT_EQ(model_.rowCount(), slot_total);
  ASSERT_LT(model_.count(), slot_total);
  ExpectSlotsHoldTheWindow(model_);
  int empty = -1;
  for (int slot = 0; slot < model_.rowCount() && empty < 0; ++slot) {
    if (model_.data(model_.index(slot, 0), LibraryGridLayoutModel::PhotoIndex).toInt() < 0) {
      empty = slot;
    }
  }
  ASSERT_GE(empty, 0);
  const auto index = model_.index(empty, 0);
  EXPECT_DOUBLE_EQ(model_.data(index, LibraryGridLayoutModel::TileWidth).toDouble(), 0.0);
  const auto element = model_.data(index, AlbumThumbnailModel::ElementId);
  EXPECT_TRUE(element.metaType() == QMetaType::fromType<uint>());
  EXPECT_EQ(element.toUInt(), 0U);
  EXPECT_TRUE(model_.data(index, AlbumThumbnailModel::ThumbUrl).metaType() ==
              QMetaType::fromType<QString>());
}

// Issue 836: a layout change that leaves fewer than half of the slots in use removes the extra
// slots; a scroll never removes slots.
TEST_F(LibraryGridLayoutModelTest, LayoutChangeShrinksTheSlotsToTheWindow) {
  source_.resetModel(Items(MixedAspectRatios(300)), 300);
  model_.setGeometry(kWidth, 60, kSpacing, kCaption);
  const int        many = model_.rowCount();
  std::vector<int> slot_before;
  for (int photo = 0; photo < model_.firstIndex() + model_.count(); ++photo) {
    slot_before.push_back(model_.slotOfIndex(photo));
  }
  QSignalSpy removed(&model_, &QAbstractItemModel::rowsRemoved);
  model_.setGeometry(kWidth, 400, kSpacing, kCaption);
  ASSERT_LT(model_.count(), many / 2);
  EXPECT_EQ(removed.count(), 1);
  EXPECT_EQ(model_.rowCount(), model_.count());
  ExpectSlotsHoldTheWindow(model_);
  // A photo that stays in a kept slot keeps it; only photos of removed slots move.
  for (int photo = model_.firstIndex(); photo < model_.firstIndex() + model_.count(); ++photo) {
    const int before =
        photo < static_cast<int>(slot_before.size()) ? slot_before[static_cast<size_t>(photo)] : -1;
    if (before >= 0 && before < model_.rowCount()) {
      EXPECT_EQ(model_.slotOfIndex(photo), before) << "photo " << photo;
    }
  }
}

TEST_F(LibraryGridLayoutModelTest, AnchoredZoomKeepsThePointOfTheAnchorTileAtItsViewportHeight) {
  source_.resetModel(Items(MixedAspectRatios(300)), 300);
  model_.setViewportY(900);
  const int  anchor = model_.indexAt(400, 900 + 250);
  const auto before = model_.tileRect(anchor);
  ASSERT_GE(anchor, 0);
  const double fraction = (900 + 250 - before.y()) / before.height();

  const double y =
      model_.setGeometryAnchored(kWidth, 140, kSpacing, kCaption, anchor, fraction, 250);
  const auto after = model_.tileRect(anchor);
  EXPECT_DOUBLE_EQ(model_.viewportY(), y);
  EXPECT_NEAR(after.y() + fraction * after.height() - y, 250.0, 1e-6);
  EXPECT_GE(model_.count(), 1);
  EXPECT_LE(model_.firstIndex(), anchor);
  EXPECT_GE(model_.firstIndex() + model_.count() - 1, anchor);
}

// A source insert inside the window: every index after it names the next photo, so each slot
// shows the photo of its index, with no reset.
TEST_F(LibraryGridLayoutModelTest, SourceInsertInsideTheWindowShowsThePhotoOfEachIndex) {
  source_.resetModel(Items(MixedAspectRatios(100)), 100);
  const int  count_before = model_.count();
  const auto third        = source_.data(source_.index(2, 0), AlbumThumbnailModel::ElementId);
  QSignalSpy resets(&model_, &QAbstractItemModel::modelReset);

  // Photos 1 and 2 stay; a new photo goes before the old third photo.
  std::vector<sl_element_id_t>                   order;
  std::unordered_map<sl_element_id_t, AlbumItem> added;
  for (const auto& item : source_.items()) {
    order.push_back(item.element_id);
  }
  const auto extra = Items({1.0}, 500);
  order.insert(order.begin() + 2, extra.front().element_id);
  added.emplace(extra.front().element_id, extra.front());
  source_.applyOrder(order, added, 101, false);

  EXPECT_EQ(resets.count(), 0);
  const auto element_at = [&](int photo) {
    return model_.data(model_.index(model_.slotOfIndex(photo), 0), AlbumThumbnailModel::ElementId);
  };
  EXPECT_EQ(element_at(2).toUInt(), 500U);
  EXPECT_EQ(element_at(3), third);
  EXPECT_GE(model_.count(), count_before - 8);
  EXPECT_EQ(model_.layout().ItemCount(), 101);
  ExpectSlotsHoldTheWindow(model_);
}

// Classic grid (#1550): the tile of photo i is the cell (i % columns, i / columns) less the gap on
// its right and bottom; a point in a gap hits no tile.
TEST_F(LibraryGridLayoutModelTest, ClassicGeometryPutsEachTileInItsCellLessTheGap) {
  source_.resetModel(Items(MixedAspectRatios(30)), 30);
  model_.setClassic(true);
  model_.setClassicGeometry(kWidth, 200, 150, kSpacing);
  EXPECT_EQ(model_.classicColumnCount(), 5);
  EXPECT_EQ(model_.tileRect(7), QRectF(2 * 200, 150, 200 - kSpacing, 150 - kSpacing));
  EXPECT_DOUBLE_EQ(model_.contentHeight(), 6 * 150.0);
  EXPECT_EQ(model_.indexAt(2 * 200 + 10, 150 + 10), 7);
  EXPECT_EQ(model_.indexAt(2 * 200 + 196, 150 + 10), -1);
  // The window holds the rows near the viewport and a slot for each of their photos.
  EXPECT_EQ(model_.firstIndex(), 0);
  EXPECT_GE(model_.count(), 20);
  ExpectSlotsHoldTheWindow(model_);
}

// 14 columns (#1550): with markedPhotosOnly only the marked photos of the window get a slot (a
// delegate); the other photos of the window have none.
TEST_F(LibraryGridLayoutModelTest, MarkedPhotosOnlyGivesSlotsOnlyToTheMarkedPhotos) {
  source_.resetModel(Items(MixedAspectRatios(60)), 60);
  model_.setClassic(true);
  model_.setClassicGeometry(kWidth, 100, 80, 4);
  // Photos 2 and 9 (element ids 3 and 10) carry a QML mark.
  model_.setMarkedElementIds(QVariantMap{{QStringLiteral("3"), true}, {QStringLiteral("10"), true}});
  model_.setMarkedPhotosOnly(true);
  ASSERT_GT(model_.count(), 10);
  EXPECT_EQ(model_.rowCount(), 2);
  EXPECT_GE(model_.slotOfIndex(2), 0);
  EXPECT_GE(model_.slotOfIndex(9), 0);
  EXPECT_EQ(model_.slotOfIndex(0), -1);
  EXPECT_EQ(model_.slotOfIndex(5), -1);
  EXPECT_EQ(model_.data(model_.index(model_.slotOfIndex(9), 0), AlbumThumbnailModel::ElementId)
                .toUInt(),
            10U);

  // Every photo of the window gets a slot again.
  model_.setMarkedPhotosOnly(false);
  ExpectSlotsHoldTheWindow(model_);
  EXPECT_GE(model_.slotOfIndex(0), 0);
}

// Slot hold (#1551): during a zoom step an anchored layout change, a scroll, and a change of
// markedPhotosOnly lay out the tiles but change no slot and notify no role, so no delegate is
// made, removed, or moved. releaseSlots then applies them in one update.
TEST_F(LibraryGridLayoutModelTest, HeldSlotsKeepTheDelegatesUntilTheRelease) {
  source_.resetModel(Items(MixedAspectRatios(300)), 300);
  model_.setClassic(true);
  model_.setClassicGeometry(kWidth, 200, 150, kSpacing);
  model_.setViewportY(1200);
  const int  slot_total = model_.rowCount();
  const int  first  = model_.firstIndex();
  const int  count  = model_.count();
  const int  anchor = model_.indexAt(500, 1200 + 250);
  ASSERT_GE(anchor, 0);
  std::vector<int> photos;
  for (int slot = 0; slot < slot_total; ++slot) {
    photos.push_back(model_.data(model_.index(slot, 0), LibraryGridLayoutModel::PhotoIndex).toInt());
  }
  QSignalSpy changed(&model_, &QAbstractItemModel::dataChanged);
  QSignalSpy inserted(&model_, &QAbstractItemModel::rowsInserted);
  QSignalSpy removed(&model_, &QAbstractItemModel::rowsRemoved);
  QSignalSpy resets(&model_, &QAbstractItemModel::modelReset);
  QSignalSpy held(&model_, &LibraryGridLayoutModel::slotsHeldChanged);

  model_.holdSlots();
  EXPECT_TRUE(model_.slotsHeld());
  const double y =
      model_.setClassicGeometryAnchored(kWidth, 100, 75, kSpacing, anchor, 0.5, 250);
  model_.setViewportY(y + 40);
  model_.setMarkedPhotosOnly(true);
  // The queries answer for the new layout.
  EXPECT_EQ(model_.classicColumnCount(), 10);
  EXPECT_EQ(model_.tileRect(anchor),
            QRectF((anchor % 10) * 100, (anchor / 10) * 75, 100 - kSpacing, 75 - kSpacing));
  // The slots, the window, and the roles of the delegates stay.
  EXPECT_EQ(changed.count(), 0);
  EXPECT_EQ(inserted.count(), 0);
  EXPECT_EQ(removed.count(), 0);
  EXPECT_EQ(resets.count(), 0);
  EXPECT_EQ(model_.rowCount(), slot_total);
  EXPECT_EQ(model_.firstIndex(), first);
  EXPECT_EQ(model_.count(), count);
  for (int slot = 0; slot < slot_total; ++slot) {
    EXPECT_EQ(model_.data(model_.index(slot, 0), LibraryGridLayoutModel::PhotoIndex).toInt(),
              photos[static_cast<size_t>(slot)]);
  }

  // The release makes the slots again for the held markedPhotosOnly change: no photo is marked.
  model_.releaseSlots();
  EXPECT_FALSE(model_.slotsHeld());
  EXPECT_EQ(held.count(), 2);
  EXPECT_EQ(resets.count(), 1);
  EXPECT_EQ(model_.rowCount(), 0);
  EXPECT_LE(model_.firstIndex(), anchor);
  EXPECT_GE(model_.firstIndex() + model_.count() - 1, anchor);

  // Without a markedPhotosOnly change the release is one window update with the tile roles.
  model_.setMarkedPhotosOnly(false);
  model_.holdSlots();
  changed.clear();
  model_.setClassicGeometry(kWidth, 200, 150, kSpacing);
  EXPECT_EQ(changed.count(), 0);
  model_.releaseSlots();
  EXPECT_GE(changed.count(), 1);
  ExpectSlotsHoldTheWindow(model_);
  for (int slot = 0; slot < model_.rowCount(); ++slot) {
    const int photo =
        model_.data(model_.index(slot, 0), LibraryGridLayoutModel::PhotoIndex).toInt();
    if (photo >= 0) {
      EXPECT_DOUBLE_EQ(
          model_.data(model_.index(slot, 0), LibraryGridLayoutModel::TileY).toDouble(),
          model_.tileRect(photo).y());
    }
  }
}

// Fill budget (#1551): the release after a zoom step gives a slot to at most the budget of new
// photos, the ones nearest the middle of the viewport first; fillSlots gives the others theirs,
// the budget at a time, until every photo of the window has one.
TEST_F(LibraryGridLayoutModelTest, ReleaseWithABudgetFillsTheSlotsNearTheMiddleFirst) {
  source_.resetModel(Items(MixedAspectRatios(300)), 300);
  model_.setClassic(true);
  model_.setClassicGeometry(kWidth, 200, 150, kSpacing);
  model_.setViewportY(1200);
  model_.holdSlots();
  // 10 columns of 75 px rows: about 3 times the photos of the window before.
  model_.setClassicGeometry(kWidth, 100, 75, kSpacing);
  QSignalSpy    pending(&model_, &LibraryGridLayoutModel::slotsPendingChanged);
  QSignalSpy    inserted(&model_, &QAbstractItemModel::rowsInserted);
  const int     slots_before = model_.rowCount();
  std::set<int> had_slot;
  for (int slot = 0; slot < slots_before; ++slot) {
    had_slot.insert(
        model_.data(model_.index(slot, 0), LibraryGridLayoutModel::PhotoIndex).toInt());
  }
  model_.releaseSlots(4);
  EXPECT_TRUE(model_.slotsPending());
  EXPECT_EQ(pending.count(), 1);
  EXPECT_LE(model_.rowCount(), slots_before + 4);

  // The photos that got a new slot are nearer the middle of the viewport than the ones without.
  // A photo that stays in the window keeps its slot wherever it is.
  const double middle = model_.viewportY() + 250.0;
  const auto   row_distance = [&](int photo) {
    const auto tile = model_.tileRect(photo);
    return std::abs(tile.y() + tile.height() / 2.0 - middle);
  };
  double farthest_slotted   = 0.0;
  double nearest_unslotted  = 1e300;
  for (int photo = model_.firstIndex(); photo < model_.firstIndex() + model_.count(); ++photo) {
    if (had_slot.contains(photo)) {
      continue;
    }
    if (model_.slotOfIndex(photo) >= 0) {
      farthest_slotted = std::max(farthest_slotted, row_distance(photo));
    } else {
      nearest_unslotted = std::min(nearest_unslotted, row_distance(photo));
    }
  }
  EXPECT_LE(farthest_slotted, nearest_unslotted);

  int fills = 0;
  while (model_.slotsPending() && fills < 200) {
    const int before = model_.rowCount();
    model_.fillSlots(4);
    EXPECT_LE(model_.rowCount(), before + 4);
    ++fills;
  }
  EXPECT_FALSE(model_.slotsPending());
  EXPECT_GT(fills, 2);
  EXPECT_GE(inserted.count(), 2);
  ExpectSlotsHoldTheWindow(model_);
}

// A source insert during a hold ends it: an index can name another photo, so the slots follow
// the source at once.
TEST_F(LibraryGridLayoutModelTest, SourceInsertEndsTheSlotHold) {
  source_.resetModel(Items(MixedAspectRatios(100)), 100);
  model_.holdSlots();
  std::vector<sl_element_id_t>                   order;
  std::unordered_map<sl_element_id_t, AlbumItem> added;
  for (const auto& item : source_.items()) {
    order.push_back(item.element_id);
  }
  const auto extra = Items({1.0}, 500);
  order.insert(order.begin() + 2, extra.front().element_id);
  added.emplace(extra.front().element_id, extra.front());
  source_.applyOrder(order, added, 101, false);

  EXPECT_FALSE(model_.slotsHeld());
  EXPECT_EQ(model_.data(model_.index(model_.slotOfIndex(2), 0), AlbumThumbnailModel::ElementId)
                .toUInt(),
            500U);
  ExpectSlotsHoldTheWindow(model_);
}

TEST_F(LibraryGridLayoutModelTest, AppendedPageExtendsTheLayoutAndTheEstimate) {
  source_.resetModel(Items(MixedAspectRatios(40)), 120);
  const double estimated = model_.contentHeight();
  EXPECT_GT(estimated, model_.loadedHeight());
  source_.appendPage(Items(MixedAspectRatios(40), 41));
  EXPECT_EQ(model_.layout().ItemCount(), 80);
  EXPECT_GT(model_.loadedHeight(), 0.0);
  EXPECT_GT(model_.contentHeight(), model_.loadedHeight());
}

class LibraryViewPreferencesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(settings_dir_.isValid());
    QCoreApplication::setOrganizationName("PuerhLabTest");
    QCoreApplication::setApplicationName("LibraryViewPreferencesTest");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings_dir_.path());
    QSettings settings;
    settings.clear();
    settings.sync();
  }

  QTemporaryDir settings_dir_;
};

TEST_F(LibraryViewPreferencesTest, GridLayoutDefaultsToClassic) {
  LibraryViewPreferences preferences;
  EXPECT_EQ(preferences.grid_layout(), QStringLiteral("classic"));
}

TEST_F(LibraryViewPreferencesTest, GridLayoutIsStoredAndReadByANewInstance) {
  LibraryViewPreferences first;
  QSignalSpy             changed(&first, &LibraryViewPreferences::gridLayoutChanged);
  EXPECT_TRUE(first.setGridLayout(QStringLiteral("justified")));
  EXPECT_EQ(changed.count(), 1);
  EXPECT_TRUE(first.setGridLayout(QStringLiteral("justified")));
  EXPECT_EQ(changed.count(), 1);
  EXPECT_EQ(QSettings{}.value("library/gridLayout").toString(), QStringLiteral("justified"));

  LibraryViewPreferences second;
  EXPECT_EQ(second.grid_layout(), QStringLiteral("justified"));
}

TEST_F(LibraryViewPreferencesTest, UnknownGridLayoutIsRejectedAndUnknownStoredValueReadsClassic) {
  LibraryViewPreferences preferences;
  QSignalSpy             changed(&preferences, &LibraryViewPreferences::gridLayoutChanged);
  EXPECT_FALSE(preferences.setGridLayout(QStringLiteral("masonry")));
  EXPECT_EQ(changed.count(), 0);
  EXPECT_EQ(preferences.grid_layout(), QStringLiteral("classic"));

  QSettings{}.setValue("library/gridLayout", QStringLiteral("masonry"));
  LibraryViewPreferences reread;
  EXPECT_EQ(reread.grid_layout(), QStringLiteral("classic"));
}

// ── Color label names (#770) ────────────────────────────────────────────────

auto ColorNames() -> QStringList {
  return {QStringLiteral("Red"),    QStringLiteral("Orange"), QStringLiteral("Yellow"),
          QStringLiteral("Green"),  QStringLiteral("Blue"),   QStringLiteral("Purple"),
          QStringLiteral("Gray")};
}

/// Translates the color names of LibraryViewPreferences, like an installed language catalog.
class ColorNameTranslator final : public QTranslator {
 public:
  auto translate(const char* context, const char* source_text, const char* disambiguation,
                 int n) const -> QString override {
    Q_UNUSED(disambiguation);
    Q_UNUSED(n);
    if (QLatin1String(context) == QLatin1String("altraw::ui::LibraryViewPreferences") &&
        QLatin1String(source_text) == QLatin1String("Red")) {
      return QStringLiteral("红色");
    }
    return {};
  }
  [[nodiscard]] auto isEmpty() const -> bool override { return false; }
};

TEST_F(LibraryViewPreferencesTest, ColorLabelNamesDefaultToTheColorNames) {
  LibraryViewPreferences preferences;
  EXPECT_EQ(preferences.color_label_names(), ColorNames());
  EXPECT_EQ(preferences.color_label_default_names(), ColorNames());
  EXPECT_EQ(preferences.color_label_user_names(), QStringList(7, QString()));
}

TEST_F(LibraryViewPreferencesTest, ColorLabelNameIsStoredAndReadByANewInstance) {
  LibraryViewPreferences first;
  QSignalSpy changed(&first, &LibraryViewPreferences::colorLabelNamesChanged);
  EXPECT_TRUE(first.SetColorLabelName(0, QStringLiteral("  Client picks  ")));
  EXPECT_EQ(changed.count(), 1);
  EXPECT_TRUE(first.SetColorLabelName(0, QStringLiteral("Client picks")));
  EXPECT_EQ(changed.count(), 1);
  EXPECT_EQ(first.color_label_names().at(0), QStringLiteral("Client picks"));
  EXPECT_EQ(first.color_label_user_names().at(0), QStringLiteral("Client picks"));
  EXPECT_EQ(QSettings{}.value("library/colorLabels/0/name").toString(),
            QStringLiteral("Client picks"));

  LibraryViewPreferences second;
  QStringList            expected = ColorNames();
  expected[0]                     = QStringLiteral("Client picks");
  EXPECT_EQ(second.color_label_names(), expected);
}

TEST_F(LibraryViewPreferencesTest, EmptyColorLabelNameReturnsTheColorName) {
  QSettings{}.setValue("library/colorLabels/3/name", QStringLiteral("Portfolio"));
  LibraryViewPreferences preferences;
  EXPECT_EQ(preferences.color_label_names().at(3), QStringLiteral("Portfolio"));

  QSignalSpy changed(&preferences, &LibraryViewPreferences::colorLabelNamesChanged);
  EXPECT_TRUE(preferences.SetColorLabelName(3, QStringLiteral("   ")));
  EXPECT_EQ(changed.count(), 1);
  EXPECT_EQ(preferences.color_label_names(), ColorNames());
  EXPECT_TRUE(preferences.color_label_user_names().at(3).isEmpty());
  EXPECT_FALSE(QSettings{}.contains("library/colorLabels/3/name"));

  // A blank stored name also reads as the color name.
  QSettings{}.setValue("library/colorLabels/5/name", QStringLiteral(" "));
  LibraryViewPreferences reread;
  EXPECT_EQ(reread.color_label_names(), ColorNames());
}

TEST_F(LibraryViewPreferencesTest, ColorLabelNameOutsideTheCodesIsRejectedAndLongNamesAreCut) {
  LibraryViewPreferences preferences;
  QSignalSpy changed(&preferences, &LibraryViewPreferences::colorLabelNamesChanged);
  EXPECT_FALSE(preferences.SetColorLabelName(-1, QStringLiteral("x")));
  EXPECT_FALSE(preferences.SetColorLabelName(7, QStringLiteral("x")));
  EXPECT_EQ(changed.count(), 0);
  EXPECT_EQ(preferences.color_label_names(), ColorNames());

  EXPECT_TRUE(preferences.SetColorLabelName(6, QString(60, QLatin1Char('a'))));
  EXPECT_EQ(preferences.color_label_names().at(6).size(),
            LibraryViewPreferences::kColorLabelNameMaxLength);
}

// Issue 780: the cut counted UTF-16 units and kept the first half of an emoji at character 40.
TEST_F(LibraryViewPreferencesTest, EmojiAtCharacter40StaysWholeInTheAnswerTheStoreAndARestart) {
  const QString emoji = QString::fromUtf8("\xF0\x9F\x98\x80");  // U+1F600, a surrogate pair
  ASSERT_EQ(emoji.size(), 2);
  const QString x39(39, QLatin1Char('x'));
  {
    LibraryViewPreferences preferences;
    ASSERT_TRUE(preferences.SetColorLabelName(4, x39 + emoji + QStringLiteral("tail")));
    // 39 x and the whole emoji: 40 characters, 41 UTF-16 units.
    EXPECT_EQ(preferences.color_label_names().at(4), x39 + emoji);
    EXPECT_FALSE(preferences.color_label_names().at(4).back().isHighSurrogate());
    EXPECT_EQ(QSettings{}.value("library/colorLabels/4/name").toString(), x39 + emoji);
  }
  LibraryViewPreferences restarted;
  EXPECT_EQ(restarted.color_label_names().at(4), x39 + emoji);

  // 40 emoji are 40 characters; the 41st goes.
  QString forty_one;
  for (int i = 0; i < 41; ++i) forty_one += emoji;
  ASSERT_TRUE(restarted.SetColorLabelName(5, forty_one));
  EXPECT_EQ(restarted.color_label_names().at(5), forty_one.left(80));

  // A lone half of a pair is not text and goes.
  ASSERT_TRUE(restarted.SetColorLabelName(
      6, QStringLiteral("ab") + QChar(0xD83D) + QStringLiteral("c") + QChar(0xDE00)));
  EXPECT_EQ(restarted.color_label_names().at(6), QStringLiteral("abc"));
}

TEST_F(LibraryViewPreferencesTest, ControlCharactersLeaveTheNameAndLineBreaksBecomeSpaces) {
  LibraryViewPreferences preferences;
  QString                with_controls = QStringLiteral("a");
  with_controls += QChar(0x0000);
  with_controls += QStringLiteral("b");
  with_controls += QChar(0x202E);  // right-to-left override
  with_controls += QStringLiteral("c");
  with_controls += QChar(0x2066);  // left-to-right isolate
  with_controls += QChar(0x007F);
  with_controls += QChar(0x0090);
  with_controls += QStringLiteral("d");
  ASSERT_TRUE(preferences.SetColorLabelName(0, with_controls));
  EXPECT_EQ(preferences.color_label_names().at(0), QStringLiteral("abcd"));
  EXPECT_EQ(QSettings{}.value("library/colorLabels/0/name").toString(), QStringLiteral("abcd"));

  ASSERT_TRUE(preferences.SetColorLabelName(1, QStringLiteral("\nClient\npicks\r\n\t")));
  EXPECT_EQ(preferences.color_label_names().at(1), QStringLiteral("Client picks"));
  ASSERT_TRUE(preferences.SetColorLabelName(
      2, QStringLiteral("Print") + QChar(0x2028) + QStringLiteral("30x40")));
  EXPECT_EQ(preferences.color_label_names().at(2), QStringLiteral("Print 30x40"));

  // A name of control characters only is empty, so the code shows its color name.
  ASSERT_TRUE(preferences.SetColorLabelName(3, QString(QChar(0x202E)) + QChar(0x0001)));
  EXPECT_EQ(preferences.color_label_names().at(3), ColorNames().at(3));
  EXPECT_FALSE(QSettings{}.contains("library/colorLabels/3/name"));

  // A stored name from an older build reads with the same rule.
  QSettings{}.setValue("library/colorLabels/5/name",
                       QStringLiteral("old") + QChar(0x0000) + QStringLiteral("\nname"));
  LibraryViewPreferences reread;
  EXPECT_EQ(reread.color_label_names().at(5), QStringLiteral("old name"));

  // The text of the Settings field keeps the spaces at its ends while the user types.
  EXPECT_EQ(LibraryViewPreferences::EditableColorLabelNameText(QStringLiteral(" a\nb ")),
            QStringLiteral(" a b "));
  EXPECT_EQ(reread.EditableColorLabelName(QString(45, QLatin1Char('y'))),
            QString(40, QLatin1Char('y')));
}

TEST_F(LibraryViewPreferencesTest, DefaultColorLabelNamesFollowTheLanguage) {
  LibraryViewPreferences preferences;
  ASSERT_TRUE(preferences.SetColorLabelName(1, QStringLiteral("Client picks")));
  QSignalSpy changed(&preferences, &LibraryViewPreferences::colorLabelNamesChanged);

  ColorNameTranslator translator;
  ASSERT_TRUE(QCoreApplication::installTranslator(&translator));
  i18n::TranslationNotifier::Instance().NotifyLanguageChanged();
  EXPECT_EQ(changed.count(), 1);
  EXPECT_EQ(preferences.color_label_names().at(0), QStringLiteral("红色"));
  EXPECT_EQ(preferences.color_label_default_names().at(0), QStringLiteral("红色"));
  EXPECT_EQ(preferences.color_label_names().at(1), QStringLiteral("Client picks"));

  ASSERT_TRUE(QCoreApplication::removeTranslator(&translator));
  EXPECT_EQ(preferences.color_label_names().at(0), QStringLiteral("Red"));
}

}  // namespace
}  // namespace altraw::ui::test
