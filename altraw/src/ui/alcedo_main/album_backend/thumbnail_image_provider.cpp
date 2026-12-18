//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/thumbnail_image_provider.hpp"

#include <QImage>
#include <QSize>
#include <QString>
#include <QStringList>

namespace altraw::ui {

namespace {

auto ProviderUrlPrefix() -> QString {
  return QStringLiteral("image://%1/").arg(QLatin1String(kThumbnailImageProviderId));
}

}  // namespace

auto ThumbnailImageStore::MakeUrl(sl_element_id_t element_id, uint32_t max_edge,
                                  quint64 revision) -> QString {
  return QStringLiteral("image://%1/%2/%3/%4")
      .arg(QLatin1String(kThumbnailImageProviderId))
      .arg(element_id)
      .arg(max_edge)
      .arg(revision);
}

auto ThumbnailImageStore::ParseProviderId(const QString& id, sl_element_id_t* element_id,
                                          uint32_t* max_edge, quint64* revision) -> bool {
  const QStringList parts = id.split(QLatin1Char('/'), Qt::SkipEmptyParts);
  if (parts.size() != 3) {
    return false;
  }

  bool ok_element = false;
  bool ok_edge    = false;
  bool ok_rev     = false;
  const auto parsed_element = parts[0].toUInt(&ok_element);
  const auto parsed_edge    = parts[1].toUInt(&ok_edge);
  const auto parsed_rev     = parts[2].toULongLong(&ok_rev);
  if (!ok_element || !ok_edge || !ok_rev || parsed_element == 0 || parsed_edge == 0) {
    return false;
  }

  if (element_id != nullptr) {
    *element_id = static_cast<sl_element_id_t>(parsed_element);
  }
  if (max_edge != nullptr) {
    *max_edge = parsed_edge;
  }
  if (revision != nullptr) {
    *revision = parsed_rev;
  }
  return true;
}

auto ThumbnailImageStore::Put(sl_element_id_t element_id, uint32_t max_edge, QImage image,
                              const ViewerDisplayConfig& encoding) -> QString {
  if (element_id == 0 || max_edge == 0 || image.isNull()) {
    return {};
  }
  // The display conversion reads RGBA8888. The producers give RGBA8888 (MatRgba32fToQImageCopy,
  // then a smooth scale that keeps the format); for another format of an opaque thumbnail this
  // conversion keeps every code value.
  if (image.format() != QImage::Format_RGBA8888) {
    image.convertTo(QImage::Format_RGBA8888);
  }

  const quint64 revision = next_revision_.fetch_add(1, std::memory_order_relaxed);
  {
    std::lock_guard lock(mutex_);
    auto&           entry   = images_[Key{element_id, max_edge}];
    const auto      removed = ImageBytes(entry.image);
    entry = Entry{.image = std::move(image), .encoding = encoding, .revision = revision};
    AddBytesLocked(static_cast<std::ptrdiff_t>(ImageBytes(entry.image)) -
                   static_cast<std::ptrdiff_t>(removed));
  }
  return MakeUrl(element_id, max_edge, revision);
}

void ThumbnailImageStore::Remove(sl_element_id_t element_id, uint32_t max_edge) {
  std::lock_guard lock(mutex_);
  const auto      it = images_.find(Key{element_id, max_edge});
  if (it == images_.end()) {
    return;
  }
  AddBytesLocked(-static_cast<std::ptrdiff_t>(ImageBytes(it->second.image)));
  images_.erase(it);
}

void ThumbnailImageStore::RemoveElement(sl_element_id_t element_id) {
  std::lock_guard lock(mutex_);
  std::ptrdiff_t  removed = 0;
  for (auto it = images_.begin(); it != images_.end();) {
    if (it->first.element_id == element_id) {
      removed += static_cast<std::ptrdiff_t>(ImageBytes(it->second.image));
      it = images_.erase(it);
    } else {
      ++it;
    }
  }
  AddBytesLocked(-removed);
}

void ThumbnailImageStore::Clear() {
  std::lock_guard lock(mutex_);
  images_.clear();
  AddBytesLocked(-static_cast<std::ptrdiff_t>(bytes_));
}

void ThumbnailImageStore::SetMemoryBudget(std::shared_ptr<ThumbnailMemoryBudget> budget) {
  std::lock_guard lock(mutex_);
  if (budget_ == budget) {
    return;
  }
  if (budget_) {
    budget_->AddHeldBytes(-static_cast<std::ptrdiff_t>(bytes_));
  }
  budget_ = std::move(budget);
  if (budget_) {
    budget_->AddHeldBytes(static_cast<std::ptrdiff_t>(bytes_));
  }
}

auto ThumbnailImageStore::MemoryBudget() const -> std::shared_ptr<ThumbnailMemoryBudget> {
  std::lock_guard lock(mutex_);
  return budget_;
}

auto ThumbnailImageStore::Bytes() const -> std::size_t {
  std::lock_guard lock(mutex_);
  return bytes_;
}

auto ThumbnailImageStore::ImageBytes(const QImage& image) -> std::size_t {
  return image.isNull() ? 0 : static_cast<std::size_t>(image.sizeInBytes());
}

void ThumbnailImageStore::AddBytesLocked(std::ptrdiff_t delta) {
  if (delta == 0) {
    return;
  }
  bytes_ = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(bytes_) + delta);
  // Under the lock, so a new budget never gets a delta that its start count holds already. The
  // trim of the budget owner takes only its own lock and never calls the store.
  if (budget_) {
    budget_->AddHeldBytes(delta);
  }
}

auto ThumbnailImageStore::FindEntry(sl_element_id_t element_id, uint32_t max_edge) const
    -> std::optional<Entry> {
  std::lock_guard lock(mutex_);
  const auto      it = images_.find(Key{element_id, max_edge});
  if (it == images_.end()) {
    return std::nullopt;
  }
  return it->second;
}

auto ThumbnailImageStore::Get(sl_element_id_t element_id, uint32_t max_edge) const -> QImage {
  const auto entry = FindEntry(element_id, max_edge);
  return entry.has_value() ? entry->image : QImage{};
}

auto ThumbnailImageStore::Encoding(sl_element_id_t element_id, uint32_t max_edge) const
    -> std::optional<ViewerDisplayConfig> {
  const auto entry = FindEntry(element_id, max_edge);
  if (!entry.has_value()) {
    return std::nullopt;
  }
  return entry->encoding;
}

auto ThumbnailImageStore::GetForDisplay(sl_element_id_t element_id, uint32_t max_edge) const
    -> QImage {
  const auto entry = FindEntry(element_id, max_edge);
  if (!entry.has_value()) {
    return {};
  }
  // The conversion runs outside the lock: the producers can put and remove meanwhile.
  return converter_.Convert(entry->image, entry->encoding);
}

void ThumbnailImageStore::SetDestination(std::shared_ptr<const DisplayDestination> destination) {
  converter_.SetDestination(std::move(destination));
  std::lock_guard lock(mutex_);
  for (auto& [key, entry] : images_) {
    (void)key;
    entry.revision = next_revision_.fetch_add(1, std::memory_order_relaxed);
  }
}

auto ThumbnailImageStore::Destination() const -> std::shared_ptr<const DisplayDestination> {
  return converter_.Destination();
}

auto ThumbnailImageStore::CurrentUrl(sl_element_id_t element_id, uint32_t max_edge) const
    -> QString {
  std::lock_guard lock(mutex_);
  const auto      it = images_.find(Key{element_id, max_edge});
  if (it == images_.end()) {
    return {};
  }
  return MakeUrl(element_id, max_edge, it->second.revision);
}

auto ThumbnailImageStore::GetByProviderId(const QString& id) const -> QImage {
  sl_element_id_t element_id = 0;
  uint32_t        max_edge   = 0;
  quint64         revision   = 0;
  if (!ParseProviderId(id, &element_id, &max_edge, &revision)) {
    return {};
  }
  // Revision is for QML cache-busting only. Shared consumers (grid / filmstrip /
  // search) may hold older URLs for the same key; serve the current pixels.
  (void)revision;
  return Get(element_id, max_edge);
}

auto ThumbnailImageStore::GetForDisplayByProviderId(const QString& id) const -> QImage {
  sl_element_id_t element_id = 0;
  uint32_t        max_edge   = 0;
  if (!ParseProviderId(id, &element_id, &max_edge, nullptr)) {
    return {};
  }
  return GetForDisplay(element_id, max_edge);
}

auto ThumbnailImageStore::ParseUrl(const QString& url, sl_element_id_t* element_id,
                                   uint32_t* max_edge, quint64* revision) -> bool {
  const QString prefix = ProviderUrlPrefix();
  return url.startsWith(prefix) &&
         ParseProviderId(url.mid(prefix.size()), element_id, max_edge, revision);
}

auto ThumbnailImageStore::ResolveUrl(const QString& url) const -> QImage {
  const QString prefix = ProviderUrlPrefix();
  if (!url.startsWith(prefix)) {
    return {};
  }
  return GetByProviderId(url.mid(prefix.size()));
}

ThumbnailImageProvider::ThumbnailImageProvider(std::shared_ptr<ThumbnailImageStore> store)
    : QQuickImageProvider(QQuickImageProvider::Image), store_(std::move(store)) {}

QImage ThumbnailImageProvider::requestImage(const QString& id, QSize* size,
                                            const QSize& requestedSize) {
  if (!store_) {
    return {};
  }

  QImage image = store_->GetForDisplayByProviderId(id);
  if (image.isNull()) {
    return {};
  }

  if (size != nullptr) {
    *size = image.size();
  }

  if (requestedSize.isValid() && requestedSize.width() > 0 && requestedSize.height() > 0 &&
      (image.width() > requestedSize.width() || image.height() > requestedSize.height())) {
    return image.scaled(requestedSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
  }
  return image;
}

}  // namespace altraw::ui
