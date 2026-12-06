//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QObject>
#include <QPointer>
#include <QThreadPool>
#include <QTimer>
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
/// The scope mask (`alcedo::ScopeType` bits) names the plots to compute; the
/// Inspect cards model gives the union of its expanded cards (#1379). All the
/// plots of the mask come from one analysis pass, and the snapshot keeps all
/// of them. An empty mask stages and computes nothing. The Navigator card's
/// Overview (`ScopeType::Overview`) is one of these plots.
class EditorScopeController final : public QObject {
  Q_OBJECT
  Q_PROPERTY(
      bool visualActive READ visual_active WRITE set_visual_active NOTIFY VisualActiveChanged)
  Q_PROPERTY(uint scopeMask READ scope_mask NOTIFY ScopeMaskChanged)
  Q_PROPERTY(qulonglong imageIdentity READ image_identity NOTIFY SnapshotChanged)
  Q_PROPERTY(qulonglong sessionEpoch READ session_epoch NOTIFY SnapshotChanged)
  Q_PROPERTY(qulonglong displayGeneration READ display_generation NOTIFY SnapshotChanged)
  Q_PROPERTY(qulonglong scopeGeneration READ scope_generation NOTIFY SnapshotChanged)
  Q_PROPERTY(bool hasSnapshot READ has_snapshot NOTIFY SnapshotChanged)

 public:
  explicit EditorScopeController(QObject* parent = nullptr);
  EditorScopeController(std::shared_ptr<alcedo::IScopeAnalyzer> analyzer,
                        QObject*                                parent = nullptr);
  ~EditorScopeController() override;

  [[nodiscard]] auto visual_active() const -> bool { return visual_active_; }
  void               set_visual_active(bool active);
  [[nodiscard]] auto scope_mask() const -> uint { return request_.enabled_mask; }
  /// Compute the plots of @p mask from the next analysis on. A plot that leaves the mask
  /// leaves the snapshot, so a card that shows it again waits for new data; the plots that
  /// stay keep their data. A plot that joins the mask asks for a scope refresh frame.
  void               SetScopeMask(uint mask);
  /// Whether the snapshot holds data of the plot @p type (an `alcedo::ScopeType` bit).
  [[nodiscard]] auto has_plot(alcedo::ScopeType type) const -> bool;
  /// The `alcedo::ScopeType` bits the analyzer computes (IScopeAnalyzer::SupportedScopeMask).
  [[nodiscard]] auto supported_scope_mask() const -> std::uint32_t;
  [[nodiscard]] auto image_identity() const -> qulonglong {
    return static_cast<qulonglong>(image_identity_);
  }
  [[nodiscard]] auto session_epoch() const -> qulonglong {
    return static_cast<qulonglong>(session_epoch_);
  }
  [[nodiscard]] auto display_generation() const -> qulonglong {
    return static_cast<qulonglong>(snapshot_.display_generation);
  }
  [[nodiscard]] auto scope_generation() const -> qulonglong {
    return static_cast<qulonglong>(snapshot_.generation);
  }
  [[nodiscard]] auto has_snapshot() const -> bool;

  void               SetDownstreamSink(alcedo::IFrameSink* sink);
  [[nodiscard]] auto frame_sink() const -> alcedo::IFrameSink*;
  /// The scope tap as an observer of a presentation target (#1326); the presentation registry
  /// lets it observe the frames of the target it is attached to.
  [[nodiscard]] auto frame_tap() const -> alcedo::IFrameSinkTap*;
  void               SetImageIdentity(qulonglong image_identity, qulonglong session_epoch);

  /// Return a copied snapshot for the QSG item; the analyzer output handles
  /// never cross into QML or remain borrowed by the scene graph.
  [[nodiscard]] auto snapshot() const -> alcedo::ScopeRenderSnapshot;

  /// Submit the current frame and poll once synchronously. The production timer
  /// uses the asynchronous path; tests and a newly exposed panel can request a
  /// deterministic refresh without waiting for the timer.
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
  void SnapshotChanged();
  void FrameRequested();

 private:
  void updatePolling();
  void pollSnapshot();
  void scheduleSnapshotRefresh();
  auto refreshSnapshotNow() -> bool;
  auto publishSnapshot(alcedo::ScopeRenderSnapshot snapshot, std::uint64_t expected_image_identity,
                       std::uint64_t expected_session_epoch,
                       std::uint64_t expected_request_revision) -> bool;
  [[nodiscard]] auto snapshot_view() const -> const alcedo::ScopeRenderSnapshot& {
    return snapshot_;
  }
  void clearSnapshot();

  friend class EditorScopeItem;
  friend class EditorNavigatorItem;
  friend class test::EditorScopeControllerTestPeer;

  std::shared_ptr<alcedo::IScopeAnalyzer>           analyzer_;
  std::unique_ptr<alcedo::FinalDisplayFrameTapSink> frame_tap_;
  alcedo::ScopeRequest                              request_{};
  QTimer                                            poll_timer_;
  QThreadPool                                       scope_pool_;
  alcedo::ScopeRenderSnapshot                       snapshot_{};
  std::uint64_t                                     image_identity_                    = 0;
  std::uint64_t                                     session_epoch_                  = 0;
  bool                                              visual_active_                     = false;
  std::uint64_t                                     request_revision_                  = 0;
  std::uint64_t                                     last_scheduled_display_generation_ = 0;
  std::uint64_t                                     last_scheduled_frame_id_           = 0;
  std::shared_ptr<std::atomic_bool> refresh_in_flight_ = std::make_shared<std::atomic_bool>(false);
};

}  // namespace alcedo::ui
