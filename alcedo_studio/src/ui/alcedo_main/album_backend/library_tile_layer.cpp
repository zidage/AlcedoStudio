//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/library_tile_layer.hpp"

#include <QtGui/rhi/qrhi.h>
#include <qqml.h>

#include <QByteArray>
#include <QEasingCurve>
#include <QMetaObject>
#include <QPainter>
#include <QQuickWindow>
#include <QSGGeometry>
#include <QSGGeometryNode>
#include <QSGMaterial>
#include <QSGMaterialShader>
#include <QSGNode>
#include <QSGRendererInterface>
#include <QSGTexture>
#include <QSvgRenderer>
#include <QVarLengthArray>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <unordered_set>
#include <utility>

#include "ui/alcedo_main/album_backend/album_thumbnail_model.hpp"
#include "ui/alcedo_main/album_backend/library_display_model.hpp"
#include "ui/alcedo_main/album_backend/library_module.hpp"
#include "ui/alcedo_main/album_backend/library_selection.hpp"
#include "ui/alcedo_main/album_backend/thumbnail_image_provider.hpp"
#include "ui/alcedo_main/album_backend/thumbnail_manager.hpp"

namespace alcedo::ui {
namespace {

// State bits of a tile (library_tile.frag).
constexpr float                kTileCard         = 1.0F;
constexpr float                kTileHovered      = 2.0F;
constexpr float                kTileSelected     = 4.0F;
constexpr float                kTileFocused      = 8.0F;
constexpr float                kTilePhoto        = 16.0F;
constexpr float                kTileLoading      = 32.0F;
constexpr float                kTileMissing      = 64.0F;
constexpr float                kTileError        = 128.0F;
constexpr float                kTileDelete       = 256.0F;

/// A thumbnail whose longer edge is at most this goes to an atlas page.
constexpr int                  kAtlasMaxEdge     = 256;
constexpr int                  kAtlasPageSize    = 2048;
/// Shelf heights and slot widths of an atlas page are multiples of this.
constexpr int                  kAtlasGrain       = 16;

/// The values of the QML marks: StaggeredGridMark (27 px), ThumbnailDeleteMark (a 24 or 34 px
/// badge with a 12 or 16 px trash icon over a rgba(6, 6, 6, 0.72) scrim, the photo at
/// saturation -0.65), the error dot (18 px, 8 px from the top-right corner), and the 2 px
/// selection outline.
constexpr float                kLoadingMarkSize  = 27.0F;
constexpr float                kErrorDotSize     = 18.0F;
constexpr float                kErrorDotMargin   = 8.0F;
constexpr float                kOutlineWidth     = 2.0F;
constexpr float                kDeleteSaturation = -0.65F;
constexpr std::array<float, 4> kScrimColor{6.0F / 255.0F, 6.0F / 255.0F, 6.0F / 255.0F, 0.72F};

auto                           BadgeSize(bool compact) -> float { return compact ? 24.0F : 34.0F; }
auto                           TrashSize(bool compact) -> float { return compact ? 12.0F : 16.0F; }

struct ParsedUrl {
  sl_element_id_t element  = 0;
  uint32_t        tier     = 0;
  quint64         revision = 0;
};

auto ParseThumbUrl(const QString& url) -> std::optional<ParsedUrl> {
  ParsedUrl parsed;
  if (url.isEmpty() ||
      !ThumbnailImageStore::ParseUrl(url, &parsed.element, &parsed.tier, &parsed.revision)) {
    return std::nullopt;
  }
  return parsed;
}

auto Lerp(qreal from, qreal to, qreal t) -> qreal { return from + (to - from) * t; }

auto SmoothStep(qreal edge0, qreal edge1, qreal t) -> qreal {
  const qreal x = std::clamp((t - edge0) / (edge1 - edge0), 0.0, 1.0);
  return x * x * (3.0 - 2.0 * x);
}

/// Zoom (#1551): the parts of the progress in which the tiles of the new layout fade in and the
/// held layers fade out, and the opacity under which a held layer is dropped.
constexpr qreal kZoomFadeInEnd       = 0.45;
constexpr qreal kZoomFadeOutStart    = 0.2;
constexpr qreal kZoomFadeOutEnd      = 0.7;
constexpr qreal kZoomMinLayerOpacity = 0.02;
/// Held layers that a run of steps keeps at most (the oldest go first).
constexpr size_t kZoomMaxHeldLayers  = 3;

auto LerpRect(const QRectF& from, const QRectF& to, qreal t) -> QRectF {
  return {Lerp(from.x(), to.x(), t), Lerp(from.y(), to.y(), t), Lerp(from.width(), to.width(), t),
          Lerp(from.height(), to.height(), t)};
}

void PutColor(float* out, const QColor& color) {
  const QColor rgb = color.toRgb();
  out[0]           = static_cast<float>(rgb.redF());
  out[1]           = static_cast<float>(rgb.greenF());
  out[2]           = static_cast<float>(rgb.blueF());
  out[3]           = static_cast<float>(rgb.alphaF());
}

// ── Textures ──

/// An RGBA8 texture that the layer fills with sub-image uploads: an atlas page, the texture of
/// one photo, or the icons. The upload happens when a material binds it.
class TileTexture final : public QSGTexture {
 public:
  explicit TileTexture(QSize size) : size_(size) { setFiltering(QSGTexture::Linear); }
  ~TileTexture() override { delete texture_; }
  TileTexture(const TileTexture&)                                  = delete;
  auto               operator=(const TileTexture&) -> TileTexture& = delete;

  [[nodiscard]] auto comparisonKey() const -> qint64 override {
    return static_cast<qint64>(reinterpret_cast<qintptr>(this));
  }
  [[nodiscard]] auto rhiTexture() const -> QRhiTexture* override { return texture_; }
  [[nodiscard]] auto textureSize() const -> QSize override { return size_; }
  [[nodiscard]] auto hasAlphaChannel() const -> bool override { return true; }
  [[nodiscard]] auto hasMipmaps() const -> bool override { return false; }

  /// Upload @p image (QImage::Format_RGBA8888) with its top-left corner at @p at.
  void Upload(QPoint at, QImage image) { uploads_.emplace_back(at, std::move(image)); }

  void commitTextureOperations(QRhi* rhi, QRhiResourceUpdateBatch* batch) override {
    if (texture_ == nullptr) {
      texture_ = rhi->newTexture(QRhiTexture::RGBA8, size_);
      texture_->setName(QByteArrayLiteral("Library tile texture"));
      if (!texture_->create()) {
        delete texture_;
        texture_ = nullptr;
        uploads_.clear();
        return;
      }
    }
    if (uploads_.empty()) {
      return;
    }
    QVarLengthArray<QRhiTextureUploadEntry, 16> entries;
    for (auto& [at, image] : uploads_) {
      QRhiTextureSubresourceUploadDescription description(image);
      description.setDestinationTopLeft(at);
      entries.append(QRhiTextureUploadEntry(0, 0, description));
    }
    QRhiTextureUploadDescription upload;
    upload.setEntries(entries.cbegin(), entries.cend());
    batch->uploadTexture(texture_, upload);
    uploads_.clear();
  }

 private:
  QSize                                  size_;
  QRhiTexture*                           texture_ = nullptr;
  std::vector<std::pair<QPoint, QImage>> uploads_;
};

/// One atlas page: shelves of slots of one size each. A thumbnail takes a free slot of a shelf of
/// its size class, or a new shelf below the last one.
class AtlasPage {
 public:
  AtlasPage() : texture_(QSize(kAtlasPageSize, kAtlasPageSize)) {}

  /// A slot for an image of @p size (1 px of space on each side), or nullopt when the page is
  /// full.
  auto Allocate(QSize size) -> std::optional<QRect> {
    const int width  = RoundUp(size.width() + 2);
    const int height = RoundUp(size.height() + 2);
    for (auto& shelf : shelves_) {
      if (shelf.width != width || shelf.height != height) {
        continue;
      }
      for (size_t i = 0; i < shelf.used.size(); ++i) {
        if (!shelf.used[i]) {
          shelf.used[i] = true;
          ++used_;
          return QRect(static_cast<int>(i) * width, shelf.y, width, height);
        }
      }
    }
    if (next_y_ + height > kAtlasPageSize || width > kAtlasPageSize) {
      return std::nullopt;
    }
    Shelf shelf{.y      = next_y_,
                .width  = width,
                .height = height,
                .used   = std::vector<bool>(static_cast<size_t>(kAtlasPageSize / width), false)};
    next_y_ += height;
    shelf.used[0] = true;
    ++used_;
    shelves_.push_back(std::move(shelf));
    return QRect(0, shelves_.back().y, width, height);
  }

  void Free(const QRect& slot) {
    for (auto& shelf : shelves_) {
      if (shelf.y == slot.y() && shelf.width == slot.width() && shelf.height == slot.height()) {
        const auto i = static_cast<size_t>(slot.x() / shelf.width);
        if (i < shelf.used.size() && shelf.used[i]) {
          shelf.used[i] = false;
          --used_;
        }
        return;
      }
    }
  }

  [[nodiscard]] auto Empty() const -> bool { return used_ == 0; }
  [[nodiscard]] auto texture() -> TileTexture* { return &texture_; }

 private:
  struct Shelf {
    int               y      = 0;
    int               width  = 0;
    int               height = 0;
    std::vector<bool> used;
  };
  static auto RoundUp(int value) -> int {
    return (value + kAtlasGrain - 1) / kAtlasGrain * kAtlasGrain;
  }

  TileTexture        texture_;
  std::vector<Shelf> shelves_;
  int                next_y_ = 0;
  int                used_   = 0;
};

/// The texture of the pixels of one photo: a slot of an atlas page or a texture of its own.
struct PhotoTexture {
  TileTexture*                 texture = nullptr;
  AtlasPage*                   page    = nullptr;
  QRect                        slot{};
  QSize                        size{};
  std::unique_ptr<TileTexture> own;

  /// Normalized texture rectangle of the pixels.
  [[nodiscard]] auto           UvRect() const -> QRectF {
    const QSizeF  texture_size = texture != nullptr ? QSizeF(texture->textureSize()) : QSizeF(1, 1);
    const QPointF origin = page != nullptr ? QPointF(slot.x() + 1, slot.y() + 1) : QPointF();
    return {origin.x() / texture_size.width(), origin.y() / texture_size.height(),
                      size.width() / texture_size.width(), size.height() / texture_size.height()};
  }
};

// ── Material ──

/// The uniform values after qt_Matrix and qt_Opacity (library_tile.frag, std140).
struct TileUniforms {
  float card_radius       = 0.0F;
  float well_radius       = 0.0F;
  float well_border_width = 0.0F;
  float photo_radius      = 0.0F;
  float photo_inset       = 0.0F;
  float outline_width     = 0.0F;
  float badge_size        = 0.0F;
  float trash_size        = 0.0F;
  float missing_size      = 0.0F;
  float mark_size         = 0.0F;
  float dot_size          = 0.0F;
  float dot_margin        = 0.0F;
  float wave_phase        = 0.0F;
  float wave_animated     = 0.0F;
  float delete_saturation = 0.0F;
  float card_color[4]{};
  float card_hover_color[4]{};
  float well_color[4]{};
  float well_border_color[4]{};
  float outline_color[4]{};
  float focus_color[4]{};
  float scrim_color[4]{};
  float badge_color[4]{};
  float badge_border_color[4]{};
  float icon_color[4]{};
  float muted_icon_color[4]{};
  float danger_color[4]{};
  float danger_tint_color[4]{};
  float mark_tile_color[4]{};
  float mark_wave_color[4]{};
  float trash_uv[4]{};
  float missing_uv[4]{};
};
constexpr int kUniformMatrixBytes = 64;
constexpr int kUniformOpacityAt   = 64;
constexpr int kUniformTailAt      = 68;
static_assert(sizeof(TileUniforms) == 400 - kUniformTailAt, "std140 block of library_tile.frag");

class TileMaterial final : public QSGMaterial {
 public:
  TileMaterial() { setFlag(QSGMaterial::Blending, true); }

  [[nodiscard]] auto type() const -> QSGMaterialType* override {
    static QSGMaterialType material_type;
    return &material_type;
  }
  [[nodiscard]] auto createShader(QSGRendererInterface::RenderMode) const
      -> QSGMaterialShader* override;
  [[nodiscard]] auto compare(const QSGMaterial* other) const -> int override {
    const auto* material = static_cast<const TileMaterial*>(other);
    if (photo != material->photo) {
      return photo < material->photo ? -1 : 1;
    }
    if (icons != material->icons) {
      return icons < material->icons ? -1 : 1;
    }
    return std::memcmp(&uniforms, &material->uniforms, sizeof(TileUniforms));
  }

  QSGTexture*  photo = nullptr;
  QSGTexture*  icons = nullptr;
  TileUniforms uniforms{};
};

class TileMaterialShader final : public QSGMaterialShader {
 public:
  TileMaterialShader() {
    setShaderFileName(VertexStage, QStringLiteral(":/shaders/library_tile/library_tile.vert.qsb"));
    setShaderFileName(FragmentStage,
                      QStringLiteral(":/shaders/library_tile/library_tile.frag.qsb"));
  }

  auto updateUniformData(RenderState& state, QSGMaterial* new_material, QSGMaterial*)
      -> bool override {
    QByteArray* buffer = state.uniformData();
    Q_ASSERT(buffer->size() >= 400);
    if (state.isMatrixDirty()) {
      std::memcpy(buffer->data(), state.combinedMatrix().constData(), kUniformMatrixBytes);
    }
    if (state.isOpacityDirty()) {
      const float opacity = state.opacity();
      std::memcpy(buffer->data() + kUniformOpacityAt, &opacity, sizeof(float));
    }
    const auto* material = static_cast<const TileMaterial*>(new_material);
    std::memcpy(buffer->data() + kUniformTailAt, &material->uniforms, sizeof(TileUniforms));
    return true;
  }

  void updateSampledImage(RenderState& state, int binding, QSGTexture** texture,
                          QSGMaterial* new_material, QSGMaterial*) override {
    auto*       material = static_cast<TileMaterial*>(new_material);
    QSGTexture* bound    = binding == 1 ? material->photo : material->icons;
    if (bound != nullptr) {
      bound->commitTextureOperations(state.rhi(), state.resourceUpdateBatch());
    }
    *texture = bound;
  }
};

auto TileMaterial::createShader(QSGRendererInterface::RenderMode) const -> QSGMaterialShader* {
  return new TileMaterialShader;
}

// ── Geometry ──

struct TileVertex {
  float x, y;
  float local_x, local_y, width, height;
  float well_x, well_y, well_w, well_h;
  float photo_x, photo_y, photo_w, photo_h;
  float u0, v0, u1, v1;
  float bits, opacity, unused0, unused1;
};
static_assert(sizeof(TileVertex) == 22 * sizeof(float));

auto TileAttributes() -> const QSGGeometry::AttributeSet& {
  static const QSGGeometry::Attribute kAttributes[] = {
      QSGGeometry::Attribute::createWithAttributeType(0, 2, QSGGeometry::FloatType,
                                                      QSGGeometry::PositionAttribute),
      QSGGeometry::Attribute::createWithAttributeType(1, 4, QSGGeometry::FloatType,
                                                      QSGGeometry::UnknownAttribute),
      QSGGeometry::Attribute::createWithAttributeType(2, 4, QSGGeometry::FloatType,
                                                      QSGGeometry::UnknownAttribute),
      QSGGeometry::Attribute::createWithAttributeType(3, 4, QSGGeometry::FloatType,
                                                      QSGGeometry::UnknownAttribute),
      QSGGeometry::Attribute::createWithAttributeType(4, 4, QSGGeometry::FloatType,
                                                      QSGGeometry::UnknownAttribute),
      QSGGeometry::Attribute::createWithAttributeType(5, 4, QSGGeometry::FloatType,
                                                      QSGGeometry::UnknownAttribute),
  };
  static const QSGGeometry::AttributeSet kSet = {6, sizeof(TileVertex), kAttributes};
  return kSet;
}

/// One drawn tile of a frame.
struct DrawnTile {
  QRectF       drawn{};  ///< Layer coordinates.
  QSizeF       size{};   ///< Tile coordinates span (0, 0) to size.
  QRectF       well{};
  QRectF       photo{};
  QRectF       uv{};
  float        bits    = 0.0F;
  float        opacity = 1.0F;
  TileTexture* texture = nullptr;
  /// Draw order: a tile of a lower layer draws below a tile of a higher one.
  int          layer   = 0;
};

/// The scene graph root of the layer: the textures and one geometry node for each texture.
class TileRootNode final : public QSGNode {
 public:
  ~TileRootNode() override {
    // The geometry nodes are children and go with the node; their materials name the textures
    // below only by pointer.
    photos.clear();
    pages.clear();
  }

  /// Put the pixels of @p element: a free atlas slot for a thumbnail of the atlas size, its own
  /// texture otherwise.
  void PutPhoto(sl_element_id_t element, QImage image) {
    DropPhoto(element);
    if (image.isNull()) {
      return;
    }
    if (image.format() != QImage::Format_RGBA8888 &&
        image.format() != QImage::Format_RGBA8888_Premultiplied) {
      image.convertTo(QImage::Format_RGBA8888);
    }
    PhotoTexture photo;
    photo.size = image.size();
    if (std::max(image.width(), image.height()) <= kAtlasMaxEdge) {
      for (auto& page : pages) {
        if (const auto slot = page->Allocate(image.size()); slot.has_value()) {
          photo.page = page.get();
          photo.slot = *slot;
          break;
        }
      }
      if (photo.page == nullptr) {
        pages.push_back(std::make_unique<AtlasPage>());
        photo.page = pages.back().get();
        photo.slot = *photo.page->Allocate(image.size());
      }
      photo.texture = photo.page->texture();
      photo.texture->Upload(photo.slot.topLeft() + QPoint(1, 1), std::move(image));
    } else {
      photo.own     = std::make_unique<TileTexture>(image.size());
      photo.texture = photo.own.get();
      photo.texture->Upload(QPoint(0, 0), std::move(image));
    }
    photos.emplace(element, std::move(photo));
  }

  void DropPhoto(sl_element_id_t element) {
    const auto it = photos.find(element);
    if (it == photos.end()) {
      return;
    }
    if (it->second.page != nullptr) {
      it->second.page->Free(it->second.slot);
    }
    photos.erase(it);
  }

  /// Release the atlas pages without a thumbnail, except one.
  void ReleaseEmptyPages() {
    bool kept = false;
    for (auto it = pages.begin(); it != pages.end();) {
      if ((*it)->Empty() && kept) {
        it = pages.erase(it);
        continue;
      }
      kept = kept || (*it)->Empty();
      ++it;
    }
  }

  std::vector<std::unique_ptr<AtlasPage>>           pages;
  std::unordered_map<sl_element_id_t, PhotoTexture> photos;
  std::unique_ptr<TileTexture>                      icons;
  QImage                                            icon_image;
  /// The icon sizes of icon_image: the trash icon and the missing-source icon, in pixels.
  QSize                                             icon_key{};
  QRectF                                            trash_uv{};
  QRectF                                            missing_uv{};
  std::vector<QSGGeometryNode*>                     groups;
};

/// The trash icon and the missing-source icon, side by side, at @p trash_px and @p missing_px.
auto RenderIcons(int trash_px, int missing_px, QRectF* trash_uv, QRectF* missing_uv) -> QImage {
  QImage image(trash_px + missing_px + 2, std::max(trash_px, missing_px),
               QImage::Format_RGBA8888_Premultiplied);
  image.fill(Qt::transparent);
  QPainter painter(&image);
  painter.setRenderHint(QPainter::Antialiasing);
  QSvgRenderer trash(QStringLiteral(":/panel_icons/trash.svg"));
  trash.render(&painter, QRectF(0, 0, trash_px, trash_px));
  QSvgRenderer missing(QStringLiteral(":/panel_icons/photo-off.svg"));
  missing.render(&painter, QRectF(trash_px + 2, 0, missing_px, missing_px));
  painter.end();
  const qreal width  = image.width();
  const qreal height = image.height();
  *trash_uv          = QRectF(0, 0, trash_px / width, trash_px / height);
  *missing_uv        = QRectF((trash_px + 2) / width, 0, missing_px / width, missing_px / height);
  return image;
}

}  // namespace

// ── LibraryTileLayer ──

LibraryTileLayer::LibraryTileLayer(QQuickItem* parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
  pixel_pool_.setMaxThreadCount(2);
  // The progress runs linearly in time; the moves ease it (ProgressEase).
  transition_.setStartValue(0.0);
  transition_.setEndValue(1.0);
  transition_.setEasingCurve(QEasingCurve::Linear);
  connect(&transition_, &QVariantAnimation::valueChanged, this, [this](const QVariant&) {
    update();
    emit transitionProgressChanged();
    if (held_captions_) {
      emit heldLayerChanged();
    }
  });
  connect(&transition_, &QVariantAnimation::finished, this, &LibraryTileLayer::EndTransition);
  style_.outline_color = QColor(Qt::white);
  drag_rest_timer_.setSingleShot(true);
  drag_rest_timer_.setInterval(kDragRestMs);
  connect(&drag_rest_timer_, &QTimer::timeout, this, &LibraryTileLayer::ScheduleRefresh);
}

LibraryTileLayer::~LibraryTileLayer() {
  // The pixel reads post their results to this object.
  pixel_pool_.clear();
  pixel_pool_.waitForDone();
  ReleaseAllPins();
}

auto LibraryTileLayer::library() const -> QObject* { return library_.data(); }

auto LibraryTileLayer::Library() const -> LibraryModule* {
  return qobject_cast<LibraryModule*>(library_.data());
}

void LibraryTileLayer::setLibrary(QObject* library) {
  if (library == library_.data()) {
    return;
  }
  ReleaseAllPins();
  for (const auto& connection : library_connections_) {
    QObject::disconnect(connection);
  }
  library_connections_.clear();
  library_ = library;
  ConnectLibrary();
  emit libraryChanged();
  ScheduleRefresh();
}

void LibraryTileLayer::ConnectLibrary() {
  auto* module = Library();
  if (module == nullptr) {
    return;
  }
  const auto refresh   = [this]() { ScheduleRefresh(); };
  auto*      display   = module->display_model();
  auto*      photos    = &module->model();
  library_connections_ = {
      connect(display, &QAbstractItemModel::modelReset, this, refresh),
      connect(display, &QAbstractItemModel::rowsInserted, this, refresh),
      connect(display, &QAbstractItemModel::rowsRemoved, this, refresh),
      connect(display, &QAbstractItemModel::dataChanged, this, refresh),
      connect(display, &LibraryDisplayModel::PagesChanged, this, refresh),
      connect(photos, &QAbstractItemModel::modelReset, this, refresh),
      connect(photos, &QAbstractItemModel::dataChanged, this, refresh),
      connect(photos, &AlbumThumbnailModel::thumbnailUpdated, this, refresh),
      // Emitted inside the replacement of the rows: the refresh pins after it.
      connect(module, &LibraryModule::thumbnailPinGenerationChanged, this, refresh),
      connect(module->selection(), &LibrarySelection::SelectionChanged, this,
              [this]() { update(); }),
  };
}

void LibraryTileLayer::setLayout(LibraryGridLayoutModel* layout) {
  if (layout == layout_.data()) {
    return;
  }
  for (const auto& connection : layout_connections_) {
    QObject::disconnect(connection);
  }
  layout_connections_.clear();
  layout_ = layout;
  if (layout != nullptr) {
    const auto refresh  = [this]() { ScheduleRefresh(); };
    layout_connections_ = {
        connect(layout, &LibraryGridLayoutModel::tilesChanged, this, refresh),
        connect(layout, &LibraryGridLayoutModel::geometryChanged, this, refresh),
        connect(layout, &QAbstractItemModel::modelReset, this, refresh),
    };
  }
  emit layoutChanged();
  ScheduleRefresh();
}

void LibraryTileLayer::setSectionRows(bool value) {
  if (value == section_rows_) {
    return;
  }
  section_rows_ = value;
  emit geometryChanged();
  ScheduleRefresh();
}

#define ALCEDO_TILE_LAYER_SETTER(name, field, signal) \
  void LibraryTileLayer::name(qreal value) {          \
    if (!std::isfinite(value) || value == (field)) {  \
      return;                                         \
    }                                                 \
    (field) = value;                                  \
    emit signal();                                    \
    ScheduleRefresh();                                \
  }

ALCEDO_TILE_LAYER_SETTER(setContentX, content_x_, geometryChanged)
ALCEDO_TILE_LAYER_SETTER(setCellWidth, cell_width_, geometryChanged)
ALCEDO_TILE_LAYER_SETTER(setCellHeight, cell_height_, geometryChanged)
ALCEDO_TILE_LAYER_SETTER(setCellMargin, cell_margin_, geometryChanged)

#undef ALCEDO_TILE_LAYER_SETTER

void LibraryTileLayer::setContentY(qreal value) {
  if (!std::isfinite(value) || value == content_y_) {
    return;
  }
  // The direction of a scroll; a zoom moves the view to its anchor, which is no scroll.
  if (!pins_suspended_ && !zoom_.has_value()) {
    scroll_direction_ = value > content_y_ ? 1 : -1;
  }
  content_y_ = value;
  if (scroll_dragging_) {
    drag_rest_timer_.start();
  }
  emit geometryChanged();
  ScheduleRefresh();
}

void LibraryTileLayer::setPinMaxEdge(int value) {
  if (value == pin_max_edge_) {
    return;
  }
  pin_max_edge_ = value;
  emit pinsChanged();
  ScheduleRefresh();
}

void LibraryTileLayer::setPinsSuspended(bool value) {
  if (value == pins_suspended_) {
    return;
  }
  pins_suspended_ = value;
  emit pinsChanged();
  ScheduleRefresh();
}

void LibraryTileLayer::setPrefetchRowsAhead(int value) {
  value = std::max(0, value);
  if (value == prefetch_rows_ahead_) {
    return;
  }
  prefetch_rows_ahead_ = value;
  emit pinsChanged();
  ScheduleRefresh();
}

void LibraryTileLayer::setPrefetchRowsBehind(int value) {
  value = std::max(0, value);
  if (value == prefetch_rows_behind_) {
    return;
  }
  prefetch_rows_behind_ = value;
  emit pinsChanged();
  ScheduleRefresh();
}

void LibraryTileLayer::setScrollDragging(bool value) {
  if (value == scroll_dragging_) {
    return;
  }
  scroll_dragging_ = value;
  if (value) {
    drag_rest_timer_.start();
  } else {
    drag_rest_timer_.stop();
  }
  emit pinsChanged();
  ScheduleRefresh();
}

void LibraryTileLayer::setHoveredIndex(int value) {
  if (value == hovered_index_) {
    return;
  }
  hovered_index_ = value;
  emit stateChanged();
  update();
}

void LibraryTileLayer::setFocusedIndex(int value) {
  if (value == focused_index_) {
    return;
  }
  focused_index_ = value;
  emit stateChanged();
  update();
}

template <typename T>
void LibraryTileLayer::SetStyleValue(T& field, const T& value) {
  if (field == value) {
    return;
  }
  field = value;
  emit styleChanged();
  update();
}

void LibraryTileLayer::setCardMode(bool value) { SetStyleValue(style_.card_mode, value); }
void LibraryTileLayer::setFitPhoto(bool value) { SetStyleValue(style_.fit_photo, value); }
void LibraryTileLayer::setWellInset(qreal value) { SetStyleValue(style_.well_inset, value); }
void LibraryTileLayer::setTextHeight(qreal value) { SetStyleValue(style_.text_height, value); }
void LibraryTileLayer::setTextGap(qreal value) { SetStyleValue(style_.text_gap, value); }
void LibraryTileLayer::setMinWellHeight(qreal value) {
  SetStyleValue(style_.min_well_height, value);
}
void LibraryTileLayer::setPhotoInset(qreal value) { SetStyleValue(style_.photo_inset, value); }
void LibraryTileLayer::setCardRadius(qreal value) { SetStyleValue(style_.card_radius, value); }
void LibraryTileLayer::setWellRadius(qreal value) { SetStyleValue(style_.well_radius, value); }
void LibraryTileLayer::setWellBorderWidth(qreal value) {
  SetStyleValue(style_.well_border_width, value);
}
void LibraryTileLayer::setPhotoRadius(qreal value) { SetStyleValue(style_.photo_radius, value); }
void LibraryTileLayer::setCompactMarks(bool value) { SetStyleValue(style_.compact_marks, value); }
void LibraryTileLayer::setMissingIconSize(qreal value) {
  SetStyleValue(style_.missing_icon_size, value);
}
void LibraryTileLayer::setCardColor(const QColor& value) {
  SetStyleValue(style_.card_color, value);
}
void LibraryTileLayer::setCardHoverColor(const QColor& value) {
  SetStyleValue(style_.card_hover_color, value);
}
void LibraryTileLayer::setWellColor(const QColor& value) {
  SetStyleValue(style_.well_color, value);
}
void LibraryTileLayer::setWellBorderColor(const QColor& value) {
  SetStyleValue(style_.well_border_color, value);
}
void LibraryTileLayer::setOutlineColor(const QColor& value) {
  SetStyleValue(style_.outline_color, value);
}
void LibraryTileLayer::setFocusColor(const QColor& value) {
  SetStyleValue(style_.focus_color, value);
}
void LibraryTileLayer::setBadgeColor(const QColor& value) {
  SetStyleValue(style_.badge_color, value);
}
void LibraryTileLayer::setBadgeBorderColor(const QColor& value) {
  SetStyleValue(style_.badge_border_color, value);
}
void LibraryTileLayer::setIconColor(const QColor& value) {
  SetStyleValue(style_.icon_color, value);
}
void LibraryTileLayer::setMutedIconColor(const QColor& value) {
  SetStyleValue(style_.muted_icon_color, value);
}
void LibraryTileLayer::setDangerColor(const QColor& value) {
  SetStyleValue(style_.danger_color, value);
}
void LibraryTileLayer::setDangerTintColor(const QColor& value) {
  SetStyleValue(style_.danger_tint_color, value);
}
void LibraryTileLayer::setMarkTileColor(const QColor& value) {
  SetStyleValue(style_.mark_tile_color, value);
}
void LibraryTileLayer::setMarkWaveColor(const QColor& value) {
  SetStyleValue(style_.mark_wave_color, value);
}
void LibraryTileLayer::setLoadingAnimated(bool value) {
  SetStyleValue(style_.loading_animated, value);
}

void LibraryTileLayer::setLoadingPhase(qreal value) {
  if (value == style_.loading_phase) {
    return;
  }
  style_.loading_phase = value;
  emit loadingPhaseChanged();
  // The shared wave clock ticks for every holder; only a shown loading mark needs a new frame.
  if (has_loading_tiles_) {
    update();
  }
}

void LibraryTileLayer::setTransitionDuration(int value) {
  value = std::max(0, value);
  if (value == transition_duration_) {
    return;
  }
  transition_duration_ = value;
  emit transitionChanged();
}

void LibraryTileLayer::setCaptionFadeDuration(int value) {
  value = std::max(0, value);
  if (value == caption_fade_duration_) {
    return;
  }
  caption_fade_duration_ = value;
  emit transitionChanged();
}

void LibraryTileLayer::setChangeTransitionLimit(int value) {
  if (value == change_transition_limit_) {
    return;
  }
  change_transition_limit_ = value;
  emit transitionChanged();
}

auto LibraryTileLayer::transitionRunning() const -> bool {
  return transition_.state() == QAbstractAnimation::Running;
}

void LibraryTileLayer::SetHasLoadingTiles(bool value) {
  if (value == has_loading_tiles_) {
    return;
  }
  has_loading_tiles_ = value;
  emit hasLoadingTilesChanged();
}

void LibraryTileLayer::geometryChange(const QRectF& new_geometry, const QRectF& old_geometry) {
  QQuickItem::geometryChange(new_geometry, old_geometry);
  if (new_geometry.size() != old_geometry.size()) {
    ScheduleRefresh();
  }
}

void LibraryTileLayer::itemChange(ItemChange change, const ItemChangeData& value) {
  QQuickItem::itemChange(change, value);
  if (change == ItemSceneChange || change == ItemVisibleHasChanged) {
    ScheduleRefresh();
  }
}

void LibraryTileLayer::releaseResources() {
  // The textures belong to the root node, which the scene graph deletes with the item's node.
}

// ── Tiles ──

auto LibraryTileLayer::ElementAt(int index) const -> sl_element_id_t {
  auto* module = Library();
  if (module == nullptr || index < 0) {
    return 0;
  }
  const auto file_id = module->display_model()->FileIdAt(index);
  if (file_id == 0) {
    return 0;
  }
  const auto* item = module->model().itemByFile(file_id);
  return item != nullptr ? item->element_id : 0;
}

auto LibraryTileLayer::OccurrenceKeyAt(int index) const -> QString {
  auto* module = Library();
  if (module == nullptr || index < 0) {
    return {};
  }
  if (const auto* item = module->display_model()->ItemAt(index); item != nullptr) {
    return LibraryDisplayModel::Key(item->identity);
  }
  return {};
}

auto LibraryTileLayer::TileOf(int index) const -> std::optional<Tile> {
  const QRectF view(0, 0, width(), height());
  if (section_rows_) {
    for (const auto& row : section_rows_list_) {
      if (!row.item || index < row.first || index >= row.first + row.count) {
        continue;
      }
      const QPointF origin = row.item->mapToItem(this, QPointF(0, 0));
      const QRectF  rect(origin.x() + (index - row.first) * cell_width_ + cell_margin_,
                         origin.y() + cell_margin_, std::max(1.0, cell_width_ - 2 * cell_margin_),
                         std::max(1.0, cell_height_ - 2 * cell_margin_));
      return Tile{.index = index, .rect = rect, .in_view = rect.intersects(view)};
    }
    return std::nullopt;
  }
  if (!layout_) {
    return std::nullopt;
  }
  const auto tile = layout_->TileAt(index);
  if (!tile.has_value()) {
    return std::nullopt;
  }
  const QRectF rect(tile->x - content_x_, tile->y - content_y_, tile->width, tile->height);
  return Tile{.index = index, .rect = rect, .in_view = rect.intersects(view)};
}

auto LibraryTileLayer::CollectTiles(bool with_prefetch) const -> std::vector<Tile> {
  std::vector<Tile> tiles;
  const QRectF      view(0, 0, width(), height());
  if (view.isEmpty()) {
    return tiles;
  }
  if (section_rows_) {
    const qreal above = with_prefetch ? PrefetchRowsAbove() * cell_height_ : 0.0;
    const qreal below = with_prefetch ? PrefetchRowsBelow() * cell_height_ : 0.0;
    for (const auto& row : section_rows_list_) {
      if (!row.item || row.count <= 0) {
        continue;
      }
      const QPointF origin = row.item->mapToItem(this, QPointF(0, 0));
      if (origin.y() + cell_height_ <= -above || origin.y() >= view.height() + below) {
        continue;
      }
      for (int k = 0; k < row.count; ++k) {
        const QRectF rect(origin.x() + k * cell_width_ + cell_margin_, origin.y() + cell_margin_,
                          std::max(1.0, cell_width_ - 2 * cell_margin_),
                          std::max(1.0, cell_height_ - 2 * cell_margin_));
        const bool   in_view = rect.intersects(view);
        if (in_view || with_prefetch) {
          tiles.push_back(Tile{
              .index = row.first + k, .rect = rect, .in_view = in_view, .prefetch = !in_view});
        }
      }
    }
    std::sort(tiles.begin(), tiles.end(),
              [](const Tile& a, const Tile& b) { return a.index < b.index; });
    return tiles;
  }
  if (!layout_) {
    return tiles;
  }
  // A zoom step to larger tiles draws the new layout smaller at its start (the scale 1/s about
  // the focus point): it shows the rows above and below the view as well.
  qreal top    = 0.0;
  qreal bottom = view.height();
  if (zoom_.has_value() && zoom_->scale > 1.0) {
    const qreal focus_y = zoom_->focus.y();
    top                 = focus_y - focus_y * zoom_->scale;
    bottom              = focus_y + (view.height() - focus_y) * zoom_->scale;
  }
  const qreal pitch = layout_->RowPitch();
  const qreal above = with_prefetch ? PrefetchRowsAbove() * pitch : 0.0;
  const qreal below = with_prefetch ? PrefetchRowsBelow() * pitch : 0.0;
  const auto  range = layout_->IndexRangeAt(content_y_ + top - above, content_y_ + bottom + below);
  for (int index = range.first; index <= range.last; ++index) {
    const auto tile = layout_->TileAt(index);
    if (!tile.has_value()) {
      continue;
    }
    const QRectF rect(tile->x - content_x_, tile->y - content_y_, tile->width, tile->height);
    const bool   in_view = rect.intersects(view);
    const bool   in_zoom = rect.bottom() > top && rect.top() < bottom;
    if (in_view || in_zoom || with_prefetch) {
      tiles.push_back(Tile{
          .index = index, .rect = rect, .in_view = in_view, .prefetch = !in_view && !in_zoom});
    }
  }
  return tiles;
}

auto LibraryTileLayer::PrefetchRowsAbove() const -> int {
  return scroll_direction_ < 0 ? prefetch_rows_ahead_ : prefetch_rows_behind_;
}

auto LibraryTileLayer::PrefetchRowsBelow() const -> int {
  return scroll_direction_ < 0 ? prefetch_rows_behind_ : prefetch_rows_ahead_;
}

auto LibraryTileLayer::PinRank(const Tile& tile) const -> int {
  if (!tile.prefetch) {
    return 0;
  }
  const bool below_view = tile.rect.top() >= height();
  return below_view == (scroll_direction_ >= 0) ? 1 : 2;
}

auto LibraryTileLayer::WellRect(const QSizeF& size) const -> QRectF {
  const qreal inset  = style_.well_inset;
  const qreal text   = style_.text_height;
  const qreal gap    = text > 0.0 ? style_.text_gap : 0.0;
  const qreal height = std::max(style_.min_well_height, size.height() - text - inset * 2.0 - gap);
  return {inset, inset, std::max(1.0, size.width() - inset * 2.0), height};
}

auto LibraryTileLayer::PhotoFrame(const QSizeF& size) const -> QRectF {
  const qreal  inset = style_.photo_inset;
  const QRectF well  = WellRect(size);
  return well.adjusted(inset, inset, -inset, -inset);
}

void LibraryTileLayer::PaintedPhoto(const QRectF& frame, const QSize& pixel_size, QRectF* painted,
                                    QRectF* source) const {
  *painted = frame;
  *source  = QRectF(0, 0, 1, 1);
  if (pixel_size.isEmpty() || frame.isEmpty()) {
    return;
  }
  const qreal image_aspect = static_cast<qreal>(pixel_size.width()) / pixel_size.height();
  const qreal frame_aspect = frame.width() / frame.height();
  if (style_.fit_photo) {
    if (image_aspect > frame_aspect) {
      const qreal height = frame.width() / image_aspect;
      *painted =
          QRectF(frame.x(), frame.y() + (frame.height() - height) / 2.0, frame.width(), height);
    } else {
      const qreal width = frame.height() * image_aspect;
      *painted =
          QRectF(frame.x() + (frame.width() - width) / 2.0, frame.y(), width, frame.height());
    }
    return;
  }
  // Fill: the middle of the pixels with the aspect of the frame.
  if (image_aspect > frame_aspect) {
    const qreal part = frame_aspect / image_aspect;
    *source          = QRectF((1.0 - part) / 2.0, 0.0, part, 1.0);
  } else {
    const qreal part = image_aspect / frame_aspect;
    *source          = QRectF(0.0, (1.0 - part) / 2.0, 1.0, part);
  }
}

// ── Pins and pixels ──

void LibraryTileLayer::ScheduleRefresh() {
  update();
  if (refresh_pending_) {
    return;
  }
  refresh_pending_ = true;
  QMetaObject::invokeMethod(this, &LibraryTileLayer::Refresh, Qt::QueuedConnection);
}

void LibraryTileLayer::Refresh() {
  refresh_pending_ = false;
  auto* module     = Library();
  if (module == nullptr) {
    return;
  }
  auto        tiles  = isVisible() ? CollectTiles(true) : std::vector<Tile>{};
  const auto& photos = module->model();
  // The order of the pins and of their requests (#1552): the view, then the rows ahead, then the
  // rows behind, the nearest row first.
  const qreal view_height = height();
  const auto  distance    = [view_height](const Tile& tile) -> qreal {
    if (!tile.prefetch) {
      return 0.0;
    }
    return tile.rect.top() >= view_height ? tile.rect.top() - view_height : -tile.rect.bottom();
  };
  std::stable_sort(tiles.begin(), tiles.end(), [&](const Tile& a, const Tile& b) {
    const int rank_a = PinRank(a);
    const int rank_b = PinRank(b);
    if (rank_a != rank_b) {
      return rank_a < rank_b;
    }
    return distance(a) < distance(b);
  });
  std::vector<WantedPin>              wanted;
  std::unordered_set<sl_element_id_t> tracked;
  bool                                loading = false;
  wanted.reserve(tiles.size());
  const auto* display = module->display_model();
  for (const auto& tile : tiles) {
    const auto  file_id = display->FileIdAt(tile.index);
    const auto* item    = file_id != 0 ? photos.itemByFile(file_id) : nullptr;
    if (item == nullptr) {
      loading = loading || tile.in_view;
      continue;
    }
    if (item->element_id != 0 && item->image_id != 0 && !tracked.contains(item->element_id)) {
      wanted.push_back(WantedPin{.element  = item->element_id,
                                 .image_id = item->image_id,
                                 .priority = tile.prefetch ? ThumbnailRequestPriority::kPrefetch
                                                           : ThumbnailRequestPriority::kVisible});
    }
    tracked.insert(item->element_id);
    const auto shown = shown_.find(item->element_id);
    if (tile.in_view && item->thumb_loading &&
        (item->thumb_url.isEmpty() || shown == shown_.end())) {
      loading = true;
    }
  }
  for (const auto& leaving : leaving_) {
    tracked.insert(leaving.element);
  }
  for (const auto& layer : held_layers_) {
    for (const auto& held : layer.tiles) {
      tracked.insert(held.element);
    }
  }

  if (!pins_suspended_) {
    // A scroll bar drag pins nothing until the view rests: the rows that it passes request no
    // thumbnail (#1552).
    SyncPins(wanted, !scroll_dragging_ || !drag_rest_timer_.isActive());
  }

  // Pixels: read the entry that the URL of each tracked photo names.
  for (const auto element : tracked) {
    const auto* item = photos.itemByFile(element);
    if (item == nullptr) {
      continue;
    }
    const auto parsed = ParseThumbUrl(item->thumb_url);
    if (!parsed.has_value() || parsed->element != element) {
      continue;
    }
    const auto shown = shown_.find(element);
    if (shown != shown_.end() && shown->second.tier == parsed->tier &&
        shown->second.revision == parsed->revision) {
      continue;
    }
    const auto request = pixel_requests_.find(element);
    if (request != pixel_requests_.end() && request->second.tier == parsed->tier &&
        request->second.revision == parsed->revision) {
      continue;
    }
    RequestPixels(element, parsed->tier, parsed->revision);
  }
  std::vector<sl_element_id_t> dropped;
  for (const auto& [element, pixels] : shown_) {
    if (!tracked.contains(element)) {
      dropped.push_back(element);
    }
  }
  for (const auto element : dropped) {
    DropPixels(element);
  }
  tracked_ = std::move(tracked);
  SetHasLoadingTiles(loading);
  update();
}

void LibraryTileLayer::SyncPins(const std::vector<WantedPin>& wanted, bool add_pins) {
  auto* module = Library();
  if (module == nullptr) {
    return;
  }
  auto&     thumbs     = module->thumbs();
  const int generation = module->ThumbnailPinGeneration();
  // A pin of an older generation went with a bulk release (#1553): never release it.
  std::erase_if(held_pins_,
                [generation](const auto& entry) { return entry.second.generation != generation; });
  std::unordered_map<sl_element_id_t, image_id_t> want;
  want.reserve(wanted.size());
  for (const auto& pin : wanted) {
    want.emplace(pin.element, pin.image_id);
  }
  // The releases go first: they cancel the requests of the photos that left before the new pins
  // start theirs.
  std::vector<std::pair<sl_element_id_t, HeldPin>> releases;
  for (const auto& [element, pin] : held_pins_) {
    const auto it = want.find(element);
    if (it == want.end() || it->second != pin.image_id) {
      releases.emplace_back(element, pin);
    }
  }
  for (const auto& [element, pin] : releases) {
    held_pins_.erase(element);
    thumbs.SetThumbnailVisible(element, pin.image_id, false, pin.max_edge);
  }
  if (!add_pins) {
    return;
  }
  const auto desired = static_cast<uint32_t>(std::max(1, pin_max_edge_));
  for (const auto& [element, image_id, priority] : wanted) {
    const auto it = held_pins_.find(element);
    if (it == held_pins_.end()) {
      held_pins_[element] = HeldPin{.image_id   = image_id,
                                    .max_edge   = desired,
                                    .generation = generation,
                                    .priority   = priority};
      thumbs.SetThumbnailVisible(element, image_id, true, desired, ThumbnailConsumer::kLibrary,
                                 priority);
      continue;
    }
    if (it->second.priority != priority) {
      // A photo of the prefetch rows that entered the view, or the reverse: its waiting request
      // takes its new place.
      it->second.priority = priority;
      thumbs.SetThumbnailPriority(element, it->second.max_edge, priority);
    }
    if (it->second.max_edge == desired) {
      continue;
    }
    if (desired < it->second.max_edge) {
      // A zoom to a smaller tier keeps the larger pin of a photo that shows a larger thumbnail:
      // a render of the smaller tier adds no pixels (#1547).
      const auto* item   = module->model().itemByFile(element);
      const auto  parsed = item != nullptr ? ParseThumbUrl(item->thumb_url) : std::nullopt;
      if (item != nullptr && item->thumb_error_text.isEmpty() && parsed.has_value() &&
          parsed->tier > desired) {
        continue;
      }
    }
    // The same photo at a new tier: pin the new tier before the old one is released.
    const auto old_edge   = it->second.max_edge;
    it->second.max_edge   = desired;
    it->second.generation = generation;
    thumbs.SetThumbnailVisible(element, image_id, true, desired, ThumbnailConsumer::kLibrary,
                               priority);
    thumbs.SetThumbnailVisible(element, image_id, false, old_edge);
  }
}

void LibraryTileLayer::ReleaseAllPins() {
  auto* module = Library();
  if (module == nullptr) {
    held_pins_.clear();
    return;
  }
  const int generation = module->ThumbnailPinGeneration();
  auto      pins       = std::move(held_pins_);
  held_pins_.clear();
  for (const auto& [element, pin] : pins) {
    if (pin.generation == generation) {
      module->SetThumbnailVisible(element, pin.image_id, false, pin.max_edge);
    }
  }
}

void LibraryTileLayer::RequestPixels(sl_element_id_t element, uint32_t tier, quint64 revision) {
  auto* module = Library();
  if (module == nullptr) {
    return;
  }
  auto store               = module->thumbs().image_store();
  pixel_requests_[element] = PixelRequest{.tier = tier, .revision = revision};
  pixel_pool_.start([this, store = std::move(store), element, tier, revision]() {
    QImage image = store ? store->GetForDisplay(element, tier) : QImage{};
    if (!image.isNull() && image.format() != QImage::Format_RGBA8888 &&
        image.format() != QImage::Format_RGBA8888_Premultiplied) {
      image.convertTo(QImage::Format_RGBA8888);
    }
    QMetaObject::invokeMethod(
        this,
        [this, element, tier, revision, image = std::move(image)]() mutable {
          OnPixelsReady(element, tier, revision, std::move(image));
        },
        Qt::QueuedConnection);
  });
}

void LibraryTileLayer::OnPixelsReady(sl_element_id_t element, uint32_t tier, quint64 revision,
                                     QImage image) {
  const auto request = pixel_requests_.find(element);
  if (request != pixel_requests_.end() && request->second.tier == tier &&
      request->second.revision == revision) {
    pixel_requests_.erase(request);
  }
  if (image.isNull() || !tracked_.contains(element)) {
    return;
  }
  auto* module = Library();
  if (module == nullptr) {
    return;
  }
  // A new tier replaces the shown tier only with its own pixels: pixels of a tier that the row no
  // longer names go, unless the photo shows nothing yet.
  const auto* item   = module->model().itemByFile(element);
  const auto  parsed = item != nullptr ? ParseThumbUrl(item->thumb_url) : std::nullopt;
  const bool  shows  = shown_.contains(element);
  if (!parsed.has_value() || parsed->element != element || (parsed->tier != tier && shows)) {
    return;
  }
  shown_[element]           = ShownPixels{.tier = tier, .revision = revision, .size = image.size()};
  pending_uploads_[element] = std::move(image);
  if (parsed->tier != tier || parsed->revision != revision) {
    ScheduleRefresh();
  }
  emit tilesChanged();
  update();
}

void LibraryTileLayer::DropPixels(sl_element_id_t element) {
  shown_.erase(element);
  pending_uploads_.erase(element);
  pending_drops_.push_back(element);
}

// ── Grouped rows ──

void LibraryTileLayer::setSectionRow(QQuickItem* row, int firstOccurrence, int count) {
  if (row == nullptr) {
    return;
  }
  if (count <= 0) {
    removeSectionRow(row);
    return;
  }
  for (auto& entry : section_rows_list_) {
    if (entry.item == row) {
      if (entry.first != firstOccurrence || entry.count != count) {
        entry.first = firstOccurrence;
        entry.count = count;
        ScheduleRefresh();
      }
      return;
    }
  }
  section_rows_list_.push_back(SectionRow{.item = row, .first = firstOccurrence, .count = count});
  ScheduleRefresh();
}

void LibraryTileLayer::removeSectionRow(QQuickItem* row) {
  const auto removed = std::erase_if(section_rows_list_, [row](const SectionRow& entry) {
    return entry.item == row || entry.item.isNull();
  });
  if (removed > 0) {
    ScheduleRefresh();
  }
}

// ── Queries ──

int LibraryTileLayer::indexAt(qreal x, qreal y) const {
  if (section_rows_) {
    for (const auto& row : section_rows_list_) {
      if (!row.item) {
        continue;
      }
      for (int k = 0; k < row.count; ++k) {
        if (const auto tile = TileOf(row.first + k);
            tile.has_value() && tile->rect.contains(QPointF(x, y))) {
          return tile->index;
        }
      }
    }
    return -1;
  }
  return layout_ ? layout_->indexAt(x + content_x_, y + content_y_) : -1;
}

int LibraryTileLayer::nearestIndex(qreal x, qreal y) const {
  if (!section_rows_) {
    return layout_ ? layout_->nearestIndex(x + content_x_, y + content_y_) : -1;
  }
  int   nearest  = -1;
  qreal distance = -1.0;
  for (const auto& tile : CollectTiles(false)) {
    const QRectF& r     = tile.rect;
    const qreal   dx    = x < r.left() ? r.left() - x : (x > r.right() ? x - r.right() : 0.0);
    const qreal   dy    = y < r.top() ? r.top() - y : (y > r.bottom() ? y - r.bottom() : 0.0);
    // The row first, then the column.
    const qreal   score = dy * 100000.0 + dx;
    if (distance < 0.0 || score < distance) {
      nearest  = tile.index;
      distance = score;
    }
  }
  return nearest;
}

QVariantList LibraryTileLayer::markedOffsets(int first, int count,
                                             const QVariantMap& markedElementIds) const {
  QVariantList out;
  auto*        module = Library();
  if (module == nullptr) {
    return out;
  }
  const auto* display = module->display_model();
  for (int k = 0; k < count; ++k) {
    const auto index   = display->index(first + k, 0);
    const auto element = display->data(index, AlbumThumbnailModel::ElementId).toUInt();
    if (display->data(index, AlbumThumbnailModel::IsEdited).toBool() ||
        display->data(index, LibraryDisplayModel::StackTotal).toLongLong() > 1 ||
        (element != 0 && markedElementIds.contains(QString::number(element)))) {
      out.push_back(k);
    }
  }
  return out;
}

QRectF LibraryTileLayer::tileRect(int index) const {
  const auto tile = TileOf(index);
  return tile.has_value() ? tile->rect : QRectF{};
}

QRectF LibraryTileLayer::photoRect(int index) const {
  const auto tile    = TileOf(index);
  const auto element = ElementAt(index);
  const auto shown   = shown_.find(element);
  if (!tile.has_value() || element == 0 || shown == shown_.end()) {
    return {};
  }
  QRectF painted;
  QRectF source;
  PaintedPhoto(PhotoFrame(tile->rect.size()), shown->second.size, &painted, &source);
  return painted.translated(tile->rect.topLeft());
}

int LibraryTileLayer::shownTier(int index) const {
  auto* module = Library();
  if (module == nullptr) {
    return 0;
  }
  const auto  element = ElementAt(index);
  const auto* item    = element != 0 ? module->model().itemByFile(element) : nullptr;
  const auto  shown   = shown_.find(element);
  if (item == nullptr || item->thumb_url.isEmpty() || shown == shown_.end()) {
    return 0;
  }
  return static_cast<int>(shown->second.tier);
}

QVariantList LibraryTileLayer::shownIndices() const {
  QVariantList out;
  for (const auto& tile : CollectTiles(false)) {
    if (tile.in_view) {
      out.push_back(tile.index);
    }
  }
  return out;
}

QVariantList LibraryTileLayer::waitingIndices() const {
  QVariantList out;
  auto*        module = Library();
  if (module == nullptr) {
    return out;
  }
  for (const auto& tile : CollectTiles(false)) {
    if (!tile.in_view || shownTier(tile.index) > 0) {
      continue;
    }
    const auto  element = ElementAt(tile.index);
    const auto* item    = element != 0 ? module->model().itemByFile(element) : nullptr;
    const bool  marked  = item != nullptr && !item->thumb_loading && item->thumb_url.isEmpty() &&
                         (item->thumb_missing_source || !item->thumb_error_text.isEmpty());
    if (!marked) {
      out.push_back(tile.index);
    }
  }
  return out;
}

int LibraryTileLayer::pinnedTier(uint elementId) const {
  const auto it = held_pins_.find(elementId);
  return it != held_pins_.end() ? static_cast<int>(it->second.max_edge) : 0;
}

int LibraryTileLayer::pinnedGeneration(uint elementId) const {
  const auto it = held_pins_.find(elementId);
  return it != held_pins_.end() ? it->second.generation : -1;
}

QVariantList LibraryTileLayer::pinnedElementIds() const {
  QVariantList out;
  for (const auto& [element, pin] : held_pins_) {
    out.push_back(static_cast<uint>(element));
  }
  return out;
}

QRectF LibraryTileLayer::drawnRect(int index) const {
  const auto tile = TileOf(index);
  if (!tile.has_value()) {
    return {};
  }
  return DrawnRectOf(*tile).first;
}

QVariantMap LibraryTileLayer::tileState(int index) const {
  QVariantMap state;
  auto*       module = Library();
  if (module == nullptr || !TileOf(index).has_value()) {
    return state;
  }
  const auto  element = ElementAt(index);
  const auto* item    = element != 0 ? module->model().itemByFile(element) : nullptr;
  const int   tier    = shownTier(index);
  const bool  ready   = item != nullptr && !item->thumb_url.isEmpty();
  const bool  photo   = tier > 0;
  const bool  loading = item == nullptr || (!photo && item->thumb_loading);
  state.insert(QStringLiteral("elementId"), static_cast<uint>(element));
  state.insert(QStringLiteral("itemLoaded"), item != nullptr);
  state.insert(QStringLiteral("photo"), photo);
  state.insert(QStringLiteral("tier"), tier);
  state.insert(QStringLiteral("loading"), loading);
  state.insert(QStringLiteral("missing"),
               item != nullptr && !photo && !loading && !ready && item->thumb_missing_source);
  state.insert(QStringLiteral("error"), item != nullptr && !photo && !loading && !ready &&
                                            !item->thumb_missing_source &&
                                            !item->thumb_error_text.isEmpty());
  state.insert(QStringLiteral("deleteMark"), item != nullptr && item->delete_mark);
  state.insert(QStringLiteral("selected"),
               item != nullptr && module->selection()->IsSelected(item->element_id));
  return state;
}

// ── Transitions ──

auto LibraryTileLayer::Progress() const -> qreal {
  return transitionRunning() ? std::clamp(transition_.currentValue().toReal(), 0.0, 1.0) : 1.0;
}

auto LibraryTileLayer::ProgressEase() const -> qreal {
  static const QEasingCurve kEase(QEasingCurve::OutCubic);
  return kEase.valueForProgress(Progress());
}

auto LibraryTileLayer::LiveZoom() const -> ZoomTransform {
  if (!zoom_.has_value()) {
    return {};
  }
  return ZoomTransform::About(zoom_->focus, std::pow(zoom_->scale, ProgressEase() - 1.0));
}

auto LibraryTileLayer::LiveZoomOpacity() const -> qreal {
  return zoom_.has_value() ? SmoothStep(0.0, kZoomFadeInEnd, Progress()) : 1.0;
}

auto LibraryTileLayer::HeldZoom() const -> ZoomTransform {
  if (!zoom_.has_value()) {
    return {};
  }
  return ZoomTransform::About(zoom_->focus, std::pow(zoom_->scale, ProgressEase()));
}

auto LibraryTileLayer::HeldZoomOpacity() const -> qreal {
  return zoom_.has_value() ? 1.0 - SmoothStep(kZoomFadeOutStart, kZoomFadeOutEnd, Progress())
                           : 1.0;
}

auto LibraryTileLayer::CaptionTransform() const -> ZoomTransform {
  return held_captions_ ? HeldZoom().After(caption_base_) : ZoomTransform{};
}

auto LibraryTileLayer::heldScale() const -> qreal { return CaptionTransform().scale; }
auto LibraryTileLayer::heldX() const -> qreal { return CaptionTransform().dx; }
auto LibraryTileLayer::heldY() const -> qreal { return CaptionTransform().dy; }

auto LibraryTileLayer::heldCaptionOpacity() const -> qreal {
  if (!held_captions_) {
    return 0.0;
  }
  if (!zoom_.has_value()) {
    return caption_opacity_;
  }
  const qreal elapsed = Progress() * transition_.duration();
  const qreal fade    = caption_fade_duration_ > 0 ? elapsed / caption_fade_duration_ : 1.0;
  return caption_opacity_ * std::max(0.0, 1.0 - fade);
}

auto LibraryTileLayer::DrawnRectOf(const Tile& tile) const -> std::pair<QRectF, qreal> {
  if (zoom_.has_value()) {
    return {LiveZoom().Map(tile.rect), LiveZoomOpacity()};
  }
  const auto move = moves_by_index_.find(tile.index);
  if (move == moves_by_index_.end()) {
    return {tile.rect, 1.0};
  }
  const qreal   ease = ProgressEase();
  const auto&   m    = move->second;
  const QRectF& r    = tile.rect;
  return {QRectF(r.x() + m.dx * (1.0 - ease), r.y() + m.dy * (1.0 - ease),
                 r.width() * Lerp(m.scale_x, 1.0, ease), r.height() * Lerp(m.scale_y, 1.0, ease)),
          Lerp(m.opacity, 1.0, ease)};
}

void LibraryTileLayer::captureZoom(qreal captionOpacity) {
  // Every layer drawn at this moment becomes a held layer at its drawn rectangles and opacity.
  std::vector<HeldLayer> layers;
  const QRectF           view(0, 0, width(), height());
  if (zoom_.has_value()) {
    const auto  held    = HeldZoom();
    const qreal opacity = HeldZoomOpacity();
    for (auto& layer : held_layers_) {
      layer.opacity *= opacity;
      if (layer.opacity < kZoomMinLayerOpacity) {
        continue;
      }
      for (auto& tile : layer.tiles) {
        tile.drawn = held.Map(tile.drawn);
      }
      layers.push_back(std::move(layer));
    }
  }
  HeldLayer live;
  live.opacity = LiveZoomOpacity();
  for (const auto& tile : CollectTiles(true)) {
    const auto element = ElementAt(tile.index);
    if (element == 0) {
      continue;
    }
    auto [drawn, opacity] = DrawnRectOf(tile);
    if (!drawn.intersects(view) || opacity <= 0.0) {
      continue;
    }
    live.tiles.push_back(HeldTile{.element = element,
                                  .drawn   = drawn,
                                  .size    = tile.rect.size(),
                                  .well    = WellRect(tile.rect.size()),
                                  .frame   = PhotoFrame(tile.rect.size())});
  }
  if (!live.tiles.empty() && live.opacity >= kZoomMinLayerOpacity) {
    layers.push_back(std::move(live));
  }
  if (layers.size() > kZoomMaxHeldLayers) {
    layers.erase(layers.begin(),
                 layers.begin() + static_cast<std::ptrdiff_t>(layers.size() - kZoomMaxHeldLayers));
  }

  // The captions stay with the layer that held them first.
  const auto live_zoom = LiveZoom();
  if (held_captions_) {
    const qreal opacity = heldCaptionOpacity();
    caption_base_       = CaptionTransform();
    caption_opacity_    = opacity;
  } else {
    held_captions_   = true;
    caption_base_    = live_zoom;
    caption_opacity_ = std::clamp(captionOpacity, 0.0, 1.0) * LiveZoomOpacity();
  }
  captured_live_scale_ = live_zoom.scale;

  // The running transition ends here without clearing the held state.
  zoom_.reset();
  moves_by_index_.clear();
  leaving_.clear();
  transition_.stop();
  held_layers_ = std::move(layers);
  emit heldLayerChanged();
  update();
}

bool LibraryTileLayer::startZoom(qreal focusX, qreal focusY, qreal scale) {
  const qreal step = captured_live_scale_ > 0.0 ? scale / captured_live_scale_ : scale;
  if (transition_duration_ <= 0 || held_layers_.empty() || !std::isfinite(step) || step <= 0.0) {
    ClearZoom();
    emit transitionChanged();
    ScheduleRefresh();
    return false;
  }
  zoom_ = ZoomStep{.focus = QPointF(focusX, focusY), .scale = step};
  transition_.stop();
  transition_.setDuration(transition_duration_);
  transition_.start();
  emit transitionChanged();
  emit heldLayerChanged();
  ScheduleRefresh();
  return true;
}

void LibraryTileLayer::ClearZoom() {
  const bool had = zoom_.has_value() || !held_layers_.empty() || held_captions_;
  zoom_.reset();
  held_layers_.clear();
  held_captions_       = false;
  caption_base_        = {};
  caption_opacity_     = 0.0;
  captured_live_scale_ = 1.0;
  if (had) {
    emit heldLayerChanged();
    update();
  }
}

void LibraryTileLayer::captureTiles() {
  // The drawn rectangles of this moment, with a running transition.
  std::unordered_map<QString, RecordedTile> recorded;
  const QRectF                              view(0, 0, width(), height());
  for (const auto& tile : CollectTiles(true)) {
    const QString key = OccurrenceKeyAt(tile.index);
    if (key.isEmpty()) {
      continue;
    }
    const QRectF drawn = DrawnRectOf(tile).first;
    recorded.emplace(key, RecordedTile{.index     = tile.index,
                                       .element   = ElementAt(tile.index),
                                       .rect      = drawn,
                                       .on_screen = drawn.intersects(view)});
  }
  finishTransition();
  recorded_ = std::move(recorded);
  recorded_grid_.reset();
  if (!section_rows_ && layout_ && layout_->classic()) {
    recorded_grid_ = layout_->classicLayout();
  }
  recorded_content_x_ = content_x_;
  recorded_content_y_ = content_y_;
}

QVariant LibraryTileLayer::capturedRect(const QString& key) const {
  const auto it = recorded_.find(key);
  return it != recorded_.end() ? QVariant(it->second.rect) : QVariant{};
}

QVariantList LibraryTileLayer::recordedTiles() const {
  std::vector<std::pair<QString, const RecordedTile*>> tiles;
  tiles.reserve(recorded_.size());
  for (const auto& [key, tile] : recorded_) {
    tiles.emplace_back(key, &tile);
  }
  std::sort(tiles.begin(), tiles.end(),
            [](const auto& a, const auto& b) { return a.second->index < b.second->index; });
  QVariantList out;
  for (const auto& [key, tile] : tiles) {
    out.push_back(QVariantMap{{QStringLiteral("key"), key},
                              {QStringLiteral("elementId"), static_cast<uint>(tile->element)},
                              {QStringLiteral("index"), tile->index},
                              {QStringLiteral("x"), tile->rect.x()},
                              {QStringLiteral("y"), tile->rect.y()},
                              {QStringLiteral("width"), tile->rect.width()},
                              {QStringLiteral("height"), tile->rect.height()}});
  }
  return out;
}

bool LibraryTileLayer::startTransition(bool zoom) {
  moves_by_index_.clear();
  leaving_.clear();
  const QRectF                view(0, 0, width(), height());
  std::unordered_set<QString> seen;
  int                         appearing = 0;
  for (const auto& tile : CollectTiles(true)) {
    const QString key = OccurrenceKeyAt(tile.index);
    if (!key.isEmpty()) {
      seen.insert(key);
    }
    const QRectF&         to       = tile.rect;
    const auto            recorded = key.isEmpty() ? recorded_.end() : recorded_.find(key);
    std::optional<QRectF> from;
    bool                  from_on_screen = false;
    if (recorded != recorded_.end()) {
      from           = recorded->second.rect;
      from_on_screen = recorded->second.on_screen;
    } else if (zoom && recorded_grid_.has_value()) {
      if (const auto old = recorded_grid_->TileRect(tile.index); old.has_value()) {
        from = QRectF(old->x - recorded_content_x_, old->y - recorded_content_y_, old->width,
                      old->height);
        from_on_screen = from->intersects(view);
      }
    }
    const bool to_on_screen = to.intersects(view);
    if (!to_on_screen && !from_on_screen) {
      continue;
    }
    if (from.has_value()) {
      const qreal dx = from->x() - to.x();
      const qreal dy = from->y() - to.y();
      if (zoom) {
        moves_by_index_[tile.index] =
            TileMove{.dx      = dx,
                     .dy      = dy,
                     .scale_x = from->width() / std::max(1.0, to.width()),
                     .scale_y = from->height() / std::max(1.0, to.height()),
                     .opacity = 1.0};
      } else if (std::abs(dx) > 0.5 || std::abs(dy) > 0.5) {
        moves_by_index_[tile.index] = TileMove{.dx = dx, .dy = dy};
      }
    } else if (to_on_screen) {
      moves_by_index_[tile.index] = TileMove{.opacity = 0.0};
      ++appearing;
    }
  }
  // Recorded tiles without a new rectangle near the view: a zoom moves them to their new
  // rectangle, a change leaves them in place; both fade out.
  auto* module = Library();
  for (const auto& [key, recorded] : recorded_) {
    if (!recorded.on_screen || seen.contains(key)) {
      continue;
    }
    QRectF to = recorded.rect;
    if (zoom && module != nullptr) {
      const int index = module->display_model()->rowByKey(key);
      if (const auto tile = index >= 0 ? TileOf(index) : std::nullopt; tile.has_value()) {
        to = tile->rect;
      }
    }
    leaving_.push_back(LeavingTile{.element = recorded.element, .from = recorded.rect, .to = to});
  }
  const bool too_many =
      !zoom && appearing + static_cast<int>(leaving_.size()) > change_transition_limit_;
  if (too_many || transition_duration_ <= 0 || (moves_by_index_.empty() && leaving_.empty())) {
    moves_by_index_.clear();
    leaving_.clear();
    update();
    return false;
  }
  transition_.stop();
  transition_.setDuration(transition_duration_);
  transition_.start();
  emit transitionChanged();
  ScheduleRefresh();
  return true;
}

void LibraryTileLayer::finishTransition() {
  if (transition_.state() == QAbstractAnimation::Running) {
    transition_.stop();
  }
  EndTransition();
}

void LibraryTileLayer::EndTransition() {
  const bool had = !moves_by_index_.empty() || !leaving_.empty() || zoom_.has_value() ||
                   !held_layers_.empty() || held_captions_;
  moves_by_index_.clear();
  leaving_.clear();
  ClearZoom();
  if (had) {
    emit transitionChanged();
    emit transitionProgressChanged();
    ScheduleRefresh();
  }
}

// ── Scene graph ──

auto LibraryTileLayer::updatePaintNode(QSGNode* old_node, UpdatePaintNodeData*) -> QSGNode* {
  auto*      quick_window = window();
  const auto api          = quick_window != nullptr && quick_window->rendererInterface() != nullptr
                                ? quick_window->rendererInterface()->graphicsApi()
                                : QSGRendererInterface::Unknown;
  auto*      module       = Library();
  if (!QSGRendererInterface::isApiRhiBased(api) || module == nullptr) {
    // The software renderer draws no custom material; the pixels are not uploaded.
    pending_uploads_.clear();
    pending_drops_.clear();
    delete old_node;
    return nullptr;
  }

  auto* root = static_cast<TileRootNode*>(old_node);
  if (root == nullptr) {
    root = new TileRootNode;
    // A new node has no textures: the pixels that were uploaded before are read again.
    std::erase_if(shown_,
                  [this](const auto& entry) { return !pending_uploads_.contains(entry.first); });
    pending_drops_.clear();
    QMetaObject::invokeMethod(this, &LibraryTileLayer::ScheduleRefresh, Qt::QueuedConnection);
  }
  for (const auto element : pending_drops_) {
    root->DropPhoto(element);
  }
  pending_drops_.clear();
  for (auto& [element, image] : pending_uploads_) {
    root->PutPhoto(element, std::move(image));
  }
  pending_uploads_.clear();
  root->ReleaseEmptyPages();

  // Icons at the pixel sizes of the screen.
  const qreal dpr        = quick_window->effectiveDevicePixelRatio();
  const int   trash_px   = static_cast<int>(std::ceil(TrashSize(style_.compact_marks) * dpr));
  const int   missing_px = static_cast<int>(std::ceil(style_.missing_icon_size * dpr));
  if (!root->icons || root->icon_key != QSize(trash_px, missing_px)) {
    root->icon_image =
        RenderIcons(trash_px, std::max(1, missing_px), &root->trash_uv, &root->missing_uv);
    root->icons = std::make_unique<TileTexture>(root->icon_image.size());
    root->icons->Upload(QPoint(0, 0),
                        root->icon_image.convertToFormat(QImage::Format_RGBA8888_Premultiplied));
    root->icon_key = QSize(trash_px, missing_px);
  }

  TileUniforms uniforms;
  uniforms.card_radius       = static_cast<float>(style_.card_radius);
  uniforms.well_radius       = static_cast<float>(style_.well_radius);
  uniforms.well_border_width = static_cast<float>(style_.well_border_width);
  uniforms.photo_radius      = static_cast<float>(style_.photo_radius);
  uniforms.photo_inset       = static_cast<float>(style_.photo_inset);
  uniforms.outline_width     = kOutlineWidth;
  uniforms.badge_size        = BadgeSize(style_.compact_marks);
  uniforms.trash_size        = TrashSize(style_.compact_marks);
  uniforms.missing_size      = static_cast<float>(style_.missing_icon_size);
  uniforms.mark_size         = kLoadingMarkSize;
  uniforms.dot_size          = kErrorDotSize;
  uniforms.dot_margin        = kErrorDotMargin;
  uniforms.wave_phase        = static_cast<float>(style_.loading_phase);
  uniforms.wave_animated     = style_.loading_animated ? 1.0F : 0.0F;
  uniforms.delete_saturation = kDeleteSaturation;
  PutColor(uniforms.card_color, style_.card_color);
  PutColor(uniforms.card_hover_color, style_.card_hover_color);
  PutColor(uniforms.well_color, style_.well_color);
  PutColor(uniforms.well_border_color, style_.well_border_color);
  PutColor(uniforms.outline_color, style_.outline_color);
  PutColor(uniforms.focus_color, style_.focus_color);
  std::copy(kScrimColor.begin(), kScrimColor.end(), uniforms.scrim_color);
  PutColor(uniforms.badge_color, style_.badge_color);
  PutColor(uniforms.badge_border_color, style_.badge_border_color);
  PutColor(uniforms.icon_color, style_.icon_color);
  PutColor(uniforms.muted_icon_color, style_.muted_icon_color);
  PutColor(uniforms.danger_color, style_.danger_color);
  PutColor(uniforms.danger_tint_color, style_.danger_tint_color);
  PutColor(uniforms.mark_tile_color, style_.mark_tile_color);
  PutColor(uniforms.mark_wave_color, style_.mark_wave_color);
  const auto put_uv = [](float* out, const QRectF& uv) {
    out[0] = static_cast<float>(uv.left());
    out[1] = static_cast<float>(uv.top());
    out[2] = static_cast<float>(uv.right());
    out[3] = static_cast<float>(uv.bottom());
  };
  put_uv(uniforms.trash_uv, root->trash_uv);
  put_uv(uniforms.missing_uv, root->missing_uv);

  // The tiles of this frame.
  const auto&            photos    = module->model();
  const auto*            display   = module->display_model();
  const auto*            selection = module->selection();
  const qreal            ease      = ProgressEase();
  std::vector<DrawnTile> drawn;
  // A tile of the layout takes the well and the photo frame of the current look; a held tile
  // keeps those of the look it was drawn with.
  const auto describe = [&](sl_element_id_t file_id, int index, const QRectF& rect,
                            const QSizeF& size, qreal opacity, const QRectF& well,
                            const QRectF& frame, int layer) {
    DrawnTile tile;
    tile.drawn   = rect;
    tile.size    = size;
    tile.opacity = static_cast<float>(opacity);
    tile.layer   = layer;
    tile.well    = well;
    tile.photo   = frame;
    tile.uv            = QRectF(0, 0, 1, 1);
    float       bits   = style_.card_mode ? kTileCard : 0.0F;
    const auto* item   = file_id != 0 ? photos.itemByFile(file_id) : nullptr;
    if (index >= 0 && index == hovered_index_) {
      bits += kTileHovered;
    }
    if (item == nullptr) {
      tile.bits = bits + kTileLoading;
      return tile;
    }
    if (selection->IsSelected(item->element_id)) {
      bits += kTileSelected;
    } else if (index >= 0 && index == focused_index_) {
      bits += kTileFocused;
    }
    if (item->delete_mark) {
      bits += kTileDelete;
    }
    const bool ready = !item->thumb_url.isEmpty();
    const auto texture = ready ? root->photos.find(item->element_id) : root->photos.end();
    if (texture != root->photos.end() && texture->second.texture != nullptr) {
      QRectF painted;
      QRectF source;
      PaintedPhoto(frame, texture->second.size, &painted, &source);
      const QRectF uv = texture->second.UvRect();
      tile.photo      = painted;
      tile.uv = QRectF(uv.x() + source.x() * uv.width(), uv.y() + source.y() * uv.height(),
                                   source.width() * uv.width(), source.height() * uv.height());
      tile.texture = texture->second.texture;
      bits += kTilePhoto;
    } else if (item->thumb_loading) {
      bits += kTileLoading;
    } else if (!ready && item->thumb_missing_source) {
      bits += kTileMissing;
    } else if (!ready && !item->thumb_error_text.isEmpty()) {
      bits += kTileError;
    }
    tile.bits = bits;
    return tile;
  };
  // A zoom draws the held layers first, the oldest at the bottom.
  const QRectF view(0, 0, width(), height());
  int          layer = 0;
  if (zoom_.has_value()) {
    const auto  held       = HeldZoom();
    const qreal held_alpha = HeldZoomOpacity();
    for (const auto& held_layer : held_layers_) {
      const qreal opacity = held_layer.opacity * held_alpha;
      if (opacity > 0.0) {
        for (const auto& tile : held_layer.tiles) {
          const QRectF rect = held.Map(tile.drawn);
          if (rect.intersects(view)) {
            drawn.push_back(describe(tile.element, -1, rect, tile.size, opacity, tile.well,
                                     tile.frame, layer));
          }
        }
      }
      ++layer;
    }
  }
  for (const auto& tile : CollectTiles(false)) {
    const auto [rect, opacity] = DrawnRectOf(tile);
    if (zoom_.has_value() && !rect.intersects(view)) {
      continue;
    }
    drawn.push_back(describe(display->FileIdAt(tile.index), tile.index, rect, tile.rect.size(),
                             opacity, WellRect(tile.rect.size()), PhotoFrame(tile.rect.size()),
                             layer));
  }
  ++layer;
  // Tiles that left the view in a move draw their recorded state over the others.
  for (const auto& leaving : leaving_) {
    const QRectF rect = LerpRect(leaving.from, leaving.to, ease);
    drawn.push_back(describe(leaving.element, -1, rect, rect.size(), 1.0 - ease,
                             WellRect(rect.size()), PhotoFrame(rect.size()), layer));
  }

  // One geometry node for each layer and texture, in draw order; a tile without a photo binds
  // the icon texture.
  std::map<std::pair<int, TileTexture*>, std::vector<const DrawnTile*>> groups;
  for (const auto& tile : drawn) {
    if (tile.drawn.isEmpty() || tile.opacity <= 0.0F) {
      continue;
    }
    groups[{tile.layer, tile.texture != nullptr ? tile.texture : root->icons.get()}].push_back(
        &tile);
  }
  while (root->groups.size() > groups.size()) {
    QSGGeometryNode* node = root->groups.back();
    root->groups.pop_back();
    root->removeChildNode(node);
    delete node;
  }
  while (root->groups.size() < groups.size()) {
    auto* node     = new QSGGeometryNode;
    auto* geometry = new QSGGeometry(TileAttributes(), 0, 0, QSGGeometry::UnsignedIntType);
    geometry->setDrawingMode(QSGGeometry::DrawTriangles);
    node->setGeometry(geometry);
    node->setFlag(QSGNode::OwnsGeometry);
    node->setMaterial(new TileMaterial);
    node->setFlag(QSGNode::OwnsMaterial);
    root->appendChildNode(node);
    root->groups.push_back(node);
  }
  size_t group_index = 0;
  for (const auto& [group, tiles] : groups) {
    TileTexture*     texture  = group.second;
    QSGGeometryNode* node     = root->groups[group_index++];
    QSGGeometry*     geometry = node->geometry();
    geometry->allocate(static_cast<int>(tiles.size() * 4), static_cast<int>(tiles.size() * 6));
    auto* vertices = static_cast<TileVertex*>(geometry->vertexData());
    auto* indices  = geometry->indexDataAsUInt();
    for (size_t i = 0; i < tiles.size(); ++i) {
      const DrawnTile&             tile = *tiles[i];
      const auto                   w    = static_cast<float>(tile.size.width());
      const auto                   h    = static_cast<float>(tile.size.height());
      const std::array<QPointF, 4> corners{tile.drawn.topLeft(), tile.drawn.topRight(),
                                           tile.drawn.bottomLeft(), tile.drawn.bottomRight()};
      const std::array<QPointF, 4> local{QPointF(0, 0), QPointF(w, 0), QPointF(0, h),
                                         QPointF(w, h)};
      for (size_t c = 0; c < 4; ++c) {
        TileVertex& v = vertices[i * 4 + c];
        v.x           = static_cast<float>(corners[c].x());
        v.y           = static_cast<float>(corners[c].y());
        v.local_x     = static_cast<float>(local[c].x());
        v.local_y     = static_cast<float>(local[c].y());
        v.width       = w;
        v.height      = h;
        v.well_x      = static_cast<float>(tile.well.x());
        v.well_y      = static_cast<float>(tile.well.y());
        v.well_w      = static_cast<float>(tile.well.width());
        v.well_h      = static_cast<float>(tile.well.height());
        v.photo_x     = static_cast<float>(tile.photo.x());
        v.photo_y     = static_cast<float>(tile.photo.y());
        v.photo_w     = static_cast<float>(tile.photo.width());
        v.photo_h     = static_cast<float>(tile.photo.height());
        v.u0          = static_cast<float>(tile.uv.left());
        v.v0          = static_cast<float>(tile.uv.top());
        v.u1          = static_cast<float>(tile.uv.right());
        v.v1          = static_cast<float>(tile.uv.bottom());
        v.bits        = tile.bits;
        v.opacity     = tile.opacity;
        v.unused0     = 0.0F;
        v.unused1     = 0.0F;
      }
      const auto                    base = static_cast<uint32_t>(i * 4);
      const std::array<uint32_t, 6> quad{base, base + 1, base + 2, base + 2, base + 1, base + 3};
      std::copy(quad.begin(), quad.end(), indices + i * 6);
    }
    auto* material     = static_cast<TileMaterial*>(node->material());
    material->photo    = texture;
    material->icons    = root->icons.get();
    material->uniforms = uniforms;
    node->markDirty(QSGNode::DirtyGeometry | QSGNode::DirtyMaterial);
  }
  return root;
}

void RegisterLibraryTileLayerQmlType() {
  qmlRegisterType<LibraryTileLayer>("Alcedo.Main", 1, 0, "LibraryTileLayer");
}

}  // namespace alcedo::ui
