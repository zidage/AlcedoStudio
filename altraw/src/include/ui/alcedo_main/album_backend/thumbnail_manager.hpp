//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QString>
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "app/thumbnail_service.hpp"
#include "type/type.hpp"
#include "ui/alcedo_main/album_backend/thumbnail_image_provider.hpp"
#include "ui/edit_viewer/window_display_destination.hpp"

namespace altraw::ui {

class LibraryModule;

/// The list whose tiles hold a thumbnail pin. A result replacement of the Library releases the
/// pins of its own tiles only; the filmstrip of the Editor keeps its pins (#1546).
enum class ThumbnailConsumer : std::uint8_t {
  kLibrary = 0,  ///< The Library grid, its sections, and the welcome covers.
  kEditor  = 1,  ///< The Editor filmstrip (EditorPhotoList).
};

/// Manages thumbnail pin reference counts and async image:// provider delivery.
///
/// The thumbnail state of a photo goes to every row that shows the photo: the row of the Library
/// model and the row of the Editor list model (LibraryModule::UpdateItemThumbnailState).
class ThumbnailManager {
 public:
  explicit ThumbnailManager(LibraryModule& library);

  /// Pin (@p visible) or release one tile of @p consumer. A release of a consumer that holds no
  /// pin of the key (its pins were released in bulk) changes nothing. A pin that starts a
  /// request gives it @p priority (#1552).
  void SetThumbnailVisible(sl_element_id_t elementId, image_id_t imageId, bool visible,
                           uint32_t                 maxEdge  = 1024,
                           ThumbnailConsumer        consumer = ThumbnailConsumer::kLibrary,
                           ThumbnailRequestPriority priority = ThumbnailRequestPriority::kVisible);
  /**
   * @brief Change the priority of the waiting request of the Library pin of @p elementId at
   *        @p maxEdge (#1552): a photo of the prefetch rows that enters the view, or the reverse.
   *
   * A key that the Editor filmstrip also pins keeps its priority: the filmstrip shows it.
   * @thread The GUI thread.
   */
  void SetThumbnailPriority(sl_element_id_t elementId, uint32_t maxEdge,
                            ThumbnailRequestPriority priority);
  /// Visibility of one occurrence of a photo in a grouped view, identified by
  /// `(group_key, elementId, tier)`. Repeated notifications for the same occurrence change
  /// nothing; the photo stays pinned while at least one of its occurrences is visible.
  void SetOccurrenceThumbnailVisible(const std::string& group_key, sl_element_id_t elementId,
                                     image_id_t imageId, bool visible, uint32_t maxEdge = 1024);
  /// Number of visible occurrences registered for @p elementId (all tiers).
  [[nodiscard]] auto VisibleOccurrenceCount(sl_element_id_t elementId) const -> size_t;
  void RequestThumbnail(sl_element_id_t elementId, image_id_t imageId, uint32_t maxEdge = 1024,
                        int                      retryAttempt = 0,
                        ThumbnailRequestPriority priority     = ThumbnailRequestPriority::kVisible);
  /// Request every pinned tier of @p elementId again. Returns false when no tier is pinned.
  [[nodiscard]] bool RefreshCurrentThumbnail(sl_element_id_t elementId, image_id_t imageId);
  void UpdateThumbnailState(sl_element_id_t elementId, const QString& thumbUrl, bool loading,
                            bool missingSource, const QString& errorText = {});
  [[nodiscard]] bool IsThumbnailPinned(sl_element_id_t elementId) const;
  void               RemoveThumbnailState(sl_element_id_t elementId, image_id_t imageId);
  /// Release every pin of every consumer and empty the image store (project close, shutdown).
  /// Starts a new pin generation of each consumer.
  void               ReleaseVisibleThumbnailPins();
  /// The photos of the first page of a new result, with their images (#1549).
  using KeptPhotos = std::unordered_map<sl_element_id_t, image_id_t>;
  /**
   * @brief Release the pins of @p consumer (a result replacement of its list). A key that
   *        another consumer also pins stays pinned, with its stored image. Starts a new pin
   *        generation of @p consumer. GUI thread only.
   *
   * A released tier of a photo that @p kept holds with the same image is carried (#1549): its
   * stored image and its cache entry stay, and the row keeps its URL. A tile of the new result
   * that pins the tier shows the stored image and starts no request. A carried tier that no
   * tile pins goes after kCarriedTierHoldMs, at the next replacement that does not keep its
   * photo, or when its photo leaves the loaded rows.
   */
  void               ReleaseConsumerThumbnailPins(ThumbnailConsumer consumer,
                                                  const KeptPhotos& kept = {});
  /// Time that a carried tier waits for a tile of the new result to pin it.
  static constexpr int kCarriedTierHoldMs = 1000;
  /// Number of carried tiers; read by tests.
  [[nodiscard]] auto CarriedTierCount() const -> size_t { return carried_tiers_.size(); }
  /**
   * @brief The pin generation of @p consumer: the number of bulk releases of its pins
   *        (ReleaseConsumerThumbnailPins, ReleaseVisibleThumbnailPins).
   *
   * A tile that pinned in an older generation holds no pin any more (#1553): it pins again and
   * never releases the old pin, which could be the pin of another tile of the same photo by now.
   */
  [[nodiscard]] auto PinGeneration(ThumbnailConsumer consumer) const -> int {
    return pin_generations_[static_cast<size_t>(consumer)];
  }
  /// Release only the Library pins whose photo values left the accepted display pages. Existing
  /// cache entries stay available; no source invalidation or decode is requested. GUI thread only.
  void               ReleaseUnloadedThumbnailPins();

  /**
   * @brief Take the mounted photos whose stored source state is missing (Mounted Folder Plan,
   *        MF6). Their tiles show the missing state and request no render. A photo that leaves
   *        the set is requested again in each pinned tier.
   * @thread The GUI thread.
   */
  void               SetStoredMissingSources(std::unordered_set<sl_element_id_t> element_ids);
  [[nodiscard]] auto IsStoredMissingSource(sl_element_id_t elementId) const -> bool {
    return stored_missing_sources_.contains(elementId);
  }

  /// Drop a store entry only when the library grid/filmstrip is not pinning that key.
  void ReleaseStoreImageIfUnpinned(const ThumbnailCacheKey& key);

  /**
   * @brief Convert the thumbnails to @p destination and give each loaded row its new URL.
   *
   * The store keeps its source pixels and gives each entry a new revision; each pinned row that
   * shows a stored tier gets the new URL of that tier through UpdateThumbnailState (the library
   * model and LibraryModule::ThumbnailUpdated). Nothing renders again. An equal destination
   * changes nothing. Null converts nothing.
   * @thread The GUI thread.
   */
  void               SetDisplayDestination(std::shared_ptr<const DisplayDestination> destination);

  [[nodiscard]] auto image_store() -> std::shared_ptr<ThumbnailImageStore> { return image_store_; }
  [[nodiscard]] auto image_store() const -> std::shared_ptr<ThumbnailImageStore> {
    return image_store_;
  }

 private:
  struct PinnedThumbnailState {
    /// Sum of consumer_refs_.
    uint32_t                ref_count_     = 0;
    /// Pins of each ThumbnailConsumer.
    std::array<uint32_t, 2> consumer_refs_{};
    image_id_t              image_id_      = 0;
    ThumbnailResolution     resolution_    = ThumbnailResolution::k1024;
  };

  /// Drop the pins of @p consumer on @p keys. Keys without pins left are released, or carried
  /// when @p kept holds their photo (see ReleaseConsumerThumbnailPins); the rows of the
  /// released photos show the remaining tier, or no thumbnail.
  void ReleaseConsumerPins(const std::vector<ThumbnailCacheKey>& keys,
                           ThumbnailConsumer consumer, const KeptPhotos& kept = {});
  /// Release the carried tier @p key: its stored image and the pin of its cache entry. The row
  /// of its photo shows another tier, or no thumbnail.
  void ReleaseCarriedTier(const ThumbnailCacheKey& key);
  /// Release every carried tier for which @p leaves is true.
  template <typename Predicate>
  void ReleaseCarriedTiersIf(Predicate leaves);
  /// URL of the largest carried tier of @p elementId, or empty.
  [[nodiscard]] auto CarriedUrl(sl_element_id_t elementId) const -> QString;
  /// Remove the stored images of @p elementId except the carried tiers.
  void               RemoveUncarriedImages(sl_element_id_t elementId);
  /// Count the image store in the memory budget of @p service (#1549).
  void               AttachStoreBudget(const ThumbnailService& service);
  /// Start a new pin generation of @p consumer (see PinGeneration).
  void AdvancePinGeneration(ThumbnailConsumer consumer);

  [[nodiscard]] auto ResolveThumbnailSourcePath(sl_element_id_t elementId,
                                                image_id_t      imageId) const
      -> std::filesystem::path;
  [[nodiscard]] static auto PathExists(const std::filesystem::path& path) -> bool;
  [[nodiscard]] bool        IsThumbnailPinned(const ThumbnailCacheKey& key) const;
  void                      DeactivateThumbnailRequest(const ThumbnailCacheKey& key);
  void ReleasePinnedThumbnailRequest(const ThumbnailCacheKey& key);
  /// After one tier of @p elementId was released while another stays pinned, show the remaining
  /// tier (the largest one): its stored image, or a new request when none is in flight.
  void ShowRemainingPinnedTier(sl_element_id_t elementId);
  /// A request for @p key answered. Forget its active flag unless a newer request replaced it.
  void FinishThumbnailRequest(const ThumbnailCacheKey&                  key,
                              const std::shared_ptr<std::atomic<bool>>& is_active);

  LibraryModule& library_;
  std::shared_ptr<ThumbnailImageStore> image_store_{std::make_shared<ThumbnailImageStore>()};
  // TODO: Move pin ref-count tracking into ThumbnailService.
  std::unordered_map<ThumbnailCacheKey, PinnedThumbnailState> thumbnail_pins_{};
  /// See PinGeneration; one per ThumbnailConsumer.
  std::array<int, 2>                                           pin_generations_{};
  /// See SetStoredMissingSources.
  std::unordered_set<sl_element_id_t>                          stored_missing_sources_{};
  /// Carried tiers (ReleaseConsumerThumbnailPins) and their images. A carried tier has no pin;
  /// it keeps its stored image and holds one pin of its cache entry in the service.
  std::unordered_map<ThumbnailCacheKey, image_id_t>            carried_tiers_{};
  /// Advanced by each carry and each release of all carried tiers; a release timer of an older
  /// value does nothing.
  int                                                          carry_token_ = 0;
  /// Visible grouped-view occurrences: (group key, element id, tier edge).
  std::set<std::tuple<std::string, sl_element_id_t, uint32_t>> visible_occurrences_{};
  // Strategy B: active flags for in-flight thumbnail requests. A key leaves the map when its
  // request is released or answers.
  std::unordered_map<ThumbnailCacheKey, std::shared_ptr<std::atomic<bool>>>
      thumbnail_active_flags_{};
};

}  // namespace altraw::ui
