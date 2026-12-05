//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/editor_scope_controller.hpp"

#include <QMetaObject>
#include <QThreadPool>
#include <algorithm>
#include <utility>

namespace alcedo::ui {
namespace {

constexpr auto kHistogramScopeMask = static_cast<uint32_t>(alcedo::ScopeType::Histogram);
constexpr auto kWaveformScopeMask  = static_cast<uint32_t>(alcedo::ScopeType::Waveform);
constexpr auto kOverviewScopeMask  = static_cast<uint32_t>(alcedo::ScopeType::Overview);
constexpr auto kParadeScopeMask    = static_cast<uint32_t>(alcedo::ScopeType::RgbParade);
constexpr auto kVectorscopeMask    = static_cast<uint32_t>(alcedo::ScopeType::Vectorscope);

/// Whether @p snapshot holds a plot or the Overview.
auto           HasAnyPlot(const alcedo::ScopeRenderSnapshot& snapshot) -> bool {
  return snapshot.histogram.valid || snapshot.waveform.valid || snapshot.overview.valid ||
         snapshot.parade.valid || snapshot.vectorscope.valid;
}

/// The request of a slot tap. Scope is secondary UI: keep it bounded and submit it away from the
/// display render deadline; only the plots of the mask are calculated.
auto DefaultScopeRequest(std::uint32_t enabled_mask) -> alcedo::ScopeRequest {
  alcedo::ScopeRequest request;
  request.enabled_mask     = enabled_mask;
  request.waveform_width   = 320;
  request.waveform_height  = 160;
  request.parade_width     = 360;
  request.parade_height    = 160;
  // The Vectorscope well is at most about 100 px square; 256 cells keep 128 at a gain of 2.
  request.vectorscope_size = 256;
  request.target_fps       = 15;
  return request;
}

const alcedo::ScopeRenderSnapshot kEmptySnapshot{};

}  // namespace

EditorScopeController::EditorScopeController(QObject* parent)
    : EditorScopeController(alcedo::CreateDefaultScopeAnalyzer(), parent) {}

EditorScopeController::EditorScopeController(std::shared_ptr<alcedo::IScopeAnalyzer> analyzer,
                                             QObject*                                parent)
    : EditorScopeController(std::move(analyzer), alcedo::CreateDefaultScopeAnalyzer(), parent) {}

EditorScopeController::EditorScopeController(
    std::shared_ptr<alcedo::IScopeAnalyzer> primary_analyzer,
    std::shared_ptr<alcedo::IScopeAnalyzer> comparison_analyzer, QObject* parent)
    : QObject(parent), poll_timer_(this) {
  taps_[kPrimarySlot].analyzer =
      primary_analyzer ? std::move(primary_analyzer) : alcedo::CreateDefaultScopeAnalyzer();
  taps_[kComparisonSlot].analyzer =
      comparison_analyzer ? std::move(comparison_analyzer) : alcedo::CreateDefaultScopeAnalyzer();
  for (int slot = 0; slot < kSlotCount; ++slot) {
    SlotTap& tap  = taps_[static_cast<std::size_t>(slot)];
    // The editor session replaces these masks with the ones of the Inspect cards. Side B
    // computes nothing until a card follows it.
    tap.request   = DefaultScopeRequest(slot == kPrimarySlot ? kHistogramScopeMask : 0U);
    tap.frame_tap = std::make_unique<alcedo::FinalDisplayFrameTapSink>(nullptr, tap.analyzer);
    tap.frame_tap->SetScopeAnalysisDeferred(true);
    tap.frame_tap->SetScopeRequest(tap.request);
  }
  poll_timer_.setInterval(1000 / std::max(1, taps_[kPrimarySlot].request.target_fps));
  poll_timer_.setTimerType(Qt::PreciseTimer);
  connect(&poll_timer_, &QTimer::timeout, this, &EditorScopeController::pollSnapshot);
  // One worker for both slots: the analyses of A and B never overlap.
  scope_pool_.setMaxThreadCount(1);
}

EditorScopeController::~EditorScopeController() { Shutdown(); }

void EditorScopeController::Shutdown() {
  // Stop launching new refresh work, drop queued tasks, and block until the
  // in-flight analysis finishes. The session calls this before releasing the
  // render pipeline so a scope worker never outlives the pipeline stream or
  // scratch buffers it would otherwise still reference.
  // Polling resumes when the session sets the next image identity.
  poll_timer_.stop();
  scope_pool_.clear();
  scope_pool_.waitForDone();
  // clear() can drop a queued refresh task before the task resets the in-flight
  // flag. Later refreshes use a new flag that no dropped task holds.
  for (SlotTap& tap : taps_) {
    tap.refresh_in_flight = std::make_shared<std::atomic_bool>(false);
  }
  // clear() can also drop the release of side B's analyzer; no worker runs now.
  SlotTap& comparison = taps_[kComparisonSlot];
  if (comparison.request.enabled_mask == 0U && comparison.analyzer) {
    try {
      comparison.analyzer->ReleaseResources();
    } catch (...) {
    }
  }
}

void EditorScopeController::set_visual_active(bool active) {
  if (visual_active_ == active) {
    return;
  }
  visual_active_ = active;
  for (SlotTap& tap : taps_) {
    tap.last_scheduled_display_generation = 0;
    tap.last_scheduled_frame_id           = 0;
  }
  updatePolling();
  emit VisualActiveChanged();
}

void EditorScopeController::updatePolling() {
  // visual_active_ is the card area's value; only the card area writes it. A slot polls while
  // the card area is shown, the session has an image, and an expanded card shows a plot of it.
  bool any_polling = false;
  for (SlotTap& tap : taps_) {
    const bool polling = visual_active_ && image_identity_ != 0 && tap.request.enabled_mask != 0U;
    tap.frame_tap->SetScopeActive(polling);
    any_polling = any_polling || polling;
  }
  if (!any_polling) {
    poll_timer_.stop();
  } else if (!poll_timer_.isActive()) {
    poll_timer_.start();
  }
}

auto EditorScopeController::scope_mask(int slot) const -> uint {
  return IsValidSlot(slot) ? taps_[static_cast<std::size_t>(slot)].request.enabled_mask : 0U;
}

void EditorScopeController::SetScopeMask(uint mask, int slot) {
  if (!IsValidSlot(slot)) {
    return;
  }
  SlotTap&   tap       = taps_[static_cast<std::size_t>(slot)];
  const auto next_mask = static_cast<std::uint32_t>(mask);
  if (tap.request.enabled_mask == next_mask) {
    return;
  }
  const std::uint32_t removed = tap.request.enabled_mask & ~next_mask;
  const std::uint32_t added   = next_mask & ~tap.request.enabled_mask;
  tap.request.enabled_mask    = next_mask;
  // An analysis of the previous mask that is still in flight is not published.
  ++tap.request_revision;
  tap.frame_tap->SetScopeRequest(tap.request);
  if ((removed & kHistogramScopeMask) != 0U) {
    tap.snapshot.histogram = {};
  }
  if ((removed & kWaveformScopeMask) != 0U) {
    tap.snapshot.waveform = {};
  }
  if ((removed & kOverviewScopeMask) != 0U) {
    tap.snapshot.overview = {};
  }
  if ((removed & kParadeScopeMask) != 0U) {
    tap.snapshot.parade = {};
  }
  if ((removed & kVectorscopeMask) != 0U) {
    tap.snapshot.vectorscope = {};
  }
  // Submit the staged frame again with the new mask at the next poll.
  tap.last_scheduled_display_generation = 0;
  tap.last_scheduled_frame_id           = 0;
  updatePolling();
  if (slot == kComparisonSlot && next_mask == 0U) {
    // No card follows side B: free the device memory of its analyzer (#1379 step 5). The task
    // runs on the scope worker after any analysis of B in flight. A frame that the tap staged
    // before the release is rejected by the analyzer at its next submission.
    const auto analyzer = tap.analyzer;
    scope_pool_.start([analyzer]() {
      try {
        analyzer->ReleaseResources();
      } catch (...) {
      }
    });
  }
  emit ScopeMaskChanged();
  if (removed != 0U) {
    emit SlotSnapshotChanged(slot);
    emit SnapshotChanged();
  }
  if (added != 0U) {
    emit FrameRequested();
  }
}

auto EditorScopeController::has_plot(alcedo::ScopeType type, int slot) const -> bool {
  if (!IsValidSlot(slot)) {
    return false;
  }
  const SlotTap& tap = taps_[static_cast<std::size_t>(slot)];
  if (tap.snapshot.generation == 0 ||
      (tap.request.enabled_mask & static_cast<std::uint32_t>(type)) == 0U) {
    return false;
  }
  switch (type) {
    case alcedo::ScopeType::Histogram:
      return tap.snapshot.histogram.valid;
    case alcedo::ScopeType::Waveform:
      return tap.snapshot.waveform.valid;
    case alcedo::ScopeType::Overview:
      return tap.snapshot.overview.valid;
    case alcedo::ScopeType::RgbParade:
      return tap.snapshot.parade.valid;
    case alcedo::ScopeType::Vectorscope:
      return tap.snapshot.vectorscope.valid;
    default:
      return false;
  }
}

auto EditorScopeController::has_snapshot() const -> bool {
  for (int slot = 0; slot < kSlotCount; ++slot) {
    for (const auto type :
         {alcedo::ScopeType::Histogram, alcedo::ScopeType::Waveform, alcedo::ScopeType::Overview,
          alcedo::ScopeType::RgbParade, alcedo::ScopeType::Vectorscope}) {
      if (has_plot(type, slot)) {
        return true;
      }
    }
  }
  return false;
}

auto EditorScopeController::supported_scope_mask() const -> std::uint32_t {
  const auto& analyzer = taps_[kPrimarySlot].analyzer;
  return analyzer ? analyzer->SupportedScopeMask() : 0U;
}

void EditorScopeController::SetDownstreamSink(alcedo::IFrameSink* sink) {
  taps_[kPrimarySlot].frame_tap->SetDownstreamSink(sink);
}

auto EditorScopeController::frame_sink() const -> alcedo::IFrameSink* {
  return taps_[kPrimarySlot].frame_tap.get();
}

auto EditorScopeController::frame_tap(int slot) const -> alcedo::IFrameSinkTap* {
  return IsValidSlot(slot) ? taps_[static_cast<std::size_t>(slot)].frame_tap.get() : nullptr;
}

void EditorScopeController::SetImageIdentity(qulonglong image_identity,
                                             qulonglong session_epoch) {
  const auto next_identity   = static_cast<std::uint64_t>(image_identity);
  const auto next_generation = static_cast<std::uint64_t>(session_epoch);
  if (image_identity_ == next_identity && session_epoch_ == next_generation) {
    return;
  }
  image_identity_ = next_identity;
  session_epoch_  = next_generation;
  // Side B is a document of the same image session (#1326): both taps take the identity.
  for (SlotTap& tap : taps_) {
    tap.frame_tap->SetFrameIdentity(image_identity_, session_epoch_);
  }
  updatePolling();
  clearSnapshots();
}

auto EditorScopeController::snapshot(int slot) const -> alcedo::ScopeRenderSnapshot {
  return snapshot_view(slot);
}

auto EditorScopeController::snapshot_view(int slot) const -> const alcedo::ScopeRenderSnapshot& {
  return IsValidSlot(slot) ? taps_[static_cast<std::size_t>(slot)].snapshot : kEmptySnapshot;
}

bool EditorScopeController::refreshSnapshot() {
  if (!visual_active_) {
    return false;
  }
  bool published = false;
  for (int slot = 0; slot < kSlotCount; ++slot) {
    SlotTap& tap = taps_[static_cast<std::size_t>(slot)];
    if (!tap.analyzer || tap.request.enabled_mask == 0U) {
      continue;
    }
    (void)tap.frame_tap->SubmitCurrentDisplayFrameToScope();
    published = refreshSnapshotNow(slot) || published;
  }
  return published;
}

auto EditorScopeController::refreshSnapshotNow(int slot) -> bool {
  SlotTap& tap = taps_[static_cast<std::size_t>(slot)];
  if (!visual_active_ || !tap.analyzer) {
    return false;
  }

  const auto output = tap.analyzer->GetLatestOutput();
  if (output.generation == 0 ||
      (image_identity_ != 0 && output.image_identity != image_identity_) ||
      (session_epoch_ != 0 && output.session_epoch != session_epoch_)) {
    return false;
  }

  auto next_snapshot = alcedo::ReadScopeRenderSnapshot(output);
  if (!HasAnyPlot(next_snapshot)) {
    return false;
  }
  return publishSnapshot(slot, std::move(next_snapshot), image_identity_, session_epoch_,
                         tap.request_revision);
}

void EditorScopeController::pollSnapshot() {
  for (int slot = 0; slot < kSlotCount; ++slot) {
    if (taps_[static_cast<std::size_t>(slot)].request.enabled_mask != 0U) {
      scheduleSnapshotRefresh(slot);
    }
  }
}

void EditorScopeController::scheduleSnapshotRefresh(int slot) {
  SlotTap& tap = taps_[static_cast<std::size_t>(slot)];
  if (!visual_active_ || !tap.analyzer || tap.refresh_in_flight->exchange(true)) {
    return;
  }

  const auto scope_frame = tap.frame_tap->GetCurrentScopeFrameView();
  if (!scope_frame) {
    tap.refresh_in_flight->store(false);
    return;
  }

  const auto expected_image_identity   = image_identity_;
  const auto expected_session_epoch    = session_epoch_;
  const auto expected_request_revision = tap.request_revision;
  const auto request                   = tap.request;
  const bool submit_new_frame =
      scope_frame.display_generation != tap.last_scheduled_display_generation ||
      scope_frame.frame_id != tap.last_scheduled_frame_id;
  tap.last_scheduled_display_generation             = scope_frame.display_generation;
  tap.last_scheduled_frame_id                       = scope_frame.frame_id;

  const auto                      analyzer          = tap.analyzer;
  const auto                      refresh_in_flight = tap.refresh_in_flight;
  QPointer<EditorScopeController> receiver(this);
  scope_pool_.start([slot, analyzer, scope_frame, request, submit_new_frame,
                     expected_image_identity, expected_session_epoch, expected_request_revision,
                     refresh_in_flight, receiver]() {
    alcedo::ScopeRenderSnapshot next_snapshot;
    try {
      // Collect the latest completed output for the current image first; the
      // frame submitted below completes on a later tick, so a tick that only
      // submits must not drop an already-finished result.
      const auto output = analyzer->GetLatestOutput();
      if (output.generation != 0) {
        next_snapshot = alcedo::ReadScopeRenderSnapshot(output);
      }
      if (submit_new_frame) {
        analyzer->SubmitFrame(scope_frame, request);
      }
    } catch (...) {
      next_snapshot = {};
    }

    if (!receiver) {
      refresh_in_flight->store(false);
      return;
    }
    const bool queued = QMetaObject::invokeMethod(
        receiver.data(),
        [slot, receiver, next_snapshot = std::move(next_snapshot), expected_image_identity,
         expected_session_epoch, expected_request_revision, refresh_in_flight]() mutable {
          refresh_in_flight->store(false);
          if (!receiver || next_snapshot.generation == 0) {
            return;
          }
          (void)receiver->publishSnapshot(slot, std::move(next_snapshot), expected_image_identity,
                                          expected_session_epoch, expected_request_revision);
        },
        Qt::QueuedConnection);
    if (!queued) {
      refresh_in_flight->store(false);
    }
  });
}

auto EditorScopeController::publishSnapshot(int slot, alcedo::ScopeRenderSnapshot next_snapshot,
                                            std::uint64_t expected_image_identity,
                                            std::uint64_t expected_session_epoch,
                                            std::uint64_t expected_request_revision) -> bool {
  if (!IsValidSlot(slot)) {
    return false;
  }
  SlotTap& tap = taps_[static_cast<std::size_t>(slot)];
  if (!visual_active_ || expected_request_revision != tap.request_revision ||
      expected_image_identity != image_identity_ || expected_session_epoch != session_epoch_) {
    return false;
  }
  if (next_snapshot.generation == 0 ||
      (next_snapshot.image_identity != 0 && next_snapshot.image_identity != image_identity_) ||
      (next_snapshot.session_epoch != 0 &&
       next_snapshot.session_epoch != session_epoch_)) {
    return false;
  }
  if (!HasAnyPlot(next_snapshot)) {
    return false;
  }
  // Publish the latest completed analysis of the current image. During
  // continuous dragging the render display_generation keeps advancing; accept
  // a completed output whose display_generation may lag the newest frame
  // rather than dropping every result that isn't the very latest render.
  if (next_snapshot.generation == tap.snapshot.generation &&
      next_snapshot.image_identity == tap.snapshot.image_identity &&
      next_snapshot.session_epoch == tap.snapshot.session_epoch &&
      next_snapshot.display_generation == tap.snapshot.display_generation) {
    return false;
  }

  tap.snapshot = std::move(next_snapshot);
  emit SlotSnapshotChanged(slot);
  emit SnapshotChanged();
  return true;
}

void EditorScopeController::clearSnapshots() {
  for (SlotTap& tap : taps_) {
    tap.snapshot                          = {};
    tap.last_scheduled_display_generation = 0;
    tap.last_scheduled_frame_id           = 0;
  }
  for (int slot = 0; slot < kSlotCount; ++slot) {
    emit SlotSnapshotChanged(slot);
  }
  emit SnapshotChanged();
}

}  // namespace alcedo::ui
