//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QObject>
#include <QPointer>
#include <QThreadPool>
#include <QTimer>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "edit/scope/final_display_frame_tap.hpp"
#include "edit/scope/scope_analyzer.hpp"
#include "ui/alcedo_main/album_backend/editor_color_probe_model.hpp"

namespace altraw::ui {

class EditorNavigatorItem;
class EditorScopeItem;

namespace test {
class EditorScopeControllerTestPeer;
}  // namespace test

/// QML-facing scope presentation owner for the unified editor workspace.
///
/// The analyzer remains an edit-layer service. This object owns the polling
/// cadence, filters outputs against the current image/display identity, and
/// publishes copied render data to the scene-graph items. Hiding the Inspect
/// card area pauses submissions and polling without releasing analyzer
/// resources.
///
/// The controller has one scope tap for each photo slot of the viewport (#1379 step 5):
/// kPrimarySlot observes the editor target (side A of a comparison), and kComparisonSlot
/// observes side B. Each tap has its own analyzer, scope mask, and snapshot.
///
/// The scope mask (`altraw::ScopeType` bits) of a slot names the plots to compute from the
/// frames of that slot; the Inspect cards model gives the masks of the expanded cards. All the
/// plots of one mask come from one analysis pass, and the slot's snapshot keeps all of them. A
/// slot with an empty mask stages and computes nothing. When the mask of kComparisonSlot becomes
/// empty, its analyzer releases its device resources. The Navigator card's Overview
/// (`ScopeType::Overview`) is one of these plots.
///
/// Color probe (#1388): SetProbePoints gives the points of the probe. While it has points, the
/// tap of each reading slot stages its content frames also with an empty mask, and the
/// controller reads the points from the staged frame of the slot: when the points change and
/// when a new frame is staged. kPrimarySlot reads while the probe has points; kComparisonSlot
/// also while a comparison is shown (SetComparisonActive), so one image UV reads side A and side
/// B. ProbeReadingsReady gives the readings of a slot. A slot that starts reading asks for a
/// scope refresh frame when its tap holds no staged frame of the photograph on screen. The
/// analyzer of kComparisonSlot keeps its device resources while the probe reads it.
///
/// Host copies: for each new staged frame the probe worker (apart from the scope worker, so a
/// read never waits for an analysis) asks the analyzer for a host copy of the frame
/// (IScopeAnalyzer::ReadProbeImage). With a copy, the controller reads the points on the GUI
/// thread: SetProbePoints gives ProbeReadingsReady before it returns, so a pointer move has its
/// value in the same event. Until the copy of a new frame is there, the copy of the previous
/// frame reads the points that lie in its region (the region of a zoom or pan before), and the
/// copy of the new frame reads them again when it arrives. An analyzer without copies reads the
/// points on the probe worker (IScopeAnalyzer::SampleProbes): one read per slot is in flight at a
/// time, and a change during a read reads the latest points after it. The copies go when the
/// slot stops reading (the analyzer then frees their memory, ReleaseProbeImages) and when the
/// image changes.
class EditorScopeController final : public QObject {
  Q_OBJECT
  Q_PROPERTY(
      bool visualActive READ visual_active WRITE set_visual_active NOTIFY VisualActiveChanged)
  Q_PROPERTY(qulonglong imageIdentity READ image_identity NOTIFY SnapshotChanged)
  Q_PROPERTY(qulonglong sessionEpoch READ session_epoch NOTIFY SnapshotChanged)
  /// Whether a slot holds data of a plot of its mask.
  Q_PROPERTY(bool hasSnapshot READ has_snapshot NOTIFY SnapshotChanged)

 public:
  /// Photo slot 0: the editor target, and side A of a comparison.
  static constexpr int kPrimarySlot    = 0;
  /// Photo slot 1: side B of a comparison.
  static constexpr int kComparisonSlot = 1;
  static constexpr int kSlotCount      = 2;

  explicit EditorScopeController(QObject* parent = nullptr);
  /// @p analyzer analyzes the frames of kPrimarySlot; kComparisonSlot gets a default analyzer.
  EditorScopeController(std::shared_ptr<altraw::IScopeAnalyzer> analyzer,
                        QObject*                                parent = nullptr);
  EditorScopeController(std::shared_ptr<altraw::IScopeAnalyzer> primary_analyzer,
                        std::shared_ptr<altraw::IScopeAnalyzer> comparison_analyzer,
                        QObject*                                parent = nullptr);
  ~EditorScopeController() override;

  [[nodiscard]] auto visual_active() const -> bool { return visual_active_; }
  void               set_visual_active(bool active);
  [[nodiscard]] auto scope_mask(int slot = kPrimarySlot) const -> uint;
  /// Compute the plots of @p mask from the frames of @p slot from the next analysis on. A plot
  /// that leaves the mask leaves the slot's snapshot, so a card that shows it again waits for
  /// new data; the plots that stay keep their data. A plot that joins the mask asks for a scope
  /// refresh frame. An empty mask of kComparisonSlot releases the device resources of its
  /// analyzer. An invalid @p slot changes nothing.
  void               SetScopeMask(uint mask, int slot = kPrimarySlot);
  /// Whether the snapshot of @p slot holds data of the plot @p type (an `altraw::ScopeType` bit).
  [[nodiscard]] auto has_plot(altraw::ScopeType type, int slot = kPrimarySlot) const -> bool;
  /// The `altraw::ScopeType` bits the analyzer computes (IScopeAnalyzer::SupportedScopeMask).
  [[nodiscard]] auto supported_scope_mask() const -> std::uint32_t;
  [[nodiscard]] auto image_identity() const -> qulonglong {
    return static_cast<qulonglong>(image_identity_);
  }
  [[nodiscard]] auto session_epoch() const -> qulonglong {
    return static_cast<qulonglong>(session_epoch_);
  }
  [[nodiscard]] auto has_snapshot() const -> bool;
  /// The analysis generation of the snapshot of @p slot; 0 without one.
  [[nodiscard]] auto scope_generation(int slot = kPrimarySlot) const -> qulonglong {
    return static_cast<qulonglong>(snapshot_view(slot).generation);
  }

  void               SetDownstreamSink(altraw::IFrameSink* sink);
  /// The scope tap of kPrimarySlot as a frame sink.
  [[nodiscard]] auto frame_sink() const -> altraw::IFrameSink*;
  /// The scope tap of @p slot as an observer of a presentation target (#1326); the presentation
  /// registry lets it observe the frames of the target it is attached to. Null for an invalid
  /// slot.
  [[nodiscard]] auto frame_tap(int slot = kPrimarySlot) const -> altraw::IFrameSinkTap*;
  void               SetImageIdentity(qulonglong image_identity, qulonglong session_epoch);

  /// Return a copied snapshot of @p slot for the QSG item; the analyzer output handles never
  /// cross into QML or remain borrowed by the scene graph. Empty for an invalid slot.
  [[nodiscard]] auto snapshot(int slot = kPrimarySlot) const -> altraw::ScopeRenderSnapshot;

  /// Whether the analyzer of kPrimarySlot reads color probe values.
  [[nodiscard]] auto probe_supported() const -> bool;
  /// The points of the color probe; an empty list turns the probe off. Without probe support
  /// the probe stays off.
  void               SetProbePoints(std::vector<ColorProbePoint> points);
  [[nodiscard]] auto probe_points() const -> const std::vector<ColorProbePoint>& {
    return probe_points_;
  }
  /// Whether a comparison is shown: the probe then also reads kComparisonSlot.
  void               SetComparisonActive(bool active);
  [[nodiscard]] auto comparison_active() const -> bool { return comparison_active_; }
  /// Whether @p slot reads the color probe: kPrimarySlot while the probe has points,
  /// kComparisonSlot also while a comparison is shown and its analyzer reads probe values.
  [[nodiscard]] auto probe_reads_slot(int slot) const -> bool;

  /// Submit the current frame of each slot with a mask and poll once synchronously. The
  /// production timer uses the asynchronous path; tests and a newly exposed panel can request a
  /// deterministic refresh without waiting for the timer. True when a slot published.
  Q_INVOKABLE bool   refreshSnapshot();

  /// Stop polling, cancel queued refresh tasks, and block until the
  /// in-flight scope analysis task finishes. The editor session must call
  /// this before releasing the render pipeline so a scope worker never
  /// touches a destroyed pipeline stream or scratch buffer. Polling resumes
  /// at the next image identity; visualActive keeps the panel's value.
  void               Shutdown();

 signals:
  void VisualActiveChanged();
  void ScopeMaskChanged();
  /// The snapshot of a slot changed; SlotSnapshotChanged names the slot.
  void SnapshotChanged();
  void SlotSnapshotChanged(int slot);
  /// A slot needs a frame of the whole photograph: a plot joined its mask or the probe turned on,
  /// and the tap holds no staged frame of the photograph on screen.
  void FrameRequested();
  /// The image identity or the session epoch changed.
  void ImageIdentityChanged();
  /// The color probe read @p readings from the staged frame of @p slot: one reading per point
  /// of the read, which may be older than the current points.
  void ProbeReadingsReady(int slot, const std::vector<altraw::ui::ColorProbeReading>& readings);

 private:
  /// The scope tap of one photo slot.
  struct SlotTap {
    std::shared_ptr<altraw::IScopeAnalyzer>           analyzer;
    std::unique_ptr<altraw::FinalDisplayFrameTapSink> frame_tap;
    altraw::ScopeRequest                              request{};
    altraw::ScopeRenderSnapshot                       snapshot{};
    std::uint64_t                                     request_revision                  = 0;
    std::uint64_t                                     last_scheduled_display_generation = 0;
    std::uint64_t                                     last_scheduled_frame_id           = 0;
    std::shared_ptr<std::atomic_bool> refresh_in_flight = std::make_shared<std::atomic_bool>(false);
    /// The color probe read of this slot (#1388).
    std::shared_ptr<std::atomic_bool> probe_read_in_flight =
        std::make_shared<std::atomic_bool>(false);
    /// The points changed while a read was in flight.
    bool          probe_read_pending   = false;
    /// The staged frame of the last probe read.
    std::uint64_t last_probed_frame_id = 0;
    /// The host copy of a staged frame, with the frame it copies.
    std::shared_ptr<const altraw::ScopeProbeImage> probe_image;
    std::uint64_t                                  probe_image_frame_id = 0;
    altraw::FrameRoiRect                           probe_image_roi{};
  };

  [[nodiscard]] static auto IsValidSlot(int slot) -> bool { return slot >= 0 && slot < kSlotCount; }
  void                      updatePolling();
  void                      pollSnapshot();
  void                      scheduleSnapshotRefresh(int slot);
  using SlotFlags = std::array<bool, kSlotCount>;
  [[nodiscard]] auto probeReadingSlots() const -> SlotFlags;
  /// Turns the probe staging of each slot on or off after a change of the points or of the
  /// comparison; @p was_reading holds the slots that read before the change.
  void               applyProbeSlots(const SlotFlags& was_reading);
  /// Frees the device memory of the analyzer of kComparisonSlot when no card and no probe
  /// read it. The task runs on the scope worker after any work of B in flight.
  void               releaseComparisonAnalyzerIfIdle();
  void               scheduleProbeRead(int slot);
  /// Reads the probe points from the host copy of @p slot on this thread and gives the readings
  /// (ProbeReadingsReady). A copy of an older frame reads only the points in its region. False
  /// without a copy.
  auto               readProbesFromImage(int slot) -> bool;
  /// Drops the host copy of @p slot.
  void               dropProbeImage(int slot);
  /// The result of a read on the probe worker: a host copy of the frame @p frame_id, or (an
  /// analyzer without copies) the @p readings of the points of the read.
  struct ProbeReadResult {
    std::shared_ptr<const altraw::ScopeProbeImage> image;
    std::uint64_t                                  frame_id = 0;
    altraw::FrameRoiRect                           roi{};
    std::vector<ColorProbeReading>                 readings;
  };
  void finishProbeRead(int slot, ProbeReadResult result, std::uint64_t expected_image_identity,
                       std::uint64_t expected_session_epoch);
  auto               refreshSnapshotNow(int slot) -> bool;
  auto               publishSnapshot(int slot, altraw::ScopeRenderSnapshot snapshot,
                                     std::uint64_t expected_image_identity, std::uint64_t expected_session_epoch,
                                     std::uint64_t expected_request_revision) -> bool;
  /// The snapshot of @p slot; an empty snapshot for an invalid slot.
  [[nodiscard]] auto snapshot_view(int slot = kPrimarySlot) const
      -> const altraw::ScopeRenderSnapshot&;
  void clearSnapshots();

  friend class EditorScopeItem;
  friend class EditorNavigatorItem;
  friend class test::EditorScopeControllerTestPeer;

  std::array<SlotTap, kSlotCount> taps_;
  std::vector<ColorProbePoint>    probe_points_;
  QTimer                          poll_timer_;
  QThreadPool                     scope_pool_;
  /// The probe worker: host copies and reads of the probe, never behind an analysis.
  QThreadPool                     probe_pool_;
  std::uint64_t                   image_identity_    = 0;
  std::uint64_t                   session_epoch_     = 0;
  bool                            visual_active_     = false;
  bool                            comparison_active_ = false;
};

}  // namespace altraw::ui
