//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QObject>
#include <QPointer>
#include <QThreadPool>
#include <QTimer>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

#include "edit/scope/final_display_frame_tap.hpp"
#include "edit/scope/scope_analyzer.hpp"

namespace alcedo::ui {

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
/// The scope mask (`alcedo::ScopeType` bits) of a slot names the plots to compute from the
/// frames of that slot; the Inspect cards model gives the masks of the expanded cards. All the
/// plots of one mask come from one analysis pass, and the slot's snapshot keeps all of them. A
/// slot with an empty mask stages and computes nothing. When the mask of kComparisonSlot becomes
/// empty, its analyzer releases its device resources. The Navigator card's Overview
/// (`ScopeType::Overview`) is one of these plots.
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
  EditorScopeController(std::shared_ptr<alcedo::IScopeAnalyzer> analyzer,
                        QObject*                                parent = nullptr);
  EditorScopeController(std::shared_ptr<alcedo::IScopeAnalyzer> primary_analyzer,
                        std::shared_ptr<alcedo::IScopeAnalyzer> comparison_analyzer,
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
  /// Whether the snapshot of @p slot holds data of the plot @p type (an `alcedo::ScopeType` bit).
  [[nodiscard]] auto has_plot(alcedo::ScopeType type, int slot = kPrimarySlot) const -> bool;
  /// The `alcedo::ScopeType` bits the analyzer computes (IScopeAnalyzer::SupportedScopeMask).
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

  void               SetDownstreamSink(alcedo::IFrameSink* sink);
  /// The scope tap of kPrimarySlot as a frame sink.
  [[nodiscard]] auto frame_sink() const -> alcedo::IFrameSink*;
  /// The scope tap of @p slot as an observer of a presentation target (#1326); the presentation
  /// registry lets it observe the frames of the target it is attached to. Null for an invalid
  /// slot.
  [[nodiscard]] auto frame_tap(int slot = kPrimarySlot) const -> alcedo::IFrameSinkTap*;
  void               SetImageIdentity(qulonglong image_identity, qulonglong session_epoch);

  /// Return a copied snapshot of @p slot for the QSG item; the analyzer output handles never
  /// cross into QML or remain borrowed by the scene graph. Empty for an invalid slot.
  [[nodiscard]] auto snapshot(int slot = kPrimarySlot) const -> alcedo::ScopeRenderSnapshot;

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
  void FrameRequested();

 private:
  /// The scope tap of one photo slot.
  struct SlotTap {
    std::shared_ptr<alcedo::IScopeAnalyzer>           analyzer;
    std::unique_ptr<alcedo::FinalDisplayFrameTapSink> frame_tap;
    alcedo::ScopeRequest                              request{};
    alcedo::ScopeRenderSnapshot                       snapshot{};
    std::uint64_t                                     request_revision                  = 0;
    std::uint64_t                                     last_scheduled_display_generation = 0;
    std::uint64_t                                     last_scheduled_frame_id           = 0;
    std::shared_ptr<std::atomic_bool> refresh_in_flight = std::make_shared<std::atomic_bool>(false);
  };

  [[nodiscard]] static auto IsValidSlot(int slot) -> bool { return slot >= 0 && slot < kSlotCount; }
  void                      updatePolling();
  void                      pollSnapshot();
  void                      scheduleSnapshotRefresh(int slot);
  auto                      refreshSnapshotNow(int slot) -> bool;
  auto                      publishSnapshot(int slot, alcedo::ScopeRenderSnapshot snapshot,
                                            std::uint64_t expected_image_identity, std::uint64_t expected_session_epoch,
                                            std::uint64_t expected_request_revision) -> bool;
  /// The snapshot of @p slot; an empty snapshot for an invalid slot.
  [[nodiscard]] auto        snapshot_view(int slot = kPrimarySlot) const
      -> const alcedo::ScopeRenderSnapshot&;
  void clearSnapshots();

  friend class EditorScopeItem;
  friend class EditorNavigatorItem;
  friend class test::EditorScopeControllerTestPeer;

  std::array<SlotTap, kSlotCount> taps_;
  QTimer                          poll_timer_;
  QThreadPool                     scope_pool_;
  std::uint64_t                   image_identity_ = 0;
  std::uint64_t                   session_epoch_  = 0;
  bool                            visual_active_  = false;
};

}  // namespace alcedo::ui
