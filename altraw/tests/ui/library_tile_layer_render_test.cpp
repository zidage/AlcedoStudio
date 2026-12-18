//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The Library tile layer (#1550) on a real graphics device: a frame of three photos shows the
// rounded corners of a photo, the selection outline, and the Delete mark (scrim and saturation
// drop). The software scene graph of the offscreen platform draws no custom material, so the test
// has its own main with the native platform plugin; the window is never shown (grabWindow).

#include <gtest/gtest.h>

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QImage>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QVariantMap>
#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <vector>

#include "ui/album_backend_populated_project_fixture.hpp"
#include "ui/album_backend_test_fixture.hpp"
#include "ui/alcedo_main/album_backend/album_thumbnail_model.hpp"
#include "ui/alcedo_main/album_backend/image_controller.hpp"
#include "ui/alcedo_main/album_backend/library_grid_layout_model.hpp"
#include "ui/alcedo_main/album_backend/library_module.hpp"
#include "ui/alcedo_main/album_backend/library_selection.hpp"
#include "ui/alcedo_main/album_backend/library_tile_layer.hpp"
#include "ui/alcedo_main/album_backend/thumbnail_image_provider.hpp"
#include "ui/alcedo_main/album_backend/thumbnail_manager.hpp"
#include "ui/qt_test_plugin_paths.hpp"

namespace altraw::ui::test {
namespace {

constexpr int   kCell        = 200;
constexpr int   kGap         = 8;
constexpr int   kTile        = kCell - kGap;
constexpr qreal kPhotoRadius = 24.0;
const QColor    kBackground(0, 0, 0);
const QColor    kOutline(255, 255, 255);
const QColor    kPhoto(40, 200, 60);

auto            SelectRhiGraphicsApi() -> bool {
#if defined(Q_OS_WIN)
  QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D11);
#elif defined(Q_OS_MACOS)
  QQuickWindow::setGraphicsApi(QSGRendererInterface::Metal);
#else
  QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);
#endif
  return true;
}

auto WaitUntil(const std::function<bool()>& predicate, int timeoutMs = 15000) -> bool {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) {
      return true;
    }
    ProcessEvents(10);
  }
  return predicate();
}

auto Saturation(const QColor& color) -> int {
  return std::max({color.red(), color.green(), color.blue()}) -
         std::min({color.red(), color.green(), color.blue()});
}

auto Brightness(const QColor& color) -> int { return color.red() + color.green() + color.blue(); }

auto Near(const QColor& a, const QColor& b, int tolerance) -> bool {
  return std::abs(a.red() - b.red()) <= tolerance && std::abs(a.green() - b.green()) <= tolerance &&
         std::abs(a.blue() - b.blue()) <= tolerance;
}

class LibraryTileLayerRenderTest : public ApplicationModuleHostTestFixture {
 protected:
  static void SetUpTestSuite() {
    [[maybe_unused]] static const bool selected = SelectRhiGraphicsApi();
  }

  /// The color of the frame at the item point @p point.
  static auto PixelAt(const QImage& frame, const QPointF& point) -> QColor {
    const qreal dpr = frame.devicePixelRatio();
    return frame.pixelColor(static_cast<int>(point.x() * dpr), static_cast<int>(point.y() * dpr));
  }
};

TEST_F(LibraryTileLayerRenderTest, FrameShowsRoundedCornersTheSelectionOutlineAndTheDeleteMark) {
  ApplicationModuleHost backend;
  const auto            packed = CreatePopulatedPackedProject(temp_dir_, {}, 3);
  ASSERT_TRUE(packed.has_value());
  ASSERT_TRUE(LoadPackedProject(backend, packed->packed_path_));
  ASSERT_TRUE(WaitForLibraryQuery(backend));
  auto* library = backend.library();
  ASSERT_EQ(library->model().count(), 3);

  QQuickWindow window;
  window.setColor(kBackground);
  window.resize(3 * kCell, kCell);

  LibraryGridLayoutModel layout;
  layout.setSource(library->display_model());
  layout.setClassic(true);
  layout.setViewportHeight(kCell);
  layout.setClassicGeometry(3 * kCell, kCell, kCell, kGap);

  auto* layer = new LibraryTileLayer(window.contentItem());
  layer->setSize(QSizeF(3 * kCell, kCell));
  layer->setLibrary(library);
  layer->setLayout(&layout);
  // The test puts the pixels into the image store itself: no thumbnail request.
  layer->setPinsSuspended(true);
  layer->setProperty("cardMode", false);
  layer->setProperty("fitPhoto", false);
  layer->setProperty("wellInset", 0);
  layer->setProperty("textHeight", 0);
  layer->setProperty("photoInset", 0);
  layer->setProperty("minWellHeight", 1);
  layer->setProperty("wellRadius", kPhotoRadius);
  layer->setProperty("photoRadius", kPhotoRadius);
  layer->setProperty("wellBorderWidth", 0);
  layer->setProperty("wellColor", QColor(0, 0, 0, 0));
  layer->setProperty("outlineColor", kOutline);
  layer->setProperty("badgeColor", QColor(20, 20, 20));
  layer->setProperty("badgeBorderColor", QColor(90, 90, 90));
  layer->setProperty("iconColor", QColor(255, 255, 255));
  layer->setProperty("transitionDuration", 0);

  // The photo of each tile: one green 256 px thumbnail.
  std::vector<uint> elements(3, 0);
  ASSERT_TRUE(WaitUntil([&]() {
    for (int index = 0; index < 3; ++index) {
      elements[static_cast<size_t>(index)] =
          layer->tileState(index).value(QStringLiteral("elementId")).toUInt();
      if (elements[static_cast<size_t>(index)] == 0) return false;
    }
    return true;
  }));
  auto store = library->thumbs().image_store();
  ASSERT_NE(store, nullptr);
  for (const auto element : elements) {
    QImage pixels(256, 256, QImage::Format_RGBA8888);
    pixels.fill(kPhoto);
    const auto url = store->Put(element, 256, pixels, {});
    ASSERT_FALSE(url.isEmpty());
    library->thumbs().UpdateThumbnailState(element, url, false, false);
  }

  // Tile 1 is selected; tile 2 has the Delete mark.
  const auto row_of = [&](uint element) {
    return library->model().getItemAt(library->model().rowByElementId(element));
  };
  const auto selected = row_of(elements[1]);
  library->selection()->SetImageSelected(elements[1], selected.value("imageId").toUInt(),
                                         selected.value("fileName").toString(), false, true);
  const auto marked = row_of(elements[2]);
  const auto mark   = backend.images()->SetImageDeleteMark(
      QVariantList{QVariantMap{{"elementId", elements[2]}, {"imageId", marked.value("imageId")}}},
      true);
  ASSERT_TRUE(mark.value("success").toBool()) << mark.value("message").toString().toStdString();

  ASSERT_TRUE(WaitUntil([&]() {
    for (int index = 0; index < 3; ++index) {
      if (layer->shownTier(index) != 256) return false;
    }
    return layer->tileState(1).value(QStringLiteral("selected")).toBool() &&
           layer->tileState(2).value(QStringLiteral("deleteMark")).toBool();
  }));

  QCoreApplication::processEvents();
  const QImage frame = window.grabWindow();
  ASSERT_NE(window.rendererInterface(), nullptr);
  ASSERT_NE(window.rendererInterface()->graphicsApi(), QSGRendererInterface::Software);
  ASSERT_FALSE(frame.isNull());
  if (const QString dump = qEnvironmentVariable("ALCEDO_TILE_LAYER_DUMP"); !dump.isEmpty()) {
    frame.save(dump);
  }

  const auto tile = [&](int index) { return layer->tileRect(index); };
  for (int index = 0; index < 3; ++index) {
    EXPECT_EQ(tile(index), QRectF(index * kCell, 0, kTile, kTile)) << index;
  }

  // Rounded corners: the middle of a photo is the photo, its corner is the window behind it.
  const auto plain = tile(0);
  EXPECT_TRUE(Near(PixelAt(frame, plain.center()), kPhoto, 8))
      << PixelAt(frame, plain.center()).name().toStdString();
  EXPECT_TRUE(Near(PixelAt(frame, plain.topLeft() + QPointF(1.5, 1.5)), kBackground, 8))
      << PixelAt(frame, plain.topLeft() + QPointF(1.5, 1.5)).name().toStdString();
  EXPECT_TRUE(Near(PixelAt(frame, plain.bottomRight() - QPointF(1.5, 1.5)), kBackground, 8));
  // A point of the edge away from the corners is the photo.
  EXPECT_TRUE(Near(PixelAt(frame, QPointF(plain.left() + 0.5, plain.center().y())), kPhoto, 8));

  // Selection outline: the edge of the selected photo is the outline color; the edge of the
  // other photo is the photo.
  const auto chosen = tile(1);
  EXPECT_TRUE(Near(PixelAt(frame, QPointF(chosen.left() + 0.5, chosen.center().y())), kOutline, 24))
      << PixelAt(frame, QPointF(chosen.left() + 0.5, chosen.center().y())).name().toStdString();
  EXPECT_TRUE(Near(PixelAt(frame, QPointF(chosen.center().x(), chosen.top() + 0.5)), kOutline, 24));
  EXPECT_TRUE(Near(PixelAt(frame, chosen.center()), kPhoto, 8));

  // Delete mark: the photo under the scrim is darker and less saturated; the badge sits in the
  // middle.
  const auto deleted = tile(2);
  const auto quarter =
      QPointF(deleted.left() + deleted.width() / 4.0, deleted.top() + deleted.height() / 4.0);
  const auto under  = PixelAt(frame, quarter);
  const auto normal = PixelAt(frame, plain.topLeft() + (quarter - deleted.topLeft()));
  EXPECT_LT(Brightness(under), Brightness(normal) / 2) << under.name().toStdString();
  EXPECT_LT(Saturation(under), Saturation(normal) / 2) << under.name().toStdString();
  EXPECT_FALSE(Near(PixelAt(frame, deleted.center()), under, 4))
      << "no badge in the middle of the Delete mark";
  // The trash icon in the badge: icon-colored pixels within 8 px of the middle.
  int icon_pixels = 0;
  for (qreal dy = -8.0; dy <= 8.0; dy += 1.0) {
    for (qreal dx = -8.0; dx <= 8.0; dx += 1.0) {
      if (Brightness(PixelAt(frame, deleted.center() + QPointF(dx, dy))) > 600) {
        ++icon_pixels;
      }
    }
  }
  EXPECT_GT(icon_pixels, 10) << "no trash icon in the badge";
}

}  // namespace
}  // namespace altraw::ui::test

// The native platform plugin instead of the offscreen one: the custom material of the layer needs
// a graphics device.
int main(int argc, char** argv) {
  altraw::ui::test::ConfigureQtPluginPaths(argc > 0 ? argv[0] : nullptr,
                                           /*force_offscreen=*/false);
  QApplication app(argc, argv);
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
