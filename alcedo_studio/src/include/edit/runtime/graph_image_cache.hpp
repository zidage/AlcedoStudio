//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <list>
#include <map>
#include <stdexcept>
#include <utility>
#include <vector>

#include "edit/graph/graph_ids.hpp"
#include "edit/runtime/result_persistence.hpp"
#include "edit/runtime/result_representation.hpp"
#include "edit/runtime/runtime_revision.hpp"
#include "edit/runtime/texture_pool.hpp"

namespace alcedo {

/**
 * @brief GPU image results: one current published result per GraphValueId.
 *
 * Lookup uses required revision plus representation, not parameter hashes.
 * Callers must use @ref AcquireTextureForWrite, @ref FindValidResult /
 * @ref BindValidResult, and @ref PublishSuccessfulSubmission. A matching
 * ResourceId is allocation reuse, not a content hit. Not thread-safe. One
 * in-flight submission.
 *
 * A render for another result view (another display target, #1498) sets the results that it
 * cannot reuse aside with @ref SetAsideForView in place of a drop, and @ref ReturnFromView makes
 * them current again when their view renders next. A view keeps one set, and at most
 * @ref kMaxSetAsideViews sets are kept.
 *
 * Callers drop published results that this frame cannot reuse. Stale published
 * results are dropped after collecting each frame's required revisions. Idle
 * pool textures from obsolete extents are reclaimed after GPU last-use.
 *
 * @tparam Backend Texture factory used by TexturePool.
 */
template <class Backend>
class GraphImageCache {
 public:
  /**
   * @brief True when the current published result matches revision and representation
   *        and @p last_writer has completed.
   */
  [[nodiscard]] auto FindValidResult(const GraphValueId& id, RuntimeRevision required_revision,
                                     const ResultRepresentation& needed,
                                     std::uint64_t completed_submission) const -> bool {
    const auto* published = FindPublished(id);
    return published != nullptr && published->revision == required_revision &&
           required_revision != 0 && RepresentationSatisfies(published->representation, needed) &&
           !WriterBusy(*published, completed_submission);
  }

  /**
   * @brief Bind the current published result of @p id when it satisfies the query.
   *
   * Counts a validity hit or a classified miss (missing, revision, representation,
   * or in-flight writer). Policy bypass must not call this.
   */
  auto BindValidResult(const GraphValueId& id, RuntimeRevision required_revision,
                       const ResultRepresentation& needed, std::uint64_t completed_submission)
      -> ResourceLease<Backend>* {
    ++lookups_;
    auto* published = FindPublished(id);
    if (published == nullptr) {
      ++missing_misses_;
      return nullptr;
    }
    if (required_revision == 0 || published->revision != required_revision) {
      ++revision_misses_;
      return nullptr;
    }
    if (!RepresentationSatisfies(published->representation, needed)) {
      ++representation_misses_;
      return nullptr;
    }
    if (WriterBusy(*published, completed_submission)) {
      ++writer_busy_misses_;
      return nullptr;
    }
    ++content_hits_;
    return &published->texture;
  }

  /**
   * @brief Allocate or reuse a texture for an unpublished write of @p id.
   *
   * Reuses an in-flight write slot of the same size, otherwise a matching free
   * pool entry, otherwise a new allocation. Does not steal a published result.
   * Throws when the backend cannot create the texture.
   *
   * @pre @p pool outlives this cache.
   */
  auto AcquireTextureForWrite(TexturePool<Backend>& pool, const GraphValueId& id,
                              const TextureRequest& request) -> ResourceLease<Backend>& {
    if (request.width == 0 || request.height == 0) {
      throw std::runtime_error("GraphImageCache::AcquireTextureForWrite: invalid size");
    }
    if (auto* slot = FindWrite(id)) {
      if (!slot->texture.Empty()) {
        const auto& tex = slot->texture.Texture();
        if (tex.Width() == request.width && tex.Height() == request.height &&
            tex.Format() == request.format) {
          slot->has_revision   = false;
          slot->revision       = 0;
          slot->representation = {};
          return slot->texture;
        }
      }
      write_slots_.erase(id);
    }

    WriteSlot slot;
    slot.texture               = pool.Acquire(request);
    slot.representation.extent = ImageExtent{request.width, request.height};
    slot.representation.format = request.format;
    auto [it, inserted]        = write_slots_.emplace(id, std::move(slot));
    (void)inserted;
    return it->second.texture;
  }

  /**
   * @brief Bind @p dest to the current texture of @p source without allocating.
   *
   * Used when GeometryResample is identity. Revisions stay independent:
   * publishing @p dest does not replace @p source.
   *
   * @throws std::runtime_error when @p dest equals @p source or @p source has
   *         no current texture.
   */
  auto AliasTextureFrom(TexturePool<Backend>& pool, const GraphValueId& dest,
                        const GraphValueId& source) -> ResourceLease<Backend>& {
    if (dest == source) {
      throw std::runtime_error("GraphImageCache::AliasTextureFrom: dest and source are the same");
    }
    auto* source_lease = Find(source);
    if (source_lease == nullptr || source_lease->Empty()) {
      throw std::runtime_error("GraphImageCache::AliasTextureFrom: source is missing");
    }
    if (FindWrite(dest) != nullptr) {
      write_slots_.erase(dest);
    }

    const auto& source_tex         = source_lease->Texture();
    WriteSlot   slot;
    slot.texture                   = pool.DuplicateLease(source_lease->Handle());
    slot.representation.extent     = ImageExtent{source_tex.Width(), source_tex.Height()};
    slot.representation.format     = source_tex.Format();
    auto [it, inserted]            = write_slots_.emplace(dest, std::move(slot));
    (void)inserted;
    return it->second.texture;
  }

  /**
   * @brief Attach a revision to the unpublished write of @p id.
   *
   * The result is not valid until @ref PublishSuccessfulSubmission.
   *
   * @throws std::runtime_error when @p id has no write slot.
   */
  void RecordUnpublished(const GraphValueId& id, RuntimeRevision revision,
                         const ResultRepresentation& representation, std::uint64_t submission_id,
                         std::uint64_t auxiliary = 0) {
    auto* slot = FindWrite(id);
    if (slot == nullptr) {
      throw std::runtime_error("GraphImageCache::RecordUnpublished: no write slot");
    }
    if (slot->representation.extent != representation.extent ||
        slot->representation.format != representation.format) {
      throw std::runtime_error("GraphImageCache::RecordUnpublished: extent or format mismatch");
    }
    slot->revision       = revision;
    slot->representation = representation;
    slot->has_revision   = true;
    slot->last_writer    = submission_id;
    slot->auxiliary      = auxiliary;
  }

  /**
   * @brief Publish unpublished writes recorded for @p submission_id.
   *
   * Only values allowed by @p persistence become the current published result.
   * Other recorded writes stay unpublished until @ref DiscardUnpublished.
   * @ref ResultPersistenceScope::AllCurrentResults also drops unrecorded slots,
   * matching the previous publish-then-clear behavior. A recorded write whose
   * revision is older than the currently published result is dropped without
   * replacing that result, so a delayed older submission cannot regress Mix.
   */
  void PublishSuccessfulSubmission(std::uint64_t submission_id,
                                   ResultPersistenceScope persistence =
                                       ResultPersistenceScope::AllCurrentResults,
                                   const GraphValueId& sensor_linear = {}) {
    for (auto it = write_slots_.begin(); it != write_slots_.end();) {
      auto&       slot = it->second;
      const auto& id   = it->first;
      if (!slot.has_revision || slot.last_writer != submission_id ||
          !PersistsGraphValue(persistence, id, sensor_linear)) {
        ++it;
        continue;
      }
      if (const auto* published = FindPublished(id);
          published != nullptr && published->revision > slot.revision) {
        it = write_slots_.erase(it);
        continue;
      }
      PublishedResult published;
      published.texture        = std::move(slot.texture);
      published.representation = slot.representation;
      published.revision       = slot.revision;
      published.last_writer    = slot.last_writer;
      published.auxiliary      = slot.auxiliary;
      published_.insert_or_assign(id, std::move(published));
      ++persistent_publishes_;
      it = write_slots_.erase(it);
    }
    if (persistence == ResultPersistenceScope::AllCurrentResults) {
      write_slots_.clear();
    }
  }

  /**
   * @brief Drop unpublished writes without publishing. Previously published results stay.
   */
  void               DiscardUnpublished() { write_slots_.clear(); }

  /**
   * @brief Drop unpublished writes other than @p keep.
   *
   * QualityBase presentation may keep the displayed output until the sink
   * returns it. Geometry and other submission-local writes are released after
   * GPU last-use so they do not shadow Interactive published results.
   */
  void ReleaseUnpublishedExcept(const GraphValueId& keep) {
    for (auto it = write_slots_.begin(); it != write_slots_.end();) {
      if (it->first == keep) {
        ++it;
        continue;
      }
      it = write_slots_.erase(it);
    }
  }

  /**
   * @brief Drop the unpublished write of @p id and return its texture to the pool.
   *
   * Published results are unchanged. No-op when @p id has no write slot.
   * The last reader must already be encoded on the same ordered GPU queue as any
   * subsequent reuse, or completed. This releases a lease, not device memory.
   */
  void ReleaseWrite(const GraphValueId& id) { write_slots_.erase(id); }

  [[nodiscard]] auto UnpublishedWriteCount() const -> std::size_t { return write_slots_.size(); }

  /**
   * @brief Current texture for @p id: this-frame write slot, else the published result.
   */
  [[nodiscard]] auto Find(const GraphValueId& id) -> ResourceLease<Backend>* {
    if (auto* slot = FindWrite(id)) {
      return &slot->texture;
    }
    auto* published = FindPublished(id);
    return published == nullptr ? nullptr : &published->texture;
  }

  [[nodiscard]] auto Find(const GraphValueId& id) const -> const ResourceLease<Backend>* {
    if (const auto* slot = FindWrite(id)) {
      return &slot->texture;
    }
    const auto* published = FindPublished(id);
    return published == nullptr ? nullptr : &published->texture;
  }

  [[nodiscard]] auto Find(const NodeId& producer, const PortId& output_port)
      -> ResourceLease<Backend>* {
    return Find(GraphValueId{producer, output_port});
  }

  [[nodiscard]] auto PublishedCount() const -> std::size_t { return published_.size(); }
  [[nodiscard]] auto UnpublishedCount() const -> std::size_t { return write_slots_.size(); }
  [[nodiscard]] auto ContentHitCount() const -> std::uint64_t { return content_hits_; }
  [[nodiscard]] auto ContentMissCount() const -> std::uint64_t {
    return missing_misses_ + revision_misses_ + representation_misses_ + writer_busy_misses_;
  }
  [[nodiscard]] auto LookupCount() const -> std::uint64_t { return lookups_; }
  [[nodiscard]] auto RevisionMissCount() const -> std::uint64_t { return revision_misses_; }
  [[nodiscard]] auto RepresentationMissCount() const -> std::uint64_t {
    return representation_misses_;
  }
  [[nodiscard]] auto PersistentPublishCount() const -> std::uint64_t {
    return persistent_publishes_;
  }

  [[nodiscard]] auto PublishedRevision(const GraphValueId& id) const -> RuntimeRevision {
    const auto* published = FindPublished(id);
    return published == nullptr ? 0 : published->revision;
  }

  [[nodiscard]] auto PublishedRepresentation(const GraphValueId& id) const -> ResultRepresentation {
    const auto* published = FindPublished(id);
    return published == nullptr ? ResultRepresentation{} : published->representation;
  }

  [[nodiscard]] auto PublishedLastWriter(const GraphValueId& id) const -> std::uint64_t {
    const auto* published = FindPublished(id);
    return published == nullptr ? 0 : published->last_writer;
  }

  /**
   * @brief Return optional caller-owned metadata attached to the current image result.
   *
   * Intended for a canonical source long-edge; it is not a second identity.
   */
  [[nodiscard]] auto PublishedAuxiliary(const GraphValueId& id) const -> std::uint64_t {
    const auto* published = FindPublished(id);
    return published == nullptr ? 0 : published->auxiliary;
  }

  void Clear() {
    write_slots_.clear();
    published_.clear();
    set_aside_.clear();
  }

  /// Result views whose results are kept while another view renders.
  static constexpr std::size_t kMaxSetAsideViews = 3;

  /**
   * @brief Move each published result for which @p is_usable is false to the set of @p view.
   *
   * @p is_usable receives (id, published revision, published representation). The set replaces
   * an earlier set of @p view. When more than @ref kMaxSetAsideViews sets exist, the set that
   * was set aside first is dropped. GPU last-use of the moved results must be complete.
   */
  template <class IsUsable>
  void SetAsideForView(std::uint64_t view, IsUsable&& is_usable) {
    std::map<GraphValueId, PublishedResult> moved;
    for (auto it = published_.begin(); it != published_.end();) {
      if (is_usable(it->first, it->second.revision, it->second.representation)) {
        ++it;
        continue;
      }
      moved.insert_or_assign(it->first, std::move(it->second));
      it = published_.erase(it);
    }
    std::erase_if(set_aside_, [view](const SetAsideView& set) { return set.view == view; });
    if (moved.empty()) {
      return;
    }
    set_aside_.emplace_back();
    set_aside_.back().view    = view;
    set_aside_.back().results = std::move(moved);
    if (set_aside_.size() > kMaxSetAsideViews) {
      set_aside_.pop_front();
    }
  }

  /**
   * @brief Make the results that were set aside for @p view current again.
   *
   * A value that has a published result keeps it. The set of @p view is removed.
   */
  void ReturnFromView(std::uint64_t view) {
    const auto found = std::find_if(set_aside_.begin(), set_aside_.end(),
                                    [view](const SetAsideView& set) { return set.view == view; });
    if (found == set_aside_.end()) {
      return;
    }
    for (auto& [id, result] : found->results) {
      published_.try_emplace(id, std::move(result));
    }
    set_aside_.erase(found);
  }

  /**
   * @brief Drop the results that are set aside and for which @p is_current is false.
   *
   * @p is_current receives (id, revision). A set with no result left is removed.
   */
  template <class IsCurrent>
  void DropStaleSetAside(IsCurrent&& is_current) {
    for (auto& set : set_aside_) {
      std::erase_if(set.results, [&](const auto& entry) {
        return !is_current(entry.first, entry.second.revision);
      });
    }
    std::erase_if(set_aside_, [](const SetAsideView& set) { return set.results.empty(); });
  }

  /// Count of results that are set aside, over all views.
  [[nodiscard]] auto SetAsideCount() const -> std::size_t {
    std::size_t count = 0;
    for (const auto& set : set_aside_) {
      count += set.results.size();
    }
    return count;
  }

  /**
   * @brief Drop a published result. Extra TexturePool leases keep the texture.
   *
   * Unpublished writes are unchanged. No-op when @p id is not published.
   */
  void DropPublished(const GraphValueId& id) { published_.erase(id); }

  /**
   * @brief Drop published results for which @p is_current is false.
   *
   * @p is_current receives (id, published revision, published representation).
   * Extra leases on those textures, including a still-displayed frame, keep the
   * device memory. GPU last-use of dropped results must already be complete.
   */
  template <class IsCurrent>
  void DropStalePublished(IsCurrent&& is_current) {
    for (auto it = published_.begin(); it != published_.end();) {
      if (is_current(it->first, it->second.revision, it->second.representation)) {
        ++it;
        continue;
      }
      it = published_.erase(it);
    }
  }

  [[nodiscard]] auto CurrentValueIds() const -> std::vector<GraphValueId> {
    std::vector<GraphValueId> ids;
    ids.reserve(published_.size());
    for (const auto& [id, entry] : published_) {
      (void)entry;
      ids.push_back(id);
    }
    return ids;
  }

 private:
  struct WriteSlot {
    ResourceLease<Backend> texture;
    ResultRepresentation   representation{};
    RuntimeRevision        revision     = 0;
    std::uint64_t          last_writer  = 0;
    std::uint64_t          auxiliary    = 0;
    bool                   has_revision = false;
  };

  struct PublishedResult {
    ResourceLease<Backend> texture;
    ResultRepresentation   representation{};
    RuntimeRevision        revision    = 0;
    std::uint64_t          last_writer = 0;
    std::uint64_t          auxiliary   = 0;
  };

  static auto WriterBusy(const PublishedResult& entry, std::uint64_t completed_submission) -> bool {
    return entry.last_writer != 0 && entry.last_writer > completed_submission;
  }

  auto FindWrite(const GraphValueId& id) -> WriteSlot* {
    const auto it = write_slots_.find(id);
    return it == write_slots_.end() ? nullptr : &it->second;
  }

  auto FindWrite(const GraphValueId& id) const -> const WriteSlot* {
    const auto it = write_slots_.find(id);
    return it == write_slots_.end() ? nullptr : &it->second;
  }

  auto FindPublished(const GraphValueId& id) -> PublishedResult* {
    const auto it = published_.find(id);
    return it == published_.end() ? nullptr : &it->second;
  }

  auto FindPublished(const GraphValueId& id) const -> const PublishedResult* {
    const auto it = published_.find(id);
    return it == published_.end() ? nullptr : &it->second;
  }

  struct SetAsideView {
    std::uint64_t                           view = 0;
    std::map<GraphValueId, PublishedResult> results;
  };

  std::map<GraphValueId, WriteSlot>       write_slots_;
  std::map<GraphValueId, PublishedResult> published_;
  /// Results of the views that do not render now, oldest set first.
  std::list<SetAsideView>                 set_aside_;
  std::uint64_t                           lookups_               = 0;
  std::uint64_t                           content_hits_          = 0;
  std::uint64_t                           missing_misses_        = 0;
  std::uint64_t                           revision_misses_       = 0;
  std::uint64_t                           representation_misses_ = 0;
  std::uint64_t                           writer_busy_misses_    = 0;
  std::uint64_t                           persistent_publishes_  = 0;
};

}  // namespace alcedo
