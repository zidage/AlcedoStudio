//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <QByteArray>
#include <QDate>
#include <QDateTime>
#include <QImage>
#include <QSignalSpy>
#include <QTime>
#include <QTimeZone>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>

#include "app/editor_adjustment_types.hpp"
#include "app/editor_pipeline_command_service.hpp"
#include "app/pipeline_service.hpp"
#include "app/project_service.hpp"
#include "display_destination_test_support.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/history/commit_graph.hpp"
#include "edit/history/edit_commit.hpp"
#include "edit/history/pipeline_edit_batch.hpp"
#include "edit/pipeline/pipeline_accelerator.hpp"
#include "ui/album_backend_populated_project_fixture.hpp"
#include "ui/album_backend_test_fixture.hpp"
#include "ui/alcedo_main/album_backend/thumbnail_image_provider.hpp"
#include "ui/alcedo_main/album_backend/thumbnail_manager.hpp"

namespace altraw::ui::test {
namespace {

using ThumbnailTests = ApplicationModuleHostTestFixture;

// The thumbnail suite is backend-agnostic: it exercises thumbnail lifecycle
// and re-request behavior, not accelerator throughput. Pin an explicit backend
// BEFORE the project pipeline captures the module preference so runs are
// deterministic and do not depend on first-use OpenCL kernel compilation
// latency (which can exceed the suite's wait windows). An imported RAW document has ALDRT, which
// renders on Vulkan only (ALDRT plan, phase AL4), so the thumbnails render on Vulkan.
void PinAcceleratorBeforeProjectOpen(ApplicationModuleHost& backend) {
  backend.project()->SetRuntimeAcceleratorPreference(AcceleratorBackendPreference::Vulkan);
}

auto WaitForThumbnailUrl(ApplicationModuleHost& backend, sl_element_id_t element_id,
                         bool expect_non_empty, int timeout_ms = 30000) -> QString {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    const QVariantList thumbnails = backend.library()->Thumbnails();
    for (const QVariant& row_value : thumbnails) {
      const QVariantMap row = row_value.toMap();
      if (static_cast<sl_element_id_t>(row.value("elementId").toUInt()) != element_id) {
        continue;
      }
      const QString thumb_url = row.value("thumbUrl").toString();
      if (expect_non_empty ? !thumb_url.isEmpty() : thumb_url.isEmpty()) {
        return thumb_url;
      }
      break;
    }
    ProcessEvents(100);
  }
  return {};
}

auto WaitForThumbnailRow(ApplicationModuleHost& backend, sl_element_id_t element_id,
                         const std::function<bool(const QVariantMap&)>& predicate,
                         int timeout_ms = 30000) -> QVariantMap {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    const QVariantList thumbnails = backend.library()->Thumbnails();
    for (const QVariant& row_value : thumbnails) {
      const QVariantMap row = row_value.toMap();
      if (static_cast<sl_element_id_t>(row.value("elementId").toUInt()) != element_id) {
        continue;
      }
      if (predicate(row)) {
        return row;
      }
      break;
    }
    ProcessEvents(100);
  }
  return {};
}

auto DecodeDataUrlImage(const QString& data_url) -> QImage {
  const int comma = data_url.indexOf(',');
  if (comma < 0) {
    return {};
  }

  const QByteArray encoded = data_url.mid(comma + 1).toLatin1();
  QImage           image;
  image.loadFromData(QByteArray::fromBase64(encoded));
  return image;
}

auto ResolveThumbUrlImage(ApplicationModuleHost& backend, const QString& thumb_url) -> QImage {
  if (thumb_url.startsWith(QStringLiteral("image://"))) {
    auto store = backend.library()->thumbs().image_store();
    if (!store) {
      return {};
    }
    return store->ResolveUrl(thumb_url);
  }
  return DecodeDataUrlImage(thumb_url);
}

auto MaxImageEdge(const QImage& image) -> int {
  return std::max(image.width(), image.height());
}

auto MakeAlbumItem(uint32_t index) -> AlbumItem {
  AlbumItem item;
  item.element_id = index + 1;
  item.file_id    = index + 1;
  item.image_id   = 1000 + index;
  item.folder_id  = 1;
  item.file_name  = QStringLiteral("image_%1.dng").arg(index + 1, 2, 10, QLatin1Char('0'));
  item.rating     = static_cast<int>(index % 5);
  return item;
}

auto MakeAlbumItems(uint32_t firstIndex, uint32_t count) -> std::vector<AlbumItem> {
  std::vector<AlbumItem> items;
  items.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    items.push_back(MakeAlbumItem(firstIndex + i));
  }
  return items;
}

}  // namespace

TEST_F(ThumbnailTests, ThumbnailModelSelectionRangeExtendsAfterPagedAppend) {
  AlbumThumbnailModel model;
  model.resetModel(MakeAlbumItems(0, 6), 12);

  EXPECT_EQ(model.count(), 6);
  EXPECT_EQ(model.totalCountInt(), 12);
  EXPECT_TRUE(model.hasMore());

  const QVariantList initially_loaded_range = model.getItemsInRange(2, 9);
  ASSERT_EQ(initially_loaded_range.size(), 4);
  EXPECT_EQ(initially_loaded_range.front().toMap().value("elementId").toUInt(), 3u);
  EXPECT_EQ(initially_loaded_range.back().toMap().value("elementId").toUInt(), 6u);

  model.appendPage(MakeAlbumItems(6, 6));

  EXPECT_EQ(model.count(), 12);
  EXPECT_FALSE(model.hasMore());

  const QVariantList completed_range = model.getItemsInRange(2, 9);
  ASSERT_EQ(completed_range.size(), 8);
  EXPECT_EQ(completed_range.front().toMap().value("elementId").toUInt(), 3u);
  EXPECT_EQ(completed_range.back().toMap().value("elementId").toUInt(), 10u);
  EXPECT_EQ(model.rowByElementId(10), 9);
}

// Issue #589: the edit state roles of a loaded row, and the patch that the editor session and
// Paste send after a commit, an undo to the image root, or a Version switch.
TEST_F(ThumbnailTests, ThumbnailModelEditStateRolesFollowUpdateEditState) {
  AlbumThumbnailModel    model;
  auto                   items       = MakeAlbumItems(0, 3);
  // 2026-09-03 10:00:00 UTC.
  constexpr std::int64_t kEditedAtNs = 1'788'429'600'000'000'000;
  items[1].edited_at_ns              = kEditedAtNs;
  items[1].edit_version_name         = QStringLiteral("Warm");
  model.resetModel(items, items.size());

  const auto role = [&](int row, AlbumThumbnailModel::Roles name) {
    return model.data(model.index(row), name);
  };
  EXPECT_FALSE(role(0, AlbumThumbnailModel::IsEdited).toBool());
  EXPECT_FALSE(role(0, AlbumThumbnailModel::EditedAt).isValid());
  EXPECT_TRUE(role(0, AlbumThumbnailModel::EditVersionName).toString().isEmpty());
  EXPECT_TRUE(role(1, AlbumThumbnailModel::IsEdited).toBool());
  EXPECT_EQ(role(1, AlbumThumbnailModel::EditedAt).toDateTime().toUTC(),
            QDateTime(QDate(2026, 9, 3), QTime(10, 0), QTimeZone::utc()));
  EXPECT_EQ(role(1, AlbumThumbnailModel::EditVersionName).toString(), QStringLiteral("Warm"));
  const auto names = model.roleNames();
  EXPECT_EQ(names.value(AlbumThumbnailModel::IsEdited), QByteArray("isEdited"));
  EXPECT_EQ(names.value(AlbumThumbnailModel::EditedAt), QByteArray("editedAt"));
  EXPECT_EQ(names.value(AlbumThumbnailModel::EditVersionName), QByteArray("editVersionName"));
  EXPECT_TRUE(model.getItemAt(1).value(QStringLiteral("isEdited")).toBool());

  QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);
  // First commit of row 0.
  const auto element0 = items[0].element_id;
  ASSERT_TRUE(model.updateEditState(element0, items[0].image_id, kEditedAtNs, "Default"));
  ASSERT_EQ(changed.count(), 1);
  const auto changed_roles = changed.takeFirst().at(2).value<QList<int>>();
  EXPECT_TRUE(changed_roles.contains(AlbumThumbnailModel::IsEdited));
  EXPECT_TRUE(changed_roles.contains(AlbumThumbnailModel::EditedAt));
  EXPECT_TRUE(changed_roles.contains(AlbumThumbnailModel::EditVersionName));
  EXPECT_FALSE(changed_roles.contains(AlbumThumbnailModel::Rating));
  EXPECT_TRUE(role(0, AlbumThumbnailModel::IsEdited).toBool());
  // The same state again changes nothing; another image id is not this row.
  EXPECT_FALSE(model.updateEditState(element0, items[0].image_id, kEditedAtNs, "Default"));
  EXPECT_FALSE(model.updateEditState(element0, items[0].image_id + 100, std::nullopt, {}));
  EXPECT_EQ(changed.count(), 0);
  // Undo to the image root: unedited, and the Version name is dropped with the edit time.
  ASSERT_TRUE(model.updateEditState(element0, items[0].image_id, std::nullopt, "Default"));
  EXPECT_FALSE(role(0, AlbumThumbnailModel::IsEdited).toBool());
  EXPECT_FALSE(role(0, AlbumThumbnailModel::EditedAt).isValid());
  EXPECT_TRUE(role(0, AlbumThumbnailModel::EditVersionName).toString().isEmpty());
  // A Version switch to another head.
  ASSERT_TRUE(model.updateEditState(items[1].element_id, 0, kEditedAtNs + 1, "Cool"));
  EXPECT_EQ(role(1, AlbumThumbnailModel::EditVersionName).toString(), QStringLiteral("Cool"));
  // A row that is not loaded is not patched.
  EXPECT_FALSE(model.updateEditState(999999, 0, kEditedAtNs, "Default"));
}

TEST_F(ThumbnailTests, MissingSourceThumbnailStopsLoadingAndSetsMissingFlag) {
  ApplicationModuleHost backend;
  PinAcceleratorBeforeProjectOpen(backend);
  ASSERT_TRUE(CreateTestProject(backend));

  auto images = CollectRawTestImages("airplane", 1);
  if (images.empty()) {
    images = CollectRawTestImages("still_life", 1);
  }
  if (images.empty()) {
    GTEST_SKIP() << "No RAW test image available for missing-source thumbnail test.";
  }

  const auto copied_image = temp_dir_ / images.front().filename();
  std::filesystem::copy_file(images.front(), copied_image,
                             std::filesystem::copy_options::overwrite_existing);

  backend.import_export()->StartImport(PathsToQStringList({copied_image}));
  WaitForImportFinished(backend);

  ASSERT_FALSE(backend.import_export()->ImportRunning());
  ASSERT_GE(backend.library()->ShownCount(), 1);

  const QVariantMap first_row = backend.library()->Thumbnails().front().toMap();
  const auto        element_id =
      static_cast<sl_element_id_t>(first_row.value("elementId").toUInt());
  const auto image_id = static_cast<image_id_t>(first_row.value("imageId").toUInt());
  ASSERT_NE(element_id, 0);
  ASSERT_NE(image_id, 0);

  std::filesystem::remove(copied_image);

  QSignalSpy thumb_spy(backend.library(), &LibraryModule::ThumbnailUpdated);
  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id), static_cast<uint>(image_id), true);

  ASSERT_TRUE(WaitForSignal(thumb_spy, 10000))
      << "Timed out waiting for ThumbnailUpdated after source file removal.";

  const QVariantMap missing_row = WaitForThumbnailRow(
      backend, element_id,
      [](const QVariantMap& row) {
        return row.value("thumbUrl").toString().isEmpty() &&
               !row.value("thumbLoading").toBool() &&
               row.value("thumbMissingSource").toBool();
      },
      10000);
  ASSERT_FALSE(missing_row.isEmpty())
      << "Missing-source thumbnail row did not settle into the expected error state.";
  EXPECT_FALSE(missing_row.value("thumbErrorText").toString().isEmpty())
      << "Missing-source thumbnail row should expose a user-visible error message.";

  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id), static_cast<uint>(image_id), false);
  ProcessEvents(250);
}

TEST_F(ThumbnailTests, VisibleThumbnailRerequestsWhenMaxEdgeChanges) {
  ApplicationModuleHost backend;
  PinAcceleratorBeforeProjectOpen(backend);
  ASSERT_TRUE(CreateTestProject(backend));

  auto images = CollectRawTestImages("airplane", 1);
  if (images.empty()) {
    images = CollectRawTestImages("still_life", 1);
  }
  if (images.empty()) {
    GTEST_SKIP() << "No RAW test image available for zoom-tier thumbnail test.";
  }

  backend.import_export()->StartImport(PathsToQStringList(images));
  WaitForImportFinished(backend);

  ASSERT_FALSE(backend.import_export()->ImportRunning());
  ASSERT_GE(backend.library()->ShownCount(), 1);

  const QVariantMap first_row = backend.library()->Thumbnails().front().toMap();
  const auto        element_id =
      static_cast<sl_element_id_t>(first_row.value("elementId").toUInt());
  const auto image_id = static_cast<image_id_t>(first_row.value("imageId").toUInt());
  ASSERT_NE(element_id, 0);
  ASSERT_NE(image_id, 0);

  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id), static_cast<uint>(image_id), true,
                              2048);
  const QString high_url = WaitForThumbnailUrl(backend, element_id, true, 30000);
  ASSERT_FALSE(high_url.isEmpty());
  EXPECT_TRUE(high_url.startsWith(QStringLiteral("image://alcedo-thumb/")))
      << high_url.toStdString();

  const QImage high_image = ResolveThumbUrlImage(backend, high_url);
  ASSERT_FALSE(high_image.isNull());
  ASSERT_LE(MaxImageEdge(high_image), 2048);

  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id), static_cast<uint>(image_id), true,
                              256);
  const QVariantMap high_row = WaitForThumbnailRow(
      backend, element_id,
      [&high_url](const QVariantMap& row) {
        const QString url = row.value("thumbUrl").toString();
        return !url.isEmpty() && url != high_url && !row.value("thumbLoading").toBool();
      },
      30000);
  ASSERT_FALSE(high_row.isEmpty())
      << "Changing maxEdge on a pinned thumbnail did not refresh.";

  const QImage low_image = ResolveThumbUrlImage(backend, high_row.value("thumbUrl").toString());
  ASSERT_FALSE(low_image.isNull());
  EXPECT_LT(MaxImageEdge(low_image), MaxImageEdge(high_image));
  EXPECT_LE(MaxImageEdge(low_image), 256);

  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id), static_cast<uint>(image_id), false,
                              256);
  ProcessEvents(250);
}

// The Library grid and the retained Editor filmstrip pin the same element at different tiers.
// Pinning the second tier must keep the first consumer's pin and stored image, and releasing the
// second tier must leave the row on an image that the provider still resolves.
TEST_F(ThumbnailTests, ReleasingOneTierKeepsTheOtherConsumersPinnedTier) {
  ApplicationModuleHost backend;
  PinAcceleratorBeforeProjectOpen(backend);
  ASSERT_TRUE(CreateTestProject(backend));

  auto images = CollectRawTestImages("airplane", 1);
  if (images.empty()) {
    images = CollectRawTestImages("still_life", 1);
  }
  if (images.empty()) {
    GTEST_SKIP() << "No RAW test image available for the two-tier thumbnail pin test.";
  }

  backend.import_export()->StartImport(PathsToQStringList(images));
  WaitForImportFinished(backend);

  ASSERT_FALSE(backend.import_export()->ImportRunning());
  ASSERT_GE(backend.library()->ShownCount(), 1);

  const QVariantMap first_row = backend.library()->Thumbnails().front().toMap();
  const auto        element_id =
      static_cast<sl_element_id_t>(first_row.value("elementId").toUInt());
  const auto image_id = static_cast<image_id_t>(first_row.value("imageId").toUInt());
  ASSERT_NE(element_id, 0);
  ASSERT_NE(image_id, 0);
  auto store = backend.library()->thumbs().image_store();
  ASSERT_NE(store, nullptr);

  constexpr uint kGridEdge      = 256;
  constexpr uint kFilmstripEdge = 512;
  const auto     settled_row    = [](const QVariantMap& row) {
    return !row.value("thumbUrl").toString().isEmpty() && !row.value("thumbLoading").toBool();
  };

  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id),
                                         static_cast<uint>(image_id), true, kGridEdge);
  const QVariantMap grid_row = WaitForThumbnailRow(backend, element_id, settled_row, 30000);
  ASSERT_FALSE(grid_row.isEmpty()) << "The grid tier thumbnail did not load.";
  const QString grid_url = grid_row.value("thumbUrl").toString();
  ASSERT_FALSE(store->Get(element_id, kGridEdge).isNull());

  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id),
                                         static_cast<uint>(image_id), true, kFilmstripEdge);
  const QVariantMap filmstrip_row = WaitForThumbnailRow(
      backend, element_id,
      [&grid_url, &settled_row](const QVariantMap& row) {
        return settled_row(row) && row.value("thumbUrl").toString() != grid_url;
      },
      30000);
  ASSERT_FALSE(filmstrip_row.isEmpty()) << "The filmstrip tier thumbnail did not load.";
  EXPECT_TRUE(backend.library()->thumbs().IsThumbnailPinned(element_id));
  EXPECT_FALSE(store->Get(element_id, kGridEdge).isNull())
      << "Pinning the filmstrip tier removed the grid tier's stored image.";

  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id),
                                         static_cast<uint>(image_id), false, kFilmstripEdge);
  const QVariantMap after_release_row =
      WaitForThumbnailRow(backend, element_id, settled_row, 30000);
  ASSERT_FALSE(after_release_row.isEmpty())
      << "Releasing the filmstrip tier cleared the row although the grid tier stays pinned.";
  EXPECT_TRUE(backend.library()->thumbs().IsThumbnailPinned(element_id));
  const QImage shown_image =
      ResolveThumbUrlImage(backend, after_release_row.value("thumbUrl").toString());
  ASSERT_FALSE(shown_image.isNull())
      << "The row URL does not resolve in the image store after the filmstrip tier release.";
  EXPECT_LE(MaxImageEdge(shown_image), static_cast<int>(kGridEdge));

  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id),
                                         static_cast<uint>(image_id), false, kGridEdge);
  const QVariantMap released_row = WaitForThumbnailRow(
      backend, element_id,
      [](const QVariantMap& row) {
        return row.value("thumbUrl").toString().isEmpty() && !row.value("thumbLoading").toBool();
      },
      5000);
  EXPECT_FALSE(released_row.isEmpty()) << "Releasing the last tier did not clear the row.";
  EXPECT_FALSE(backend.library()->thumbs().IsThumbnailPinned(element_id));
}

// Issue 957: the editor filmstrip pins the thumbnail of the open photo when the current Library
// list does not hold it. No row carries that photo, so ThumbnailUpdated alone publishes its URL,
// to the first consumer and to a second consumer of the same tier.
TEST_F(ThumbnailTests, PinnedPhotoOutsideCurrentListPublishesThumbnail) {
  ApplicationModuleHost backend;
  PinAcceleratorBeforeProjectOpen(backend);
  ASSERT_TRUE(CreateTestProject(backend));

  auto images = CollectRawTestImages("airplane", 1);
  if (images.empty()) {
    images = CollectRawTestImages("still_life", 1);
  }
  if (images.empty()) {
    GTEST_SKIP() << "No RAW test image available for the outside-list thumbnail test.";
  }
  backend.import_export()->StartImport(PathsToQStringList(images));
  WaitForImportFinished(backend);
  ASSERT_GE(backend.library()->ShownCount(), 1);
  const QVariantMap row        = backend.library()->Thumbnails().front().toMap();
  const auto        element_id = static_cast<sl_element_id_t>(row.value("elementId").toUInt());
  const auto        image_id   = static_cast<image_id_t>(row.value("imageId").toUInt());
  ASSERT_NE(element_id, 0);
  ASSERT_NE(image_id, 0);

  // An empty album: the photo leaves the current list.
  backend.folders()->CreateFolder(QStringLiteral("EmptyAlbum"));
  ProcessEvents(500);
  uint album_id = 0;
  for (const auto& folder : backend.folders()->Folders()) {
    const auto map = folder.toMap();
    if (map.value("name").toString() == QStringLiteral("EmptyAlbum")) {
      album_id = map.value("folderId").toUInt();
    }
  }
  ASSERT_NE(album_id, 0u);
  backend.folders()->SelectFolder(album_id);
  for (int i = 0; i < 100 && backend.library()->ShownCount() != 0; ++i) {
    ProcessEvents(100);
  }
  ASSERT_EQ(backend.library()->ShownCount(), 0);
  ASSERT_EQ(backend.library()->FindAlbumItem(element_id), nullptr);

  constexpr uint kFilmstripEdge = 512;
  const auto     ready_url      = [&](QSignalSpy& spy) {
    for (int i = 0; i < 300; ++i) {
      for (const auto& args : spy) {
        if (args.at(0).toUInt() == static_cast<uint>(element_id) && !args.at(2).toBool() &&
            !args.at(1).toString().isEmpty()) {
          return args.at(1).toString();
        }
      }
      ProcessEvents(100);
    }
    return QString{};
  };

  QSignalSpy first_spy(backend.library(), &LibraryModule::ThumbnailUpdated);
  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id), static_cast<uint>(image_id),
                                         true, kFilmstripEdge);
  const QString first_url = ready_url(first_spy);
  ASSERT_FALSE(first_url.isEmpty()) << "A pinned photo outside the list published no thumbnail.";
  EXPECT_FALSE(ResolveThumbUrlImage(backend, first_url).isNull());

  QSignalSpy second_spy(backend.library(), &LibraryModule::ThumbnailUpdated);
  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id), static_cast<uint>(image_id),
                                         true, kFilmstripEdge);
  EXPECT_EQ(ready_url(second_spy), first_url)
      << "A second consumer of the tier did not receive the stored thumbnail.";

  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id), static_cast<uint>(image_id),
                                         false, kFilmstripEdge);
  EXPECT_TRUE(backend.library()->thumbs().IsThumbnailPinned(element_id));
  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id), static_cast<uint>(image_id),
                                         false, kFilmstripEdge);
  EXPECT_FALSE(backend.library()->thumbs().IsThumbnailPinned(element_id));
}

// Windows display ICC plan, W6: the store keeps the thumbnail pixels and their encoding, and the
// provider converts them to the destination of the main window.
TEST_F(ThumbnailTests, RequestedThumbnailIsConvertedToTheDestination) {
  auto                      store = std::make_shared<ThumbnailImageStore>();
  ThumbnailImageProvider    provider(store);
  const ViewerDisplayConfig encoding{ColorUtils::ColorSpace::REC709, ColorUtils::EOTF::GAMMA_2_2};
  const QString             url = store->Put(7, 256, altraw::test::GradientImage(32, 24), encoding);
  ASSERT_FALSE(url.isEmpty());
  const QString provider_id = url.mid(QStringLiteral("image://alcedo-thumb/").size());
  const QImage  source      = store->Get(7, 256);
  ASSERT_EQ(source.format(), QImage::Format_RGBA8888);
  ASSERT_EQ(store->Encoding(7, 256), encoding);

  // Without a destination the provider gives the source pixels.
  EXPECT_EQ(provider.requestImage(provider_id, nullptr, {}), source);

  const auto p3_bytes = altraw::test::P3DisplayProfileBytes();
  store->SetDestination(
      altraw::test::MakeDestination(DisplayDestinationKind::MonitorProfile, p3_bytes));
  const QImage shown = provider.requestImage(provider_id, nullptr, {});
  EXPECT_EQ(shown, altraw::test::ExpectedDisplayImage(source, encoding, p3_bytes));
  EXPECT_NE(shown, source);
  EXPECT_EQ(store->Get(7, 256), source) << "the store keeps the source pixels";
  EXPECT_NE(store->CurrentUrl(7, 256), url) << "a new destination gives the entry a new revision";

  // An opaque image in another 8-bit format is stored as RGBA8888 with the same codes.
  const QImage premultiplied =
      altraw::test::GradientImage(32, 24).convertToFormat(QImage::Format_ARGB32_Premultiplied);
  (void)store->Put(8, 256, premultiplied, encoding);
  EXPECT_EQ(store->Get(8, 256).format(), QImage::Format_RGBA8888);
  EXPECT_EQ(store->Get(8, 256), altraw::test::GradientImage(32, 24));
  EXPECT_EQ(store->GetForDisplay(8, 256),
            altraw::test::ExpectedDisplayImage(store->Get(8, 256), encoding, p3_bytes));

  // Unusable and NoWindow destinations give the source pixels.
  store->SetDestination(altraw::test::MakeDestination(DisplayDestinationKind::Unusable));
  EXPECT_EQ(provider.requestImage(provider_id, nullptr, {}), source);
  store->SetDestination(altraw::test::MakeDestination(DisplayDestinationKind::NoWindow));
  EXPECT_EQ(provider.requestImage(provider_id, nullptr, {}), source);
}

TEST_F(ThumbnailTests, HdrThumbnailIsNotConverted) {
  auto                   store = std::make_shared<ThumbnailImageStore>();
  ThumbnailImageProvider provider(store);
  store->SetDestination(altraw::test::MakeDestination(DisplayDestinationKind::MonitorProfile,
                                                      altraw::test::P3DisplayProfileBytes()));
  const ViewerDisplayConfig pq{ColorUtils::ColorSpace::REC2020, ColorUtils::EOTF::ST2084, 1000.0f};
  const QString             url = store->Put(9, 512, altraw::test::GradientImage(16, 16), pq);
  ASSERT_FALSE(url.isEmpty());
  const QImage source = store->Get(9, 512);
  EXPECT_EQ(
      provider.requestImage(url.mid(QStringLiteral("image://alcedo-thumb/").size()), nullptr, {}),
      source);
}

// A destination change of the main window gives each loaded row of the grid and the filmstrip, and
// each shown search preview, a new URL whose pixels are the new conversion. Nothing renders again.
TEST_F(ThumbnailTests, NewDestinationPublishesNewUrlsForLoadedRows) {
  ApplicationModuleHost backend;
  PinAcceleratorBeforeProjectOpen(backend);
  ASSERT_TRUE(CreateTestProject(backend));
  auto images = CollectRawTestImages("airplane", 1);
  if (images.empty()) {
    images = CollectRawTestImages("still_life", 1);
  }
  if (images.empty()) {
    GTEST_SKIP() << "No RAW test image available for the display destination thumbnail test.";
  }
  backend.import_export()->StartImport(PathsToQStringList(images));
  WaitForImportFinished(backend);
  ASSERT_GE(backend.library()->ShownCount(), 1);

  const QVariantMap first_row = backend.library()->Thumbnails().front().toMap();
  const auto     element_id   = static_cast<sl_element_id_t>(first_row.value("elementId").toUInt());
  const auto     image_id     = static_cast<image_id_t>(first_row.value("imageId").toUInt());
  constexpr uint kGridEdge    = 256;
  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id), static_cast<uint>(image_id),
                                         true, kGridEdge);
  const QVariantMap loaded_row = WaitForThumbnailRow(
      backend, element_id,
      [](const QVariantMap& row) {
        return !row.value("thumbUrl").toString().isEmpty() && !row.value("thumbLoading").toBool();
      },
      30000);
  ASSERT_FALSE(loaded_row.isEmpty()) << "The grid thumbnail did not load.";
  const QString url_before = loaded_row.value("thumbUrl").toString();

  auto          store      = backend.library()->thumbs().image_store();
  const QImage  source     = store->Get(element_id, kGridEdge);
  ASSERT_FALSE(source.isNull());
  const auto encoding = store->Encoding(element_id, kGridEdge);
  ASSERT_TRUE(encoding.has_value());
  EXPECT_EQ(*encoding, ViewerDisplayConfig{}) << "the imported photo has the default DRT output";
  ThumbnailImageProvider provider(store);
  const auto             provider_id = [](const QString& url) {
    return url.mid(QStringLiteral("image://alcedo-thumb/").size());
  };
  // Without a destination the grid shows the source pixels.
  EXPECT_EQ(provider.requestImage(provider_id(url_before), nullptr, {}), source);

  // The search palette shows the same photo.
  QSignalSpy search_spy(backend.search(), &SearchController::SearchPreviewThumbnailUpdated);
  backend.search()->SetSearchPreviewThumbnailVisible(static_cast<uint>(element_id),
                                                     static_cast<uint>(image_id), true, kGridEdge);
  ASSERT_EQ(search_spy.count(), 1);
  EXPECT_EQ(search_spy.takeFirst().at(1).toString(), url_before);

  // The main window moves to a monitor with a P3 profile (the test main has no QGuiApplication,
  // so the destination comes without a window).
  const auto p3_bytes = altraw::test::P3DisplayProfileBytes();
  QSignalSpy row_spy(backend.library(), &LibraryModule::ThumbnailUpdated);
  backend.library()->SetDisplayDestination(
      altraw::test::MakeDestination(DisplayDestinationKind::MonitorProfile, p3_bytes));

  const QVariantMap converted_row = WaitForThumbnailRow(
      backend, element_id,
      [&url_before](const QVariantMap& row) {
        return row.value("thumbUrl").toString() != url_before;
      },
      1000);
  ASSERT_FALSE(converted_row.isEmpty()) << "The loaded row kept its URL.";
  const QString url_after = converted_row.value("thumbUrl").toString();
  EXPECT_FALSE(converted_row.value("thumbLoading").toBool());
  EXPECT_EQ(provider.requestImage(provider_id(url_after), nullptr, {}),
            altraw::test::ExpectedDisplayImage(source, *encoding, p3_bytes));
  // No request reached the service: the row never went to loading, and the stored pixels are the
  // same image.
  for (const auto& arguments : row_spy) {
    EXPECT_FALSE(arguments.at(2).toBool()) << "a new destination requested a render";
  }
  EXPECT_EQ(store->Get(element_id, kGridEdge).cacheKey(), source.cacheKey());
  ASSERT_GE(search_spy.count(), 1);
  EXPECT_EQ(search_spy.last().at(1).toString(), url_after);

  backend.search()->CancelSearchPreviewThumbnails();
  backend.library()->SetThumbnailVisible(static_cast<uint>(element_id), static_cast<uint>(image_id),
                                         false, kGridEdge);
  backend.library()->SetDisplayDestination(nullptr);
  ProcessEvents(250);
}

// ── Memory budget (#1549) ───────────────────────────────────────────────────

namespace {

/// PNG photos whose 256, 512, and 1024 tiers have different sizes.
auto WriteTierPngPhotos(const std::filesystem::path& dir, const std::string& stem, int count)
    -> std::vector<std::filesystem::path> {
  return WritePngPhotos(dir, stem, count, QSize(1600, 1000));
}

/// Import @p paths into the open project of @p backend; the element and image of each row.
auto ImportPhotos(ApplicationModuleHost& backend, const std::vector<std::filesystem::path>& paths)
    -> std::map<QString, std::pair<sl_element_id_t, image_id_t>> {
  backend.import_export()->StartImport(PathsToQStringList(paths));
  WaitForImportFinished(backend);
  std::map<QString, std::pair<sl_element_id_t, image_id_t>> photos;
  for (const QVariant& row_value : backend.library()->Thumbnails()) {
    const QVariantMap row = row_value.toMap();
    photos[row.value("fileName").toString()] = {
        static_cast<sl_element_id_t>(row.value("elementId").toUInt()),
        static_cast<image_id_t>(row.value("imageId").toUInt())};
  }
  return photos;
}

/// The row of @p element_id shows a thumbnail of the @p max_edge tier and does not load.
auto ShowsTier(uint max_edge) -> std::function<bool(const QVariantMap&)> {
  return [max_edge](const QVariantMap& row) {
    uint32_t edge = 0;
    return !row.value("thumbLoading").toBool() &&
           ThumbnailImageStore::ParseUrl(row.value("thumbUrl").toString(), nullptr, &edge,
                                         nullptr) &&
           edge == max_edge;
  };
}

}  // namespace

// A tier that a zoom releases stays in the memory cache: the next pin of the tier gets it with
// no render.
TEST_F(ThumbnailTests, ReleasedTierComesBackFromTheMemoryCacheWithoutARender) {
  ApplicationModuleHost backend;
  PinAcceleratorBeforeProjectOpen(backend);
  ASSERT_TRUE(CreateTestProject(backend));
  const auto photos =
      ImportPhotos(backend, WriteTierPngPhotos(temp_dir_ / "tier_source", "tier-", 1));
  ASSERT_EQ(photos.size(), 1u);
  const auto [element_id, image_id] = photos.begin()->second;
  auto service = backend.project()->handler().thumbnail_service();
  ASSERT_NE(service, nullptr);
  auto* library = backend.library();

  library->SetThumbnailVisible(element_id, image_id, true, 512);
  ASSERT_FALSE(WaitForThumbnailRow(backend, element_id, ShowsTier(512)).isEmpty());
  const auto work  = service->GetRenditionWorkCounts();
  const auto stats = service->GetMemoryCacheStats();
  EXPECT_EQ(stats.pinned_entries, 1u);

  library->SetThumbnailVisible(element_id, image_id, false, 512);
  ASSERT_FALSE(WaitForThumbnailRow(backend, element_id, [](const QVariantMap& row) {
                 return row.value("thumbUrl").toString().isEmpty();
               }).isEmpty());
  EXPECT_EQ(service->GetMemoryCacheStats().entries, stats.entries);
  EXPECT_EQ(service->GetMemoryCacheStats().pinned_entries, 0u);

  library->SetThumbnailVisible(element_id, image_id, true, 512);
  ASSERT_FALSE(WaitForThumbnailRow(backend, element_id, ShowsTier(512)).isEmpty());
  EXPECT_EQ(service->GetMemoryCacheStats().memory_hits, stats.memory_hits + 1);
  EXPECT_EQ(service->GetRenditionWorkCounts().pipeline_renders, work.pipeline_renders);
  EXPECT_EQ(service->GetRenditionWorkCounts().source_decodes, work.source_decodes);
  library->SetThumbnailVisible(element_id, image_id, false, 512);
  ProcessEvents(100);
}

// The cache of the service and the image store of the Library share one byte limit: with
// entries of mixed tiers their sum stays at or below it.
TEST_F(ThumbnailTests, ServiceCacheAndImageStoreStayBelowTheByteLimitWithMixedTiers) {
  ApplicationModuleHost backend;
  PinAcceleratorBeforeProjectOpen(backend);
  ASSERT_TRUE(CreateTestProject(backend));
  const auto photos =
      ImportPhotos(backend, WriteTierPngPhotos(temp_dir_ / "budget_source", "budget-", 3));
  ASSERT_EQ(photos.size(), 3u);
  auto service = backend.project()->handler().thumbnail_service();
  ASSERT_NE(service, nullptr);
  auto* library = backend.library();
  auto  store   = library->thumbs().image_store();

  // Every photo in every tier, one after the other; each tier is released after it loaded.
  for (const auto& [name, ids] : photos) {
    for (const uint tier : {256u, 512u, 1024u}) {
      SCOPED_TRACE(name.toStdString() + " " + std::to_string(tier));
      library->SetThumbnailVisible(ids.first, ids.second, true, tier);
      ASSERT_FALSE(WaitForThumbnailRow(backend, ids.first, ShowsTier(tier)).isEmpty());
      library->SetThumbnailVisible(ids.first, ids.second, false, tier);
    }
  }
  ProcessEvents(200);
  auto stats = service->GetMemoryCacheStats();
  EXPECT_EQ(stats.entries, 9u);
  EXPECT_EQ(stats.pinned_entries, 0u);
  EXPECT_EQ(store->Bytes(), 0u);
  EXPECT_EQ(store->MemoryBudget(), service->memory_budget());

  // Half of the cache as the limit: the least recent entries go.
  const auto limit = stats.cache_bytes / 2;
  service->memory_budget()->SetLimitBytes(limit);
  stats = service->GetMemoryCacheStats();
  EXPECT_LT(stats.entries, 9u);
  EXPECT_LE(stats.cache_bytes + stats.held_bytes, limit);

  // Two photos shown again in two tiers: the store holds their pixels too, and the sum of both
  // copies stays within the limit.
  auto       it     = photos.begin();
  const auto first  = (it++)->second;
  const auto second = it->second;
  library->SetThumbnailVisible(first.first, first.second, true, 256);
  library->SetThumbnailVisible(second.first, second.second, true, 512);
  ASSERT_FALSE(WaitForThumbnailRow(backend, first.first, ShowsTier(256)).isEmpty());
  ASSERT_FALSE(WaitForThumbnailRow(backend, second.first, ShowsTier(512)).isEmpty());
  ProcessEvents(100);
  stats = service->GetMemoryCacheStats();
  EXPECT_GT(store->Bytes(), 0u);
  EXPECT_EQ(stats.held_bytes, store->Bytes());
  EXPECT_EQ(stats.pinned_entries, 2u);
  EXPECT_LE(stats.cache_bytes + stats.held_bytes, limit);

  library->SetThumbnailVisible(first.first, first.second, false, 256);
  library->SetThumbnailVisible(second.first, second.second, false, 512);
  ProcessEvents(100);
  EXPECT_EQ(store->Bytes(), 0u);
  EXPECT_EQ(service->GetMemoryCacheStats().held_bytes, 0u);
}

// A replacement of the Library result (a search) keeps the stored thumbnail of a shown photo
// that the new result holds: the row keeps its URL, and the pin of the new tile starts no
// request. The thumbnail of a photo that left goes. A kept thumbnail that no tile pins goes after
// the hold time, and its cache entry stays without a pin.
TEST_F(ThumbnailTests, AReplacementThatKeepsAShownPhotoStartsNoRequestForIt) {
  ApplicationModuleHost backend;
  PinAcceleratorBeforeProjectOpen(backend);
  ASSERT_TRUE(CreateTestProject(backend));
  auto paths = WriteTierPngPhotos(temp_dir_ / "keep_source", "keep-", 2);
  for (auto& path : WriteTierPngPhotos(temp_dir_ / "left_source", "left-", 1)) {
    paths.push_back(std::move(path));
  }
  const auto photos = ImportPhotos(backend, paths);
  ASSERT_EQ(photos.size(), 3u);
  auto service = backend.project()->handler().thumbnail_service();
  ASSERT_NE(service, nullptr);
  auto* library = backend.library();
  auto& thumbs  = library->thumbs();
  auto  store   = thumbs.image_store();
  const auto kept_names = std::set<QString>{QStringLiteral("keep-0.png"), QStringLiteral("keep-1.png")};

  for (const auto& [name, ids] : photos) {
    library->SetThumbnailVisible(ids.first, ids.second, true, 256);
  }
  for (const auto& [name, ids] : photos) {
    ASSERT_FALSE(WaitForThumbnailRow(backend, ids.first, ShowsTier(256)).isEmpty())
        << name.toStdString();
  }
  ProcessEvents(100);
  const auto requests = service->GetMemoryCacheStats().requests;
  // Any thumbnail state change of a kept photo: it must not load again.
  std::set<sl_element_id_t> loaded_again;
  QObject::connect(library, &LibraryModule::ThumbnailUpdated, library,
                   [&loaded_again](uint element_id, const QString&, bool loading, bool,
                                   const QString&) {
                     if (loading) loaded_again.insert(static_cast<sl_element_id_t>(element_id));
                   });

  backend.search()->ApplyFuzzySearch(QStringLiteral("keep"));
  ASSERT_TRUE(WaitForLibraryQuery(backend));
  ASSERT_EQ(library->ShownCount(), 2);
  EXPECT_EQ(thumbs.CarriedTierCount(), 2u);
  for (const auto& [name, ids] : photos) {
    SCOPED_TRACE(name.toStdString());
    const bool kept = kept_names.contains(name);
    EXPECT_EQ(store->Get(ids.first, 256).isNull(), !kept);
    if (kept) {
      // The row of the new result keeps the shown URL; the tile pins it again.
      EXPECT_FALSE(WaitForThumbnailRow(backend, ids.first, ShowsTier(256), 100).isEmpty());
      library->SetThumbnailVisible(ids.first, ids.second, true, 256);
      EXPECT_TRUE(thumbs.IsThumbnailPinned(ids.first));
    }
  }
  EXPECT_EQ(thumbs.CarriedTierCount(), 0u);
  ProcessEvents(200);
  EXPECT_EQ(service->GetMemoryCacheStats().requests, requests);
  EXPECT_TRUE(loaded_again.empty());

  // Back to all photos, and no tile pins the kept ones: after the hold time their stored
  // thumbnails go, and their cache entries stay without pins.
  const auto entries = service->GetMemoryCacheStats().entries;
  backend.search()->ClearFuzzySearch();
  ASSERT_TRUE(WaitForLibraryQuery(backend));
  ASSERT_EQ(library->ShownCount(), 3);
  EXPECT_EQ(thumbs.CarriedTierCount(), 2u);
  ProcessEvents(ThumbnailManager::kCarriedTierHoldMs + 500);
  EXPECT_EQ(thumbs.CarriedTierCount(), 0u);
  EXPECT_EQ(store->Bytes(), 0u);
  const auto stats = service->GetMemoryCacheStats();
  EXPECT_EQ(stats.entries, entries);
  EXPECT_EQ(stats.pinned_entries, 0u);
}

}  // namespace altraw::ui::test
