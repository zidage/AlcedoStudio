//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/editor_scope_controller.hpp"

#include <QMetaObject>
#include <QThreadPool>
#include <algorithm>
#include <utility>

namespace altraw::ui {
namespace {

constexpr auto kHistogramScopeMask = static_cast<uint32_t>(altraw::ScopeType::Histogram);
constexpr auto kWaveformScopeMask  = static_cast<uint32_t>(altraw::ScopeType::Waveform);
constexpr auto kOverviewScopeMask  = static_cast<uint32_t>(altraw::ScopeType::Overview);
constexpr auto kParadeScopeMask    = static_cast<uint32_t>(altraw::ScopeType::RgbParade);
constexpr auto kVectorscopeMask    = static_cast<uint32_t>(altraw::ScopeType::Vectorscope);

/// Whether @p snapshot holds a plot or the Overview.
auto           HasAnyPlot(const altraw::ScopeRenderSnapshot& snapshot) -> bool {
  return snapshot.histogram.valid || snapshot.waveform.valid || snapshot.overview.valid ||
         snapshot.parade.valid || snapshot.vectorscope.valid;
}

/// The request of a slot tap. Scope is secondary UI: keep it bounded and submit it away from the
/// display render deadline; only the plots of the mask are calculated.
auto DefaultScopeRequest(std::uint32_t enabled_mask) -> altraw::ScopeRequest {
  altraw::ScopeRequest request;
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

const altraw::ScopeRenderSnapshot kEmptySnapshot{};

}  // namespace

EditorScopeController::EditorScopeController(QObject* parent)
    : EditorScopeController(altraw::CreateDefaultScopeAnalyzer(), parent) {}

EditorScopeController::EditorScopeController(std::shared_ptr<altraw::IScopeAnalyzer> analyzer,
                                             QObject*                                parent)
    : EditorScopeController(std::move(analyzer), altraw::CreateDefaultScopeAnalyzer(), parent) {}

EditorScopeController::EditorScopeController(
    std::shared_ptr<altraw::IScopeAnalyzer> primary_analyzer,
    std::shared_ptr<altraw::IScopeAnalyzer> comparison_analyzer, QObject* parent)
    : QObject(parent), poll_timer_(this) {
  taps_[kPrimarySlot].analyzer =
      primary_analyzer ? std::move(primary_analyzer) : altraw::CreateDefaultScopeAnalyzer();
  taps_[kComparisonSlot].analyzer =
      comparison_analyzer ? std::move(comparison_analyzer) : altraw::CreateDefaultScopeAnalyzer();
  for (int slot = 0; slot < kSlotCount; ++slot) {
    SlotTap& tap  = taps_[static_cast<std::size_t>(slot)];
    // The editor session replaces these masks with the ones of the Inspect cards. Side B
    // computes nothing until a card follows it.
    tap.request   = DefaultScopeRequest(slot == kPrimarySlot ? kHistogramScopeMask : 0U);
    tap.frame_tap = std::make_unique<altraw::FinalDisplayFrameTapSink>(nullptr, tap.analyzer);
    tap.frame_tap->SetScopeAnalysisDeferred(true);
    tap.frame_tap->SetScopeRequest(tap.request);
  }
  poll_timer_.setInterval(1000 / std::max(1, taps_[kPrimarySlot].request.target_fps));
  poll_timer_.setTimerType(Qt::PreciseTimer);
  connect(&poll_timer_, &QTimer::timeout, this, &EditorScopeController::pollSnapshot);
  // One worker for both slots: the analyses of A and B never overlap.
  scope_pool_.setMaxThreadCount(1);
  // One probe worker for both slots, apart from the analyses.
  probe_pool_.setMaxThreadCount(1);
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
  probe_pool_.clear();
  scope_pool_.waitForDone();
  probe_pool_.waitForDone();
  // clear() can drop a queued refresh task before the task resets the in-flight
  // flag. Later refreshes use a new flag that no dropped task holds.
  for (SlotTap& tap : taps_) {
    tap.refresh_in_flight    = std::make_shared<std::atomic_bool>(false);
    tap.probe_read_in_flight = std::make_shared<std::atomic_bool>(false);
    tap.probe_read_pending   = false;
  }
  // The host copies hold memory of the analyzers; no worker runs now.
  for (int slot = 0; slot < kSlotCount; ++slot) {
    dropProbeImage(slot);
    if (const auto& analyzer = taps_[static_cast<std::size_t>(slot)].analyzer) {
      try {
        analyzer->ReleaseProbeImages();
      } catch (...) {
      }
    }
  }
  // clear() can also drop the release of side B's analyzer; no worker runs now.
  SlotTap& comparison = taps_[kComparisonSlot];
  if (comparison.request.enabled_mask == 0U && !probe_reads_slot(kComparisonSlot) &&
      comparison.analyzer) {
    comparison.frame_tap->DropScopeFrame();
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
  // visual_active_ is whether an Inspect card area is on screen (the session sets it from the
  // cards model, #1588). A slot polls while a card area is shown, the session has an image, and
  // an expanded card shows a plot of it.
  bool any_polling = false;
  for (int slot = 0; slot < kSlotCount; ++slot) {
    SlotTap&   tap     = taps_[static_cast<std::size_t>(slot)];
    const bool polling = visual_active_ && image_identity_ != 0 && tap.request.enabled_mask != 0U;
    tap.frame_tap->SetScopeActive(polling);
    // The color probe reads new staged frames at the poll rate, with or without the card area.
    any_polling = any_polling || polling || (image_identity_ != 0 && probe_reads_slot(slot));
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
    // No card follows side B (#1379 step 5).
    releaseComparisonAnalyzerIfIdle();
  }
  emit ScopeMaskChanged();
  if (removed != 0U) {
    emit SlotSnapshotChanged(slot);
    emit SnapshotChanged();
  }
  // The staged frame is analyzed again with the new mask at the next poll. Only a slot without a
  // staged frame of the photograph on screen asks for a frame (#1596): a render for the scope
  // replaces the frame of the view.
  if (added != 0U &&
      (!tap.frame_tap->GetCurrentScopeFrameView() || tap.frame_tap->HasUnstagedScopeFrame())) {
    emit FrameRequested();
  }
}

auto EditorScopeController::has_plot(altraw::ScopeType type, int slot) const -> bool {
  if (!IsValidSlot(slot)) {
    return false;
  }
  const SlotTap& tap = taps_[static_cast<std::size_t>(slot)];
  if (tap.snapshot.generation == 0 ||
      (tap.request.enabled_mask & static_cast<std::uint32_t>(type)) == 0U) {
    return false;
  }
  switch (type) {
    case altraw::ScopeType::Histogram:
      return tap.snapshot.histogram.valid;
    case altraw::ScopeType::Waveform:
      return tap.snapshot.waveform.valid;
    case altraw::ScopeType::Overview:
      return tap.snapshot.overview.valid;
    case altraw::ScopeType::RgbParade:
      return tap.snapshot.parade.valid;
    case altraw::ScopeType::Vectorscope:
      return tap.snapshot.vectorscope.valid;
    default:
      return false;
  }
}

auto EditorScopeController::has_snapshot() const -> bool {
  for (int slot = 0; slot < kSlotCount; ++slot) {
    for (const auto type :
         {altraw::ScopeType::Histogram, altraw::ScopeType::Waveform, altraw::ScopeType::Overview,
          altraw::ScopeType::RgbParade, altraw::ScopeType::Vectorscope}) {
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

void EditorScopeController::SetDownstreamSink(altraw::IFrameSink* sink) {
  taps_[kPrimarySlot].frame_tap->SetDownstreamSink(sink);
}

auto EditorScopeController::frame_sink() const -> altraw::IFrameSink* {
  return taps_[kPrimarySlot].frame_tap.get();
}

auto EditorScopeController::frame_tap(int slot) const -> altraw::IFrameSinkTap* {
  return IsValidSlot(slot) ? taps_[static_cast<std::size_t>(slot)].frame_tap.get() : nullptr;
}

void EditorScopeController::SetImageIdentity(qulonglong image_identity, qulonglong session_epoch) {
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
    tap.last_probed_frame_id = 0;
  }
  // A copy of the previous image reads nothing of this one.
  for (int slot = 0; slot < kSlotCount; ++slot) {
    dropProbeImage(slot);
  }
  updatePolling();
  clearSnapshots();
  emit ImageIdentityChanged();
}

auto EditorScopeController::probe_supported() const -> bool {
  const auto& analyzer = taps_[kPrimarySlot].analyzer;
  return analyzer && analyzer->SupportsProbeSampling();
}

auto EditorScopeController::probe_reads_slot(int slot) const -> bool {
  if (probe_points_.empty()) {
    return false;
  }
  if (slot == kPrimarySlot) {
    return true;
  }
  // One image UV probes both photo slots of a comparison (#1388 step 4).
  if (slot == kComparisonSlot && comparison_active_) {
    const auto& analyzer = taps_[kComparisonSlot].analyzer;
    return analyzer && analyzer->SupportsProbeSampling();
  }
  return false;
}

auto EditorScopeController::probeReadingSlots() const -> SlotFlags {
  SlotFlags reading{};
  for (int slot = 0; slot < kSlotCount; ++slot) {
    reading[static_cast<std::size_t>(slot)] = probe_reads_slot(slot);
  }
  return reading;
}

void EditorScopeController::SetProbePoints(std::vector<ColorProbePoint> points) {
  if (!probe_supported()) {
    points.clear();
  }
  if (points == probe_points_) {
    return;
  }
  const SlotFlags was_reading = probeReadingSlots();
  probe_points_               = std::move(points);
  applyProbeSlots(was_reading);
}

void EditorScopeController::SetComparisonActive(bool active) {
  if (comparison_active_ == active) {
    return;
  }
  const SlotFlags was_reading = probeReadingSlots();
  comparison_active_          = active;
  applyProbeSlots(was_reading);
}

void EditorScopeController::applyProbeSlots(const SlotFlags& was_reading) {
  bool changed       = false;
  bool request_frame = false;
  for (int slot = 0; slot < kSlotCount; ++slot) {
    const bool reads = probe_reads_slot(slot);
    if (reads == was_reading[static_cast<std::size_t>(slot)]) {
      continue;
    }
    changed      = true;
    SlotTap& tap = taps_[static_cast<std::size_t>(slot)];
    tap.frame_tap->SetProbeActive(reads);
    if (reads) {
      // Frames that went by while nothing staged them are not readable: ask for one.
      request_frame =
          request_frame || (image_identity_ != 0 && (!tap.frame_tap->GetCurrentScopeFrameView() ||
                                                     tap.frame_tap->HasUnstagedScopeFrame()));
    } else {
      // The next time the slot reads, its staged frame is read again.
      tap.last_probed_frame_id = 0;
      dropProbeImage(slot);
      // The analyzer frees the memory of its host copies on the probe worker, after any read.
      if (tap.analyzer) {
        const auto analyzer = tap.analyzer;
        probe_pool_.start([analyzer]() {
          try {
            analyzer->ReleaseProbeImages();
          } catch (...) {
          }
        });
      }
      if (slot == kComparisonSlot) {
        releaseComparisonAnalyzerIfIdle();
      }
    }
  }
  if (changed) {
    updatePolling();
  }
  if (request_frame) {
    emit FrameRequested();
  }
  for (int slot = 0; slot < kSlotCount; ++slot) {
    if (probe_reads_slot(slot)) {
      scheduleProbeRead(slot);
    }
  }
}

void EditorScopeController::releaseComparisonAnalyzerIfIdle() {
  SlotTap& tap = taps_[kComparisonSlot];
  if (tap.request.enabled_mask != 0U || probe_reads_slot(kComparisonSlot) || !tap.analyzer) {
    return;
  }
  // The analyzer cannot analyze the staged frame after the release: a card that follows side B
  // again asks for a frame (#1599).
  tap.frame_tap->DropScopeFrame();
  const auto analyzer = tap.analyzer;
  scope_pool_.start([analyzer]() {
    try {
      analyzer->ReleaseResources();
    } catch (...) {
    }
  });
}

void EditorScopeController::scheduleProbeRead(int slot) {
  SlotTap& tap = taps_[static_cast<std::size_t>(slot)];
  if (!probe_reads_slot(slot) || !tap.analyzer) {
    return;
  }
  const auto frame   = tap.frame_tap->GetCurrentScopeFrameView();
  const bool current = frame && !tap.frame_tap->HasUnstagedScopeFrame();
  // The copy of the staged frame reads the points at once, without the probe worker.
  if (current && tap.probe_image && tap.probe_image_frame_id == frame.frame_id) {
    tap.last_probed_frame_id = frame.frame_id;
    (void)readProbesFromImage(slot);
    return;
  }
  // A copy of an older frame gives the points in its region now; the new copy reads them again.
  (void)readProbesFromImage(slot);
  if (tap.probe_read_in_flight->load()) {
    tap.probe_read_pending = true;
    return;
  }
  // A staged frame older than the photograph on screen is not read; the next staged frame is.
  if (!current) {
    return;
  }
  // Map each point to a pixel of the staged frame; a point outside its region reads nothing.
  // These pixels are read only by an analyzer without host copies.
  std::vector<ColorProbePoint>         points = probe_points_;
  std::vector<altraw::ScopeProbePixel> pixels;
  std::vector<int>                     pixel_of_point(points.size(), -1);
  // The waveform kernels place a pixel at x / (width - 1) across their columns.
  const float        column_denominator = static_cast<float>(std::max(frame.width - 1, 1));
  std::vector<float> columns(points.size(), 0.0f);
  for (std::size_t i = 0; i < points.size(); ++i) {
    const auto pixel = altraw::ScopeProbePixelOfImageUv(points[i].u, points[i].v, frame.width,
                                                        frame.height, frame.source_roi);
    if (pixel) {
      pixel_of_point[i] = static_cast<int>(pixels.size());
      pixels.push_back(*pixel);
      columns[i] = static_cast<float>(pixel->x) / column_denominator;
    }
  }
  tap.last_probed_frame_id = frame.frame_id;
  tap.probe_read_pending   = false;
  tap.probe_read_in_flight->store(true);

  const auto                      analyzer                = tap.analyzer;
  const auto                      in_flight               = tap.probe_read_in_flight;
  const auto                      expected_image_identity = image_identity_;
  const auto                      expected_session_epoch  = session_epoch_;
  QPointer<EditorScopeController> receiver(this);
  probe_pool_.start([slot, analyzer, frame, points = std::move(points), pixels = std::move(pixels),
                     pixel_of_point = std::move(pixel_of_point), columns = std::move(columns),
                     in_flight, expected_image_identity, expected_session_epoch,
                     receiver]() mutable {
    ProbeReadResult result;
    result.frame_id = frame.frame_id;
    result.roi      = frame.source_roi;
    try {
      result.image = analyzer->ReadProbeImage(frame);
    } catch (...) {
      result.image.reset();
    }
    if (!result.image) {
      std::vector<altraw::ScopeProbeValue> values;
      bool                                 read = true;
      if (!pixels.empty()) {
        try {
          values = analyzer->SampleProbes(frame, pixels);
        } catch (...) {
          values.clear();
        }
        // A later frame took the staging memory: the next staged frame is read instead.
        read = values.size() == pixels.size();
      }
      if (read) {
        result.readings.reserve(points.size());
        for (std::size_t i = 0; i < points.size(); ++i) {
          ColorProbeReading reading;
          reading.point = points[i];
          if (pixel_of_point[i] >= 0) {
            reading.inside = true;
            reading.value  = values[static_cast<std::size_t>(pixel_of_point[i])];
            reading.column = columns[i];
          }
          result.readings.push_back(reading);
        }
      }
    }
    if (!receiver) {
      in_flight->store(false);
      return;
    }
    const bool queued = QMetaObject::invokeMethod(
        receiver.data(),
        [slot, receiver, result = std::move(result), in_flight, expected_image_identity,
         expected_session_epoch]() mutable {
          in_flight->store(false);
          if (!receiver) {
            return;
          }
          receiver->finishProbeRead(slot, std::move(result), expected_image_identity,
                                    expected_session_epoch);
        },
        Qt::QueuedConnection);
    if (!queued) {
      in_flight->store(false);
    }
  });
}

auto EditorScopeController::readProbesFromImage(int slot) -> bool {
  SlotTap& tap = taps_[static_cast<std::size_t>(slot)];
  if (!tap.probe_image || probe_points_.empty()) {
    return false;
  }
  const altraw::ScopeProbeImage& image   = *tap.probe_image;
  const auto                     staged  = tap.frame_tap->GetCurrentScopeFrameView();
  // A copy of the staged frame on screen also tells which points lie outside the frame.
  const bool                     current = staged && !tap.frame_tap->HasUnstagedScopeFrame() &&
                       staged.frame_id == tap.probe_image_frame_id;
  // The waveform kernels place a pixel at x / (width - 1) across their columns.
  const float column_denominator = static_cast<float>(std::max(image.width - 1, 1));
  std::vector<ColorProbeReading> readings;
  readings.reserve(probe_points_.size());
  for (const auto& point : probe_points_) {
    const auto pixel = altraw::ScopeProbePixelOfImageUv(point.u, point.v, image.width, image.height,
                                                        tap.probe_image_roi);
    if (!pixel && !current) {
      continue;
    }
    ColorProbeReading reading;
    reading.point = point;
    if (pixel) {
      reading.inside = true;
      reading.value  = image.Sample(*pixel);
      reading.column = static_cast<float>(pixel->x) / column_denominator;
    }
    readings.push_back(reading);
  }
  if (!readings.empty()) {
    emit ProbeReadingsReady(slot, readings);
  }
  return true;
}

void EditorScopeController::dropProbeImage(int slot) {
  SlotTap& tap             = taps_[static_cast<std::size_t>(slot)];
  tap.probe_image          = nullptr;
  tap.probe_image_frame_id = 0;
  tap.probe_image_roi      = {};
}

void EditorScopeController::finishProbeRead(int slot, ProbeReadResult result,
                                            std::uint64_t expected_image_identity,
                                            std::uint64_t expected_session_epoch) {
  SlotTap& tap = taps_[static_cast<std::size_t>(slot)];
  // The read belongs to an earlier image: its points are gone with it.
  if (expected_image_identity != image_identity_ || expected_session_epoch != session_epoch_) {
    return;
  }
  // The slot stopped reading during the read (side B after the comparison closed).
  if (!probe_reads_slot(slot)) {
    tap.probe_read_pending = false;
    return;
  }
  if (result.image) {
    tap.probe_image          = std::move(result.image);
    tap.probe_image_frame_id = result.frame_id;
    tap.probe_image_roi      = result.roi;
    // The copy reads the current points, which may have moved during the read.
    (void)readProbesFromImage(slot);
    const auto frame = tap.frame_tap->GetCurrentScopeFrameView();
    if (tap.probe_read_pending || (frame && frame.frame_id != tap.probe_image_frame_id)) {
      tap.probe_read_pending = false;
      scheduleProbeRead(slot);
    }
    return;
  }
  if (!result.readings.empty()) {
    emit ProbeReadingsReady(slot, result.readings);
  }
  if (tap.probe_read_pending) {
    scheduleProbeRead(slot);
  }
}

auto EditorScopeController::snapshot(int slot) const -> altraw::ScopeRenderSnapshot {
  return snapshot_view(slot);
}

auto EditorScopeController::snapshot_view(int slot) const -> const altraw::ScopeRenderSnapshot& {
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

  auto next_snapshot = altraw::ReadScopeRenderSnapshot(output);
  if (!HasAnyPlot(next_snapshot)) {
    return false;
  }
  return publishSnapshot(slot, std::move(next_snapshot), image_identity_, session_epoch_,
                         tap.request_revision);
}

void EditorScopeController::pollSnapshot() {
  for (int slot = 0; slot < kSlotCount; ++slot) {
    SlotTap& tap = taps_[static_cast<std::size_t>(slot)];
    if (tap.request.enabled_mask != 0U) {
      scheduleSnapshotRefresh(slot);
    }
    // A newly staged frame: the pins follow the edits.
    if (probe_reads_slot(slot)) {
      const auto frame = tap.frame_tap->GetCurrentScopeFrameView();
      if (frame && frame.frame_id != tap.last_probed_frame_id) {
        scheduleProbeRead(slot);
      }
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
    altraw::ScopeRenderSnapshot next_snapshot;
    try {
      // Collect the latest completed output for the current image first; the
      // frame submitted below completes on a later tick, so a tick that only
      // submits must not drop an already-finished result.
      const auto output = analyzer->GetLatestOutput();
      if (output.generation != 0) {
        next_snapshot = altraw::ReadScopeRenderSnapshot(output);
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

auto EditorScopeController::publishSnapshot(int slot, altraw::ScopeRenderSnapshot next_snapshot,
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
      (next_snapshot.session_epoch != 0 && next_snapshot.session_epoch != session_epoch_)) {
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

}  // namespace altraw::ui
