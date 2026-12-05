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

namespace alcedo::ui {

struct PresentationTargetLease::Use {
  Use(std::shared_ptr<PresentationRegistryLock> shared_state,
      std::shared_ptr<std::size_t> in_flight_count, alcedo::IFrameSink* frame,
      alcedo::IMaskCoverageSink* coverage, alcedo::IMaskCoverageSink* detail_coverage)
      : shared(std::move(shared_state)),
        in_flight(std::move(in_flight_count)),
        frame_sink(frame),
        mask_coverage_sink(coverage),
        detail_mask_coverage_sink(detail_coverage) {}

  ~Use() {
    {
      std::scoped_lock lock(shared->mutex);
      --*in_flight;
    }
    shared->released.notify_all();
  }

  Use(const Use&)                    = delete;
  auto operator=(const Use&) -> Use& = delete;

  std::shared_ptr<PresentationRegistryLock> shared;
  std::shared_ptr<std::size_t>              in_flight;
  alcedo::IFrameSink*                       frame_sink                = nullptr;
  alcedo::IMaskCoverageSink*                mask_coverage_sink        = nullptr;
  alcedo::IMaskCoverageSink*                detail_mask_coverage_sink = nullptr;
};

auto PresentationTargetLease::frame_sink() const -> alcedo::IFrameSink* {
  return use_ ? use_->frame_sink : nullptr;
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
      taps        = found->second.taps;
      replaced    = true;
      was_primary = primary_target_ == id;
    }
  }
  if (replaced) {
    Unregister(id);
  }
  std::scoped_lock lock(shared_->mutex);
  Entry entry;
  entry.target    = target;
  entry.taps      = std::move(taps);
  entry.in_flight = std::make_shared<std::size_t>(0);
  // A tap that another target took while the old target drained stays with that target.
  std::erase_if(entry.taps, [this](alcedo::IFrameSinkTap* tap) {
    return std::any_of(entries_.begin(), entries_.end(), [tap](const auto& other) {
      return std::find(other.second.taps.begin(), other.second.taps.end(), tap) !=
             other.second.taps.end();
    });
  });
  LinkChainLocked(entry);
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
    const auto found = entries_.find(id);
    if (found == entries_.end()) {
      return;
    }
    removed = std::move(found->second);
    entries_.erase(found);
    if (primary_target_ == id) {
      primary_target_ = 0;
    }
  }
  // The frame or coverage work in flight still presents through the chain of the target.
  WaitForLeases(removed.in_flight);
  std::scoped_lock lock(shared_->mutex);
  for (auto* tap : removed.taps) {
    const bool attached_elsewhere =
        std::any_of(entries_.begin(), entries_.end(), [tap](const auto& other) {
          return std::find(other.second.taps.begin(), other.second.taps.end(), tap) !=
                 other.second.taps.end();
        });
    if (!attached_elsewhere) {
      tap->SetDownstreamSink(nullptr);
    }
  }
}

auto PresentationRegistry::AddTap(alcedo::PresentationSinkId id, alcedo::IFrameSinkTap* tap)
    -> bool {
  if (tap == nullptr) {
    return false;
  }
  std::scoped_lock lock(shared_->mutex);
  const auto target = entries_.find(id);
  if (target == entries_.end()) {
    return false;
  }
  for (auto& [other_id, other] : entries_) {
    const auto position = std::find(other.taps.begin(), other.taps.end(), tap);
    if (position == other.taps.end()) {
      continue;
    }
    if (other_id == id) {
      return true;
    }
    other.taps.erase(position);
    LinkChainLocked(other);
  }
  target->second.taps.push_back(tap);
  LinkChainLocked(target->second);
  return true;
}

void PresentationRegistry::RemoveTap(alcedo::IFrameSinkTap* tap) {
  if (tap == nullptr) {
    return;
  }
  std::scoped_lock lock(shared_->mutex);
  for (auto& [id, entry] : entries_) {
    const auto position = std::find(entry.taps.begin(), entry.taps.end(), tap);
    if (position == entry.taps.end()) {
      continue;
    }
    entry.taps.erase(position);
    LinkChainLocked(entry);
  }
  tap->SetDownstreamSink(nullptr);
}

void PresentationRegistry::SetPrimaryTarget(alcedo::PresentationSinkId id) {
  std::scoped_lock lock(shared_->mutex);
  primary_target_ = entries_.contains(id) ? id : 0;
}

auto PresentationRegistry::primary_target() const -> alcedo::PresentationSinkId {
  std::scoped_lock lock(shared_->mutex);
  return primary_target_;
}

auto PresentationRegistry::Acquire(alcedo::PresentationSinkId id) const
    -> PresentationTargetLease {
  std::scoped_lock lock(shared_->mutex);
  const auto       found = entries_.find(id);
  if (found == entries_.end()) {
    return {};
  }
  const auto& entry = found->second;
  ++*entry.in_flight;
  PresentationTargetLease lease;
  lease.use_ = std::make_shared<const PresentationTargetLease::Use>(
      shared_, entry.in_flight, ChainHeadLocked(entry), entry.target.mask_coverage_sink,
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
  return found == entries_.end() ? nullptr : ChainHeadLocked(found->second);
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

void PresentationRegistry::LinkChainLocked(const Entry& entry) {
  for (std::size_t index = 0; index < entry.taps.size(); ++index) {
    entry.taps[index]->SetDownstreamSink(index + 1 < entry.taps.size()
                                             ? static_cast<alcedo::IFrameSink*>(entry.taps[index + 1])
                                             : entry.target.frame_sink);
  }
}

auto PresentationRegistry::ChainHeadLocked(const Entry& entry) -> alcedo::IFrameSink* {
  return entry.taps.empty() ? entry.target.frame_sink : entry.taps.front();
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
