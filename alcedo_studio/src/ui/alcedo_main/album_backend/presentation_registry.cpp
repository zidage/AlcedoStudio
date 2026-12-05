//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/presentation_registry.hpp"

#include <QCoreApplication>
#include <QEventLoop>
#include <QThread>
#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

namespace alcedo::ui {

/**
 * @brief The frame sink of the leases of one target: the frame sink of the target, observed by
 *        the taps attached to the target.
 *
 * Every call goes to the frame sink of the target, so a frame reaches the target that its work
 * acquired, also when a tap moves to another target meanwhile (#1326 step 3: the scope tap moves
 * to side B while the first frame of a comparison renders). The taps are read when a call
 * arrives, under the lock of the registry, and called outside it.
 */
class PresentationRegistry::Route final : public alcedo::IFrameSink {
 public:
  Route(std::shared_ptr<PresentationRegistryLock> shared_state, alcedo::IFrameSink* target_sink)
      : shared_(std::move(shared_state)), target_(target_sink) {}

  void EnsureSize(int width, int height) override { target_->EnsureSize(width, height); }
  auto MapResourceForWrite(alcedo::FrameMemoryDomain preferred_domain)
      -> alcedo::FrameWriteMapping override {
    return target_->MapResourceForWrite(preferred_domain);
  }
  void UnmapResource() override { target_->UnmapResource(); }
  void NotifyFrameReady(const alcedo::FrameCompletionSubmission& submission) override {
    target_->NotifyFrameReady(submission);
  }
  void BindFrameSubmission(const alcedo::FrameCompletionSubmission& submission) override {
    for (auto* tap : TapsNow()) {
      tap->ObserveFrameSubmission(submission);
    }
    target_->BindFrameSubmission(submission);
  }
  void SubmitHostFrame(const alcedo::ViewerFrame& frame) override {
    target_->SubmitHostFrame(frame);
  }
#ifdef HAVE_METAL
  void SubmitMetalFrame(const alcedo::ViewerMetalFrame& frame) override {
    target_->SubmitMetalFrame(frame);
  }
#endif
  void SubmitFinalDisplayFrame(const alcedo::FinalDisplayFrameView& frame) override {
    target_->SubmitFinalDisplayFrame(frame);
    for (auto* tap : TapsNow()) {
      tap->ObserveFinalDisplayFrame(frame);
    }
  }
  [[nodiscard]] auto GetWidth() const -> int override { return target_->GetWidth(); }
  [[nodiscard]] auto GetHeight() const -> int override { return target_->GetHeight(); }
  [[nodiscard]] auto GetViewportRenderRegion() const
      -> std::optional<alcedo::ViewportRenderRegion> override {
    return target_->GetViewportRenderRegion();
  }

  /// The taps attached to the target, in the order they were added. Caller holds the lock.
  std::vector<alcedo::IFrameSinkTap*> taps;

 private:
  [[nodiscard]] auto TapsNow() const -> std::vector<alcedo::IFrameSinkTap*> {
    std::scoped_lock lock(shared_->mutex);
    return taps;
  }

  std::shared_ptr<PresentationRegistryLock> shared_;
  alcedo::IFrameSink*                       target_ = nullptr;
};

struct PresentationTargetLease::Use {
  Use(std::shared_ptr<PresentationRegistryLock> shared_state,
      std::shared_ptr<std::size_t> in_flight_count, std::shared_ptr<alcedo::IFrameSink> frame,
      alcedo::IMaskCoverageSink* coverage, alcedo::IMaskCoverageSink* detail_coverage)
      : shared(std::move(shared_state)),
        in_flight(std::move(in_flight_count)),
        frame_sink(std::move(frame)),
        mask_coverage_sink(coverage),
        detail_mask_coverage_sink(detail_coverage) {}

  ~Use() {
    {
      std::scoped_lock lock(shared->mutex);
      --*in_flight;
    }
    shared->released.notify_all();
  }

  Use(const Use&)                                                         = delete;
  auto                                      operator=(const Use&) -> Use& = delete;

  std::shared_ptr<PresentationRegistryLock> shared;
  std::shared_ptr<std::size_t>              in_flight;
  /// The route of the target.
  std::shared_ptr<alcedo::IFrameSink>       frame_sink;
  alcedo::IMaskCoverageSink*                mask_coverage_sink        = nullptr;
  alcedo::IMaskCoverageSink*                detail_mask_coverage_sink = nullptr;
};

auto PresentationTargetLease::frame_sink() const -> alcedo::IFrameSink* {
  return use_ ? use_->frame_sink.get() : nullptr;
}

auto PresentationTargetLease::mask_coverage_sink() const -> alcedo::IMaskCoverageSink* {
  return use_ ? use_->mask_coverage_sink : nullptr;
}

auto PresentationTargetLease::detail_mask_coverage_sink() const -> alcedo::IMaskCoverageSink* {
  return use_ ? use_->detail_mask_coverage_sink : nullptr;
}

PresentationRegistry::PresentationRegistry()
    : shared_(std::make_shared<PresentationRegistryLock>()) {}

auto PresentationRegistry::Register(alcedo::PresentationSinkId id, PresentationTarget target)
    -> bool {
  if (id == 0 || target.frame_sink == nullptr) {
    return false;
  }
  std::vector<alcedo::IFrameSinkTap*> taps;
  bool                                replaced    = false;
  bool                                was_primary = false;
  {
    std::scoped_lock lock(shared_->mutex);
    if (const auto found = entries_.find(id); found != entries_.end()) {
      taps        = found->second.route->taps;
      replaced    = true;
      was_primary = primary_target_ == id;
    }
  }
  if (replaced) {
    Unregister(id);
  }
  std::scoped_lock lock(shared_->mutex);
  Entry            entry;
  entry.target    = target;
  entry.route     = std::make_shared<Route>(shared_, target.frame_sink);
  entry.in_flight = std::make_shared<std::size_t>(0);
  // A tap that another target took while the old target drained stays with that target.
  std::erase_if(taps, [this](const alcedo::IFrameSinkTap* tap) { return TapAttachedLocked(tap); });
  entry.route->taps = std::move(taps);
  entries_.insert_or_assign(id, std::move(entry));
  if (was_primary && primary_target_ == 0) {
    primary_target_ = id;
  }
  return true;
}

void PresentationRegistry::Unregister(alcedo::PresentationSinkId id) {
  Entry removed;
  {
    std::scoped_lock lock(shared_->mutex);
    const auto       found = entries_.find(id);
    if (found == entries_.end()) {
      return;
    }
    removed = std::move(found->second);
    entries_.erase(found);
    if (primary_target_ == id) {
      primary_target_ = 0;
    }
  }
  // The frame or coverage work in flight still presents to the target, and its taps observe it.
  WaitForLeases(removed.in_flight);
  std::scoped_lock lock(shared_->mutex);
  removed.route->taps.clear();
}

auto PresentationRegistry::AddTap(alcedo::PresentationSinkId id, alcedo::IFrameSinkTap* tap)
    -> bool {
  if (tap == nullptr) {
    return false;
  }
  std::scoped_lock lock(shared_->mutex);
  const auto       target = entries_.find(id);
  if (target == entries_.end()) {
    return false;
  }
  for (auto& [other_id, other] : entries_) {
    auto&      other_taps = other.route->taps;
    const auto position   = std::find(other_taps.begin(), other_taps.end(), tap);
    if (position == other_taps.end()) {
      continue;
    }
    if (other_id == id) {
      return true;
    }
    other_taps.erase(position);
  }
  target->second.route->taps.push_back(tap);
  return true;
}

void PresentationRegistry::RemoveTap(alcedo::IFrameSinkTap* tap) {
  if (tap == nullptr) {
    return;
  }
  std::scoped_lock lock(shared_->mutex);
  for (auto& [id, entry] : entries_) {
    std::erase(entry.route->taps, tap);
  }
}

void PresentationRegistry::SetPrimaryTarget(alcedo::PresentationSinkId id) {
  std::scoped_lock lock(shared_->mutex);
  primary_target_ = entries_.contains(id) ? id : 0;
}

auto PresentationRegistry::primary_target() const -> alcedo::PresentationSinkId {
  std::scoped_lock lock(shared_->mutex);
  return primary_target_;
}

auto PresentationRegistry::Acquire(alcedo::PresentationSinkId id) const -> PresentationTargetLease {
  std::scoped_lock lock(shared_->mutex);
  const auto       found = entries_.find(id);
  if (found == entries_.end()) {
    return {};
  }
  const auto& entry = found->second;
  ++*entry.in_flight;
  PresentationTargetLease lease;
  lease.use_ = std::make_shared<const PresentationTargetLease::Use>(
      shared_, entry.in_flight, entry.route, entry.target.mask_coverage_sink,
      entry.target.detail_mask_coverage_sink);
  return lease;
}

auto PresentationRegistry::AcquirePrimary() const -> PresentationTargetLease {
  alcedo::PresentationSinkId id = 0;
  {
    std::scoped_lock lock(shared_->mutex);
    id = primary_target_;
  }
  return Acquire(id);
}

auto PresentationRegistry::Contains(alcedo::PresentationSinkId id) const -> bool {
  std::scoped_lock lock(shared_->mutex);
  return entries_.contains(id);
}

auto PresentationRegistry::FrameSink(alcedo::PresentationSinkId id) const -> alcedo::IFrameSink* {
  std::scoped_lock lock(shared_->mutex);
  const auto       found = entries_.find(id);
  return found == entries_.end() ? nullptr : found->second.route.get();
}

auto PresentationRegistry::TargetFrameSink(alcedo::PresentationSinkId id) const
    -> alcedo::IFrameSink* {
  std::scoped_lock lock(shared_->mutex);
  const auto       found = entries_.find(id);
  return found == entries_.end() ? nullptr : found->second.target.frame_sink;
}

auto PresentationRegistry::ViewportRenderRegion(alcedo::PresentationSinkId id) const
    -> std::optional<alcedo::ViewportRenderRegion> {
  std::scoped_lock lock(shared_->mutex);
  const auto       found = entries_.find(id);
  if (found == entries_.end()) {
    return std::nullopt;
  }
  const auto& target = found->second.target;
  auto*       source = target.region_source != nullptr ? target.region_source : target.frame_sink;
  return source->GetViewportRenderRegion();
}

auto PresentationRegistry::TapAttachedLocked(const alcedo::IFrameSinkTap* tap) const -> bool {
  return std::any_of(entries_.begin(), entries_.end(), [tap](const auto& entry) {
    const auto& taps = entry.second.route->taps;
    return std::find(taps.begin(), taps.end(), tap) != taps.end();
  });
}

void PresentationRegistry::WaitForLeases(const std::shared_ptr<std::size_t>& in_flight) const {
  const auto drained = [&in_flight] { return *in_flight == 0; };
  for (;;) {
    {
      std::unique_lock lock(shared_->mutex);
      if (drained()) {
        return;
      }
      shared_->released.wait_for(lock, std::chrono::milliseconds(16), drained);
      if (drained()) {
        return;
      }
    }
    if (QCoreApplication::instance() != nullptr &&
        QThread::currentThread() == QCoreApplication::instance()->thread()) {
      QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 16);
    }
  }
}

}  // namespace alcedo::ui
