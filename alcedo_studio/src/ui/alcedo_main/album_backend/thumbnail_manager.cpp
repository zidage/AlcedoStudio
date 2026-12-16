//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/thumbnail_manager.hpp"

#include "ui/alcedo_main/album_backend/library_module.hpp"
#include "ui/alcedo_main/album_backend/project_module.hpp"
#include "ui/alcedo_main/album_backend/path_utils.hpp"
#include "ui/alcedo_main/album_backend/thumbnail_image_provider.hpp"

#include <QCoreApplication>
#include <QImage>
#include <QMetaObject>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <exception>
#include <filesystem>
#include <system_error>
#include <thread>
#include <vector>

#include "app/thumbnail_service.hpp"
#include "image/image.hpp"
#include "image/image_buffer.hpp"

namespace alcedo::ui {

namespace {

// Convert a raw max-edge pixel value to the nearest fixed resolution tier.
ThumbnailResolution NearestResolutionTier(uint32_t max_edge) {
  if (max_edge <= 256)  return ThumbnailResolution::k256;
  if (max_edge <= 512)  return ThumbnailResolution::k512;
  if (max_edge <= 1024) return ThumbnailResolution::k1024;
  return ThumbnailResolution::k2048;
}

auto MakeThumbnailKey(sl_element_id_t element_id, uint32_t max_edge) -> ThumbnailCacheKey {
  return ThumbnailCacheKey{element_id, NearestResolutionTier(max_edge)};
}

auto CurrentExceptionText(const char* fallback) -> QString {
  try {
    throw;
  } catch (const std::exception& e) {
    return QString::fromUtf8(e.what());
  } catch (...) {
    return QString::fromUtf8(fallback);
  }
}

auto IsRetryableEmptyThumbnailResult(const ThumbnailRequestResult& result) -> bool {
  return result.status == ThumbnailRequestStatus::kError &&
         result.message.find("produced no thumbnail buffer") != std::string::npos;
}

/// The tile text of a missing source file: the title of its record (#1304). The tile shows the
/// missing source icon; the text is its accessible name and tooltip.
auto MissingSourceTitle() -> QString {
  return ErrorRecordVariant(MakeErrorRecord(ErrorCategory::SourceFileMissing, {}))
      .value(QStringLiteral("title"))
      .toString();
}

}  // namespace

auto ThumbnailManager::PathExists(const std::filesystem::path& path) -> bool {
  if (path.empty()) {
    return false;
  }

  std::error_code exists_error;
  return std::filesystem::exists(path, exists_error) && !exists_error;
}

auto ThumbnailManager::ResolveThumbnailSourcePath(sl_element_id_t elementId,
                                                  image_id_t imageId) const
    -> std::filesystem::path {
  auto proj = library_.project()->handler().project();
  if (proj) {
    try {
      auto image_path = proj->GetImagePoolService()->Read<std::filesystem::path>(
          imageId, [](const std::shared_ptr<Image>& image) -> std::filesystem::path {
            if (!image) {
              return {};
            }
            return image->image_path_;
          });
      if (!image_path.empty()) {
        return image_path;
      }
    } catch (...) {
      return {};
    }
  }

  if (const auto* item = library_.FindAlbumItem(elementId);
      item != nullptr && item->file_path_.is_absolute() && !item->file_path_.empty()) {
    return item->file_path_;
  }

  return {};
}

ThumbnailManager::ThumbnailManager(LibraryModule& library) : library_(library) {}

void ThumbnailManager::SetOccurrenceThumbnailVisible(const std::string& group_key,
                                                     sl_element_id_t elementId, image_id_t imageId,
                                                     bool visible, uint32_t maxEdge) {
  if (elementId == 0 || imageId == 0) {
    return;
  }
  const auto occurrence = std::make_tuple(group_key, elementId, maxEdge);
  if (visible) {
    if (visible_occurrences_.insert(occurrence).second) {
      SetThumbnailVisible(elementId, imageId, true, maxEdge);
    }
    return;
  }
  if (visible_occurrences_.erase(occurrence) > 0) {
    SetThumbnailVisible(elementId, imageId, false, maxEdge);
  }
}

auto ThumbnailManager::VisibleOccurrenceCount(sl_element_id_t elementId) const -> size_t {
  size_t count = 0;
  for (const auto& occurrence : visible_occurrences_) {
    if (std::get<1>(occurrence) == elementId) {
      ++count;
    }
  }
  return count;
}

void ThumbnailManager::SetThumbnailVisible(sl_element_id_t elementId, image_id_t imageId,
                                           bool visible, uint32_t maxEdge,
                                           ThumbnailConsumer        consumer,
                                           ThumbnailRequestPriority priority) {
  if (elementId == 0 || imageId == 0) {
    return;
  }

  auto thumb_svc = library_.project()->handler().thumbnail_service();
  const auto key = MakeThumbnailKey(elementId, maxEdge);
  const auto consumer_index = static_cast<size_t>(consumer);
  const auto first_pin      = [&] {
    PinnedThumbnailState pin{.ref_count_ = 1, .image_id_ = imageId, .resolution_ = key.resolution};
    pin.consumer_refs_[consumer_index] = 1;
    return pin;
  };

  if (visible) {
    if (!thumb_svc) {
      return;
    }

    auto pin_it = thumbnail_pins_.find(key);
    if (pin_it != thumbnail_pins_.end()) {
      auto& pin = pin_it->second;
      if (pin.image_id_ == imageId) {
        pin.ref_count_++;
        pin.consumer_refs_[consumer_index]++;
        const auto* item = library_.FindAlbumItem(elementId);
        if (item == nullptr) {
          // No row carries the state of a photo outside the loaded rows: the new consumer gets
          // the stored tier, or the render that is on the way publishes it.
          const QString url =
              image_store_->CurrentUrl(elementId, static_cast<uint32_t>(key.resolution));
          if (!url.isEmpty()) {
            library_.EmitThumbnailUpdated(static_cast<uint>(elementId), url, false, false,
                                          QString{});
          } else if (!thumbnail_active_flags_.contains(key)) {
            RequestThumbnail(elementId, imageId, maxEdge, 0, priority);
          }
          return;
        }
        if (item->thumb_url.isEmpty() && !item->thumb_loading && item->thumb_error_text.isEmpty()) {
          RequestThumbnail(elementId, imageId, maxEdge, 0, priority);
        }
        return;
      }

      ReleasePinnedThumbnailRequest(key);
      try {
        // Same element/key now points at different image content. Treat this
        // as content invalidation rather than a zoom-tier release.
        thumb_svc->InvalidateThumbnail(elementId);
      } catch (...) {
      }
      thumbnail_pins_[key] = first_pin();
    } else {
      if (const auto carried = carried_tiers_.find(key); carried != carried_tiers_.end()) {
        // A tier that a result replacement kept (#1549): the pin takes the stored image and the
        // pin of the cache entry that the carry holds, and starts no request.
        const QString url =
            carried->second == imageId
                ? image_store_->CurrentUrl(elementId, static_cast<uint32_t>(key.resolution))
                : QString{};
        if (!url.isEmpty()) {
          carried_tiers_.erase(carried);
          thumbnail_pins_[key] = first_pin();
          const auto* item     = library_.FindAlbumItem(elementId);
          if (item == nullptr) {
            library_.EmitThumbnailUpdated(static_cast<uint>(elementId), url, false, false,
                                          QString{});
          } else if (item->thumb_url != url || item->thumb_loading) {
            UpdateThumbnailState(elementId, url, false, false);
          }
          return;
        }
        ReleaseCarriedTier(key);
      }
      // Pins of other tiers belong to other consumers (the grid and the Editor filmstrip can
      // show the same element at different tiers). A consumer that changes its own tier
      // releases its old tier itself.
      thumbnail_pins_[key] = first_pin();
    }

    // A row with a known missing source checks the file again before it asks for a render. The
    // path read goes through the image pool, which reads the database on a pool miss, so a row
    // without that mark does not resolve it: a scroll pins a whole row of cards on this thread.
    const auto* item = library_.FindAlbumItem(elementId);
    if (item != nullptr && item->thumb_missing_source) {
      const auto source_path = ResolveThumbnailSourcePath(elementId, imageId);
      if (!source_path.empty() && !PathExists(source_path)) {
        UpdateThumbnailState(elementId, QString(), false, true, MissingSourceTitle());
        return;
      }
    }
    RequestThumbnail(elementId, imageId, maxEdge, 0, priority);
    return;
  }

  const auto it = thumbnail_pins_.find(key);
  if (it == thumbnail_pins_.end() || it->second.consumer_refs_[consumer_index] == 0) {
    // A tile whose pin a result replacement of its list already released.
    return;
  }

  it->second.consumer_refs_[consumer_index]--;
  if (it->second.ref_count_ > 1) {
    it->second.ref_count_--;
    return;
  }

  thumbnail_pins_.erase(it);

  // Strategy B: mark only this request key as inactive.
  DeactivateThumbnailRequest(key);
  image_store_->Remove(elementId, static_cast<uint32_t>(key.resolution));

  const auto* item = library_.FindAlbumItem(elementId);
  const bool  missing_source = item != nullptr && item->thumb_missing_source;
  if (!IsThumbnailPinned(elementId)) {
    UpdateThumbnailState(elementId, QString(), false, missing_source);
  } else {
    ShowRemainingPinnedTier(elementId);
  }
  if (thumb_svc) {
    try {
      thumb_svc->ReleaseThumbnail(key);
    } catch (...) {
    }
  }
}

void ThumbnailManager::SetThumbnailPriority(sl_element_id_t elementId, uint32_t maxEdge,
                                            ThumbnailRequestPriority priority) {
  const auto key = MakeThumbnailKey(elementId, maxEdge);
  const auto pin = thumbnail_pins_.find(key);
  if (pin == thumbnail_pins_.end() || !thumbnail_active_flags_.contains(key) ||
      pin->second.consumer_refs_[static_cast<size_t>(ThumbnailConsumer::kEditor)] > 0) {
    return;
  }
  if (auto thumb_svc = library_.project()->handler().thumbnail_service()) {
    thumb_svc->SetRequestPriority(key, priority);
  }
}

void ThumbnailManager::ShowRemainingPinnedTier(sl_element_id_t elementId) {
  const ThumbnailCacheKey* remaining_key      = nullptr;
  image_id_t               remaining_image_id = 0;
  for (const auto& [key, pin] : thumbnail_pins_) {
    if (key.element_id == elementId && pin.ref_count_ > 0 &&
        (remaining_key == nullptr || key.resolution > remaining_key->resolution)) {
      remaining_key      = &key;
      remaining_image_id = pin.image_id_;
    }
  }
  if (remaining_key == nullptr) {
    return;
  }

  const ThumbnailCacheKey key = *remaining_key;

  // The row may still carry the released tier's URL, whose pixels just left the store.
  const auto    max_edge = static_cast<uint32_t>(key.resolution);
  const QString url      = image_store_->CurrentUrl(elementId, max_edge);
  if (!url.isEmpty()) {
    UpdateThumbnailState(elementId, url, false, false);
    return;
  }
  // A request in flight publishes the remaining tier. Until then the row keeps its URL, so a card
  // that already shows the released tier keeps those pixels instead of going blank.
  if (!thumbnail_active_flags_.contains(key)) {
    RequestThumbnail(elementId, remaining_image_id, max_edge);
  }
}

void ThumbnailManager::FinishThumbnailRequest(const ThumbnailCacheKey&                  key,
                                              const std::shared_ptr<std::atomic<bool>>& is_active) {
  const auto flag_it = thumbnail_active_flags_.find(key);
  if (flag_it != thumbnail_active_flags_.end() && flag_it->second == is_active) {
    thumbnail_active_flags_.erase(flag_it);
  }
}

void ThumbnailManager::RequestThumbnail(sl_element_id_t elementId, image_id_t imageId,
                                        uint32_t maxEdge, int retryAttempt,
                                        ThumbnailRequestPriority priority) {
  if (stored_missing_sources_.contains(elementId)) {
    // A mounted photo whose file the last scan did not find: the tile shows the missing state,
    // and no render reads a cached thumbnail of a file that is gone.
    UpdateThumbnailState(elementId, QString(), false, true);
    return;
  }
  auto thumb_svc = library_.project()->handler().thumbnail_service();
  if (!thumb_svc) {
    return;
  }

  const auto key = MakeThumbnailKey(elementId, maxEdge);
  AttachStoreBudget(*thumb_svc);

  const auto* item = library_.FindAlbumItem(elementId);
  const QString existing_thumb_url = item != nullptr ? item->thumb_url : QString{};
  UpdateThumbnailState(elementId, existing_thumb_url, true, false);

  // Strategy B: create active flag for this request key.
  // When this key is unpinned, the flag is set to false,
  // and the callback skips QImage conversion.
  auto is_active = std::make_shared<std::atomic<bool>>(true);
  {
    // Invalidate any previous flag for this exact key.
    auto old_it = thumbnail_active_flags_.find(key);
    if (old_it != thumbnail_active_flags_.end() && old_it->second) {
      old_it->second->store(false);
    }
    thumbnail_active_flags_[key] = is_active;
  }

  // The service stores this callback in its pending requests until the render answers, and the
  // dispatcher queues it on the application. A strong reference would keep the service, its
  // pipeline, and the project database alive after the project closes, so capture a weak one.
  std::weak_ptr<ThumbnailService> weak_service = thumb_svc;
  QPointer<LibraryModule>         self(&library_);

  CallbackDispatcher dispatcher = [](std::function<void()> fn) {
    auto* app = QCoreApplication::instance();
    if (!app) {
      fn();
      return;
    }
    QMetaObject::invokeMethod(app, std::move(fn), Qt::QueuedConnection);
  };

  try {
    thumb_svc->GetThumbnailDetailed(
        elementId, imageId,
        [self, weak_service, elementId, imageId, maxEdge, key, retryAttempt,
         is_active](ThumbnailRequestResult result) {
        // Strategy B: skip QImage conversion if this request was cancelled.
        if (!is_active || !is_active->load()) {
          return;
        }

        if (result.status == ThumbnailRequestStatus::kCanceled) {
          return;
        }

        auto guard = std::move(result.guard);
        if (!guard || !guard->thumbnail_buffer_) {
          if (self) {
            if (IsRetryableEmptyThumbnailResult(result) && self->thumbs().IsThumbnailPinned(key) &&
                retryAttempt < 1) {
              self->thumbs().RequestThumbnail(elementId, imageId, maxEdge, retryAttempt + 1);
              return;
            }

            const auto source_path = self->thumbs().ResolveThumbnailSourcePath(elementId, imageId);
            const bool missing_source = !source_path.empty() && !PathExists(source_path);
            // The record of the failure (#1299); the tile shows its title, and the detail is in
            // the log line of the record (#1304).
            const ErrorRecord record  = ErrorRecordFromMessage(
                result.message.empty() ? "Thumbnail render returned no image." : result.message,
                ErrorScope::Photo);
            const QString error_text =
                missing_source
                    ? MissingSourceTitle()
                    : ErrorRecordVariant(record).value(QStringLiteral("title")).toString();
            self->thumbs().FinishThumbnailRequest(key, is_active);
            self->thumbs().UpdateThumbnailState(elementId, QString(), false, missing_source,
                                              error_text);
            // The tile shows the error on the photo; the service logs the record and shows a
            // record of the function or the backend scope at its position (#1299).
            if (!missing_source) {
              if (auto* records = self->error_records()) {
                records->Report(record);
              }
            }
          }
          if (self && !self->thumbs().IsThumbnailPinned(key)) {
            try {
              if (auto service = weak_service.lock()) {
                service->ReleaseThumbnail(key);
              }
            } catch (...) {
            }
          }
          return;
        }
        if (!self) {
          try {
            if (auto service = weak_service.lock()) {
              service->ReleaseThumbnail(key);
            }
          } catch (...) {
          }
          return;
        }

        auto image_store = self->thumbs().image_store();
        std::thread([self, weak_service, elementId, maxEdge, key, is_active, image_store,
                     guard = std::move(guard)]() mutable {
          // Strategy B: re-check before expensive conversion.
          if (!is_active || !is_active->load()) {
            return;
          }

          QString thumbUrl;
          QString errorText;
          try {
            auto* buffer = guard->thumbnail_buffer_.get();
            if (!buffer) {
              errorText = QObject::tr("Thumbnail render returned no image buffer.");
            } else {
              if (!buffer->cpu_data_valid_ && buffer->gpu_data_valid_) {
                buffer->SyncToCPU();
              }
              if (buffer->cpu_data_valid_) {
                QImage image = album_util::MatRgba32fToQImageCopy(buffer->GetCPUData());
                if (!image.isNull()) {
                  const int scaled_max_edge = static_cast<int>(std::max<uint32_t>(1, maxEdge));
                  QImage scaled = image.scaled(scaled_max_edge, scaled_max_edge,
                                               Qt::KeepAspectRatio, Qt::SmoothTransformation);
                  if (image_store) {
                    const uint32_t store_edge = static_cast<uint32_t>(key.resolution);
                    thumbUrl =
                        image_store->Put(elementId, store_edge, std::move(scaled), guard->encoding);
                  }
                  if (thumbUrl.isEmpty()) {
                    errorText =
                        QObject::tr("Thumbnail conversion produced no image provider URL.");
                  }
                } else {
                  errorText =
                      QObject::tr("Thumbnail CPU buffer could not be converted to an image.");
                }
              } else {
                errorText = QObject::tr("Thumbnail render did not produce CPU image data.");
              }
            }
          } catch (...) {
            errorText = CurrentExceptionText("Unknown thumbnail conversion error.");
          }

          if (self) {
            QMetaObject::invokeMethod(
                self,
                [self, weak_service, elementId, key, thumbUrl, errorText, is_active]() {
                  if (!self) {
                    return;
                  }

                  // Strategy B: final check before emitting signal.
                  if (!is_active || !is_active->load()) {
                    return;
                  }

                  self->thumbs().FinishThumbnailRequest(key, is_active);
                  const bool pinned = self->thumbs().IsThumbnailPinned(key);
                  if (pinned) {
                    const bool render_error = thumbUrl.isEmpty();
                    self->thumbs().UpdateThumbnailState(
                        elementId, thumbUrl, false, false,
                        render_error
                            ? (errorText.isEmpty()
                                   ? QObject::tr("Thumbnail conversion produced no image.")
                                   : errorText)
                            : QString{});
                  } else if (!self->thumbs().IsThumbnailPinned(elementId)) {
                    self->thumbs().RemoveUncarriedImages(elementId);
                    self->thumbs().UpdateThumbnailState(
                        elementId, self->thumbs().CarriedUrl(elementId), false, false);
                  }
                  if (!pinned) {
                    try {
                      if (auto service = weak_service.lock()) {
                        service->ReleaseThumbnail(key);
                      }
                    } catch (...) {
                    }
                  }
                },
                Qt::QueuedConnection);
          }
        }).detach();
        },
        true, dispatcher, key.resolution, priority);
  } catch (...) {
    UpdateThumbnailState(elementId, QString(), false, false,
                         CurrentExceptionText("Unknown thumbnail request error."));
  }
}

bool ThumbnailManager::RefreshCurrentThumbnail(sl_element_id_t elementId, image_id_t imageId) {
  if (elementId == 0 || imageId == 0) {
    return false;
  }

  // A carried tier shows the content before this refresh.
  ReleaseCarriedTiersIf(
      [elementId](const ThumbnailCacheKey& key) { return key.element_id == elementId; });

  // Every pinned tier is refreshed: the grid and the Editor filmstrip can pin the same element
  // at different tiers, and either tier can become the one the row shows.
  std::vector<ThumbnailCacheKey> pinned_keys;
  for (const auto& [key, pin] : thumbnail_pins_) {
    if (key.element_id == elementId && pin.image_id_ == imageId && pin.ref_count_ > 0) {
      pinned_keys.push_back(key);
    }
  }
  for (const auto& key : pinned_keys) {
    RequestThumbnail(elementId, imageId, static_cast<uint32_t>(key.resolution));
  }
  return !pinned_keys.empty();
}

void ThumbnailManager::SetStoredMissingSources(std::unordered_set<sl_element_id_t> element_ids) {
  auto previous           = std::move(stored_missing_sources_);
  stored_missing_sources_ = std::move(element_ids);
  for (const auto element_id : stored_missing_sources_) {
    if (!previous.contains(element_id) && library_.FindAlbumItem(element_id) != nullptr) {
      UpdateThumbnailState(element_id, QString(), false, true);
    }
  }
  for (const auto element_id : previous) {
    if (stored_missing_sources_.contains(element_id)) {
      continue;
    }
    const auto* item = library_.FindAlbumItem(element_id);
    if (item == nullptr) {
      continue;
    }
    const auto image_id = item->image_id;
    UpdateThumbnailState(element_id, QString(), false, false);
    (void)RefreshCurrentThumbnail(element_id, image_id);
  }
}

void ThumbnailManager::UpdateThumbnailState(sl_element_id_t elementId, const QString& thumbUrl,
                                            bool loading, bool missingSource,
                                            const QString& errorText) {
  // Each row that shows the photo gets the state: the Library row and the Editor list row.
  if (library_.UpdateItemThumbnailState(elementId, thumbUrl, loading, missingSource, errorText)) {
    library_.EmitThumbnailUpdated(static_cast<uint>(elementId), thumbUrl, loading, missingSource,
                                  errorText);
    return;
  }
  // A pinned photo outside the loaded rows, for example the open editor image that the Editor
  // list does not hold: its consumer reads the state from ThumbnailUpdated alone.
  if (library_.FindAlbumItem(elementId) == nullptr && IsThumbnailPinned(elementId)) {
    library_.EmitThumbnailUpdated(static_cast<uint>(elementId), thumbUrl, loading, missingSource,
                                  errorText);
  }
}

bool ThumbnailManager::IsThumbnailPinned(sl_element_id_t elementId) const {
  for (const auto& [key, pin] : thumbnail_pins_) {
    if (key.element_id == elementId && pin.ref_count_ > 0) {
      return true;
    }
  }
  return false;
}

bool ThumbnailManager::IsThumbnailPinned(const ThumbnailCacheKey& key) const {
  const auto it = thumbnail_pins_.find(key);
  return it != thumbnail_pins_.end() && it->second.ref_count_ > 0;
}

void ThumbnailManager::ReleaseStoreImageIfUnpinned(const ThumbnailCacheKey& key) {
  if (!IsThumbnailPinned(key) && !carried_tiers_.contains(key)) {
    image_store_->Remove(key.element_id, static_cast<uint32_t>(key.resolution));
  }
}

void ThumbnailManager::SetDisplayDestination(
    std::shared_ptr<const DisplayDestination> destination) {
  if (image_store_->Destination() == destination) {
    return;
  }
  image_store_->SetDestination(std::move(destination));

  std::set<sl_element_id_t> pinned_elements;
  for (const auto& [key, pin] : thumbnail_pins_) {
    if (pin.ref_count_ > 0) {
      pinned_elements.insert(key.element_id);
    }
  }
  for (const auto element_id : pinned_elements) {
    const auto* item = library_.FindAlbumItem(element_id);
    if (item == nullptr) {
      continue;
    }
    // The row keeps the tier it shows; only the revision of that tier changes.
    sl_element_id_t shown_element = 0;
    uint32_t        shown_edge    = 0;
    if (!ThumbnailImageStore::ParseUrl(item->thumb_url, &shown_element, &shown_edge, nullptr) ||
        shown_element != element_id) {
      continue;
    }
    const QString url = image_store_->CurrentUrl(element_id, shown_edge);
    if (!url.isEmpty()) {
      UpdateThumbnailState(element_id, url, item->thumb_loading, item->thumb_missing_source,
                           item->thumb_error_text);
    }
  }
}

void ThumbnailManager::DeactivateThumbnailRequest(const ThumbnailCacheKey& key) {
  auto flag_it = thumbnail_active_flags_.find(key);
  if (flag_it != thumbnail_active_flags_.end() && flag_it->second) {
    flag_it->second->store(false);
  }
  thumbnail_active_flags_.erase(key);
}

void ThumbnailManager::ReleasePinnedThumbnailRequest(const ThumbnailCacheKey& key) {
  auto it = thumbnail_pins_.find(key);
  if (it != thumbnail_pins_.end()) {
    thumbnail_pins_.erase(it);
  }
  DeactivateThumbnailRequest(key);
  image_store_->Remove(key.element_id, static_cast<uint32_t>(key.resolution));

  auto thumb_svc = library_.project()->handler().thumbnail_service();
  if (thumb_svc) {
    try {
      thumb_svc->ReleaseThumbnail(key);
    } catch (...) {
    }
  }
}

void ThumbnailManager::RemoveThumbnailState(sl_element_id_t elementId, image_id_t imageId) {
  (void)imageId;
  if (elementId == 0) {
    return;
  }

  std::vector<ThumbnailCacheKey> keys_to_release;
  for (const auto& [key, pin] : thumbnail_pins_) {
    (void)pin;
    if (key.element_id == elementId) {
      keys_to_release.push_back(key);
    }
  }
  for (const auto& key : keys_to_release) {
    thumbnail_pins_.erase(key);
    DeactivateThumbnailRequest(key);
  }

  // Strategy B: invalidate active flags for every request key under this element.
  std::vector<ThumbnailCacheKey> flags_to_release;
  for (const auto& [key, flag] : thumbnail_active_flags_) {
    (void)flag;
    if (key.element_id == elementId) {
      flags_to_release.push_back(key);
    }
  }
  for (const auto& key : flags_to_release) {
    DeactivateThumbnailRequest(key);
  }
  // InvalidateThumbnail below removes the cache entries, with the pins of the carries.
  std::erase_if(carried_tiers_,
                [elementId](const auto& carried) { return carried.first.element_id == elementId; });

  image_store_->RemoveElement(elementId);
  UpdateThumbnailState(elementId, QString(), false, false);

  auto thumb_svc = library_.project()->handler().thumbnail_service();
  if (!thumb_svc) {
    return;
  }

  try {
    thumb_svc->CancelPending(elementId);
    thumb_svc->InvalidateThumbnail(elementId);
  } catch (...) {
  }
}

void ThumbnailManager::ReleaseUnloadedThumbnailPins() {
  // Minimal operation keys are necessary because release erases both pin and request maps.
  constexpr auto                 kLibrary = static_cast<size_t>(ThumbnailConsumer::kLibrary);
  const auto&                    rows     = library_.model();
  std::vector<ThumbnailCacheKey> removed;
  for (const auto& [key, pin] : thumbnail_pins_) {
    if (pin.consumer_refs_[kLibrary] > 0 && !rows.itemByFile(key.element_id)) {
      removed.push_back(key);
    }
  }
  std::erase_if(visible_occurrences_, [&rows](const auto& occurrence) {
    return !rows.itemByFile(std::get<1>(occurrence));
  });
  ReleaseConsumerPins(removed, ThumbnailConsumer::kLibrary);
  ReleaseCarriedTiersIf(
      [&rows](const ThumbnailCacheKey& key) { return !rows.itemByFile(key.element_id); });
}

void ThumbnailManager::ReleaseConsumerThumbnailPins(ThumbnailConsumer consumer,
                                                    const KeptPhotos& kept) {
  if (consumer == ThumbnailConsumer::kLibrary) {
    visible_occurrences_.clear();
    // The tiers that an earlier replacement carried stay only for a photo that this result
    // keeps too.
    ReleaseCarriedTiersIf([this, &kept](const ThumbnailCacheKey& key) {
      const auto photo = kept.find(key.element_id);
      return photo == kept.end() || photo->second != carried_tiers_.at(key);
    });
  }
  AdvancePinGeneration(consumer);
  const auto                     index = static_cast<size_t>(consumer);
  std::vector<ThumbnailCacheKey> keys;
  for (const auto& [key, pin] : thumbnail_pins_) {
    if (pin.consumer_refs_[index] > 0) {
      keys.push_back(key);
    }
  }
  ReleaseConsumerPins(keys, consumer, kept);
}

void ThumbnailManager::AdvancePinGeneration(ThumbnailConsumer consumer) {
  ++pin_generations_[static_cast<size_t>(consumer)];
  if (consumer == ThumbnailConsumer::kLibrary) {
    // Read by the tile layers of the Library grid (LibraryTileLayer).
    library_.NotifyThumbnailPinGenerationChanged();
  }
}

void ThumbnailManager::ReleaseConsumerPins(const std::vector<ThumbnailCacheKey>& keys,
                                           ThumbnailConsumer consumer, const KeptPhotos& kept) {
  const auto                     index = static_cast<size_t>(consumer);
  std::vector<ThumbnailCacheKey> released;
  bool                           carried_any = false;
  for (const auto& key : keys) {
    const auto it = thumbnail_pins_.find(key);
    if (it == thumbnail_pins_.end()) {
      continue;
    }
    auto& pin = it->second;
    pin.ref_count_ -= std::min(pin.ref_count_, pin.consumer_refs_[index]);
    pin.consumer_refs_[index] = 0;
    if (pin.ref_count_ != 0) {
      continue;
    }
    // A tier of a kept photo with a stored image and no request in flight is carried: the pin
    // goes, the stored image and the pin of the cache entry stay (#1549).
    const auto photo = kept.find(key.element_id);
    if (photo != kept.end() && photo->second == pin.image_id_ &&
        !thumbnail_active_flags_.contains(key) &&
        !image_store_->CurrentUrl(key.element_id, static_cast<uint32_t>(key.resolution))
             .isEmpty()) {
      carried_tiers_[key] = pin.image_id_;
      thumbnail_pins_.erase(it);
      carried_any = true;
      continue;
    }
    released.push_back(key);
  }
  std::set<sl_element_id_t> elements;
  for (const auto& key : released) {
    ReleasePinnedThumbnailRequest(key);
    elements.insert(key.element_id);
  }
  // The pixels of a released tier left the store. A row that another consumer still shows gets
  // its remaining tier, a row of a carried tier keeps it, and the other rows show no thumbnail.
  // The rows change without ThumbnailUpdated: the tiles of the released consumer are about to go.
  for (const auto element_id : elements) {
    if (IsThumbnailPinned(element_id)) {
      ShowRemainingPinnedTier(element_id);
    } else if (const auto* item = library_.FindAlbumItem(element_id)) {
      const bool    missing_source = item->thumb_missing_source;
      const QString error_text     = item->thumb_error_text;
      (void)library_.UpdateItemThumbnailState(element_id, CarriedUrl(element_id), false,
                                              missing_source, error_text);
    }
  }
  if (carried_any) {
    // A carried tier that no tile of the new result pins in this time goes.
    const int token = ++carry_token_;
    QTimer::singleShot(kCarriedTierHoldMs, &library_, [this, token]() {
      if (token == carry_token_) {
        ReleaseCarriedTiersIf([](const ThumbnailCacheKey&) { return true; });
      }
    });
  }
}

template <typename Predicate>
void ThumbnailManager::ReleaseCarriedTiersIf(Predicate leaves) {
  std::vector<ThumbnailCacheKey> keys;
  for (const auto& [key, image_id] : carried_tiers_) {
    (void)image_id;
    if (leaves(key)) {
      keys.push_back(key);
    }
  }
  for (const auto& key : keys) {
    ReleaseCarriedTier(key);
  }
}

void ThumbnailManager::ReleaseCarriedTier(const ThumbnailCacheKey& key) {
  if (carried_tiers_.erase(key) == 0) {
    return;
  }
  image_store_->Remove(key.element_id, static_cast<uint32_t>(key.resolution));
  if (IsThumbnailPinned(key.element_id)) {
    ShowRemainingPinnedTier(key.element_id);
  } else if (const auto* item = library_.FindAlbumItem(key.element_id)) {
    const bool    missing_source = item->thumb_missing_source;
    const QString error_text     = item->thumb_error_text;
    (void)library_.UpdateItemThumbnailState(key.element_id, CarriedUrl(key.element_id), false,
                                            missing_source, error_text);
  }
  // The cache entry stays in the service without the pin of the carry.
  if (auto thumb_svc = library_.project()->handler().thumbnail_service()) {
    try {
      thumb_svc->ReleaseThumbnail(key);
    } catch (...) {
    }
  }
}

auto ThumbnailManager::CarriedUrl(sl_element_id_t elementId) const -> QString {
  const ThumbnailCacheKey* largest = nullptr;
  for (const auto& [key, image_id] : carried_tiers_) {
    (void)image_id;
    if (key.element_id == elementId && (largest == nullptr || key.resolution > largest->resolution)) {
      largest = &key;
    }
  }
  return largest != nullptr
             ? image_store_->CurrentUrl(elementId, static_cast<uint32_t>(largest->resolution))
             : QString{};
}

void ThumbnailManager::RemoveUncarriedImages(sl_element_id_t elementId) {
  for (const auto resolution : {ThumbnailResolution::k256, ThumbnailResolution::k512,
                                ThumbnailResolution::k1024, ThumbnailResolution::k2048}) {
    const ThumbnailCacheKey key{elementId, resolution};
    if (!carried_tiers_.contains(key)) {
      image_store_->Remove(elementId, static_cast<uint32_t>(resolution));
    }
  }
}

void ThumbnailManager::AttachStoreBudget(const ThumbnailService& service) {
  image_store_->SetMemoryBudget(service.memory_budget());
}

void ThumbnailManager::ReleaseVisibleThumbnailPins() {
  visible_occurrences_.clear();
  AdvancePinGeneration(ThumbnailConsumer::kLibrary);
  AdvancePinGeneration(ThumbnailConsumer::kEditor);
  ++carry_token_;

  auto thumb_svc = library_.project()->handler().thumbnail_service();

  std::vector<ThumbnailCacheKey> keys;
  keys.reserve(thumbnail_pins_.size() + carried_tiers_.size());
  for (const auto& [key, pin] : thumbnail_pins_) {
    (void)pin;
    keys.push_back(key);
  }
  for (const auto& [key, image_id] : carried_tiers_) {
    (void)image_id;
    keys.push_back(key);
  }

  for (const auto& key : keys) {
    if (const auto* item = library_.FindAlbumItem(key.element_id)) {
      const bool    missing_source = item->thumb_missing_source;
      const QString error_text     = item->thumb_error_text;
      (void)library_.UpdateItemThumbnailState(key.element_id, {}, false, missing_source,
                                              error_text);
    }

    DeactivateThumbnailRequest(key);

    if (thumb_svc) {
      try {
        thumb_svc->ReleaseThumbnail(key);
      } catch (...) {
      }
    }
  }
  thumbnail_pins_.clear();
  carried_tiers_.clear();
  thumbnail_active_flags_.clear();
  image_store_->Clear();
  // The budget of the closed project no longer counts the store; the next request attaches it
  // to the budget of the open one.
  image_store_->SetMemoryBudget(nullptr);
}

}  // namespace alcedo::ui
