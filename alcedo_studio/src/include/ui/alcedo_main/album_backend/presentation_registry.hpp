//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <condition_variable>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <optional>

#include "app/editor_render_intent.hpp"
#include "ui/edit_viewer/frame_sink.hpp"
#include "ui/edit_viewer/frame_sink_tap.hpp"
#include "ui/edit_viewer/mask_coverage_sink.hpp"

namespace alcedo::ui {

/// The lock of a @ref PresentationRegistry, shared with its leases so that a lease may end after
/// the registry.
struct PresentationRegistryLock {
  std::mutex              mutex;
  /// Notified when a lease ends.
  std::condition_variable released;
};

/**
 * @brief The sinks of one presentation target (#1326): where the frames of one photo go.
 *
 * The sinks belong to the owner that registers the target (a viewport item or the headless
 * host) and must stay valid until @ref PresentationRegistry::Unregister of the target returns.
 */
struct PresentationTarget {
  /// The consumer of the frames. A target without it is not registered.
  alcedo::IFrameSink*        frame_sink                = nullptr;
  /// Coverage channel of the whole frame (SM8.5); null when the target shows no coverage.
  alcedo::IMaskCoverageSink* mask_coverage_sink        = nullptr;
  /// Coverage channel of the detail ROI (Mask ranges D10); null when the target shows none.
  alcedo::IMaskCoverageSink* detail_mask_coverage_sink = nullptr;
  /// The sink whose GetViewportRenderRegion gives the render region of a detail frame of the
  /// target. Null reads the region of @ref frame_sink.
  alcedo::IFrameSink*        region_source             = nullptr;
};

/**
 * @brief The sinks of one target, held by one frame, coverage job, or coverage clear.
 *
 * While any copy of a lease lives, @ref PresentationRegistry::Unregister of its target waits, so
 * the work that holds it never presents to a sink whose owner is gone. An empty lease names no
 * target. Copyable; any thread.
 */
class PresentationTargetLease {
 public:
  PresentationTargetLease() = default;

  [[nodiscard]] explicit operator bool() const { return use_ != nullptr; }
  /// The route of the target: it presents to the frame sink of the target, also after a tap moves
  /// to another target, and lets the taps attached to the target observe the frames.
  [[nodiscard]] auto frame_sink() const -> alcedo::IFrameSink*;
  [[nodiscard]] auto mask_coverage_sink() const -> alcedo::IMaskCoverageSink*;
  [[nodiscard]] auto detail_mask_coverage_sink() const -> alcedo::IMaskCoverageSink*;

 private:
  friend class PresentationRegistry;
  struct Use;
  std::shared_ptr<const Use> use_;
};

/**
 * @brief The presentation targets of the editor, keyed by `PresentationSinkId` (#1326).
 *
 * The pipeline end is an addressed output: a frame goes to the one target that the
 * `PresentationSinkId` of its intent names, never to every target. Each target has one route, the
 * frame sink of its leases: the route presents every frame to the frame sink of the target and
 * lets the taps attached to the target when the frame arrives observe it, in the order they were
 * added. Observers such as the scope tap attach to a target with @ref AddTap. A tap that moves to
 * another target observes the frames of that target from then on; a frame that renders while it
 * moves still reaches its own target.
 *
 * The primary target is the one that the editor shows its image in: the bound viewport, or the
 * sink of the headless host. Coverage jobs and clears, which carry no intent, present to it.
 *
 * Registration, taps, and the primary target change on the thread of the owner (the GUI thread);
 * leases are acquired and released on any thread.
 */
class PresentationRegistry {
 public:
  PresentationRegistry();
  /// Calls no tap and no sink: their owners may be gone already.
  ~PresentationRegistry() = default;

  PresentationRegistry(const PresentationRegistry&)                    = delete;
  auto operator=(const PresentationRegistry&) -> PresentationRegistry& = delete;

  /**
   * @brief Register @p target under @p id. A target registered under @p id before is replaced
   *        after its leases end, as by @ref Unregister; its taps move to the new target.
   * @return False, with nothing changed, when @p id is 0 or @p target has no frame sink.
   */
  auto Register(alcedo::PresentationSinkId id, PresentationTarget target) -> bool;
  /**
   * @brief Remove the target @p id: no new lease names it. Then wait until every lease of it
   *        ends, and detach its taps.
   *
   * Like EditorSessionRenderSchedulerPort::Shutdown, a GUI-thread caller keeps delivering events
   * while it waits, because a frame in flight may wait for the scene graph to hand over a present
   * slot. The owner suspends the presentation of a viewport before, so that such a frame fails at
   * once. Unregistering the primary target clears the primary target. No effect for an id that
   * is not registered.
   */
  void Unregister(alcedo::PresentationSinkId id);

  /**
   * @brief Attach @p tap to the target @p id, after its other taps. A tap observes one target:
   *        a tap attached to another target leaves it first. @p tap must stay valid until
   *        @ref RemoveTap, until its target goes, or until the registry is destroyed.
   * @return False, with nothing changed, when @p id is not registered or @p tap is null.
   */
  auto AddTap(alcedo::PresentationSinkId id, alcedo::IFrameSinkTap* tap) -> bool;
  /// Detach @p tap from its target. No effect for an unknown tap.
  void RemoveTap(alcedo::IFrameSinkTap* tap);

  /// Make @p id the primary target; 0 clears it. An id that is not registered clears it too.
  void SetPrimaryTarget(alcedo::PresentationSinkId id);
  [[nodiscard]] auto primary_target() const -> alcedo::PresentationSinkId;

  /// A lease of the target @p id, or an empty lease when @p id is not registered.
  [[nodiscard]] auto Acquire(alcedo::PresentationSinkId id) const -> PresentationTargetLease;
  /// @ref Acquire of the primary target.
  [[nodiscard]] auto AcquirePrimary() const -> PresentationTargetLease;

  [[nodiscard]] auto Contains(alcedo::PresentationSinkId id) const -> bool;
  /// The route of @p id without a lease, or null. For a caller that reads the target and
  /// presents nothing, on the thread that owns the registration.
  [[nodiscard]] auto FrameSink(alcedo::PresentationSinkId id) const -> alcedo::IFrameSink*;
  /// The frame sink that @p id registered, without its route, or null. For a caller that reads
  /// the state of that sink itself, such as the source size of a headless sink.
  [[nodiscard]] auto TargetFrameSink(alcedo::PresentationSinkId id) const -> alcedo::IFrameSink*;
  /// The render region of a detail frame of @p id from its region source, or nullopt when @p id
  /// is not registered or the source has no region.
  [[nodiscard]] auto ViewportRenderRegion(alcedo::PresentationSinkId id) const
      -> std::optional<alcedo::ViewportRenderRegion>;

 private:
  class Route;

  struct Entry {
    PresentationTarget           target;
    /// The frame sink of the leases of the target; it holds the taps of the target.
    std::shared_ptr<Route>       route;
    /// Shared with the leases of the target, which count their uses in it.
    std::shared_ptr<std::size_t> in_flight;
  };

  /// True when @p tap is attached to a target. Caller holds the mutex.
  [[nodiscard]] auto TapAttachedLocked(const alcedo::IFrameSinkTap* tap) const -> bool;
  /// Wait until the uses counted in @p in_flight end; see @ref Unregister.
  void WaitForLeases(const std::shared_ptr<std::size_t>& in_flight) const;

  std::shared_ptr<PresentationRegistryLock>   shared_;
  std::map<alcedo::PresentationSinkId, Entry> entries_;
  alcedo::PresentationSinkId                  primary_target_ = 0;
};

}  // namespace alcedo::ui
