//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

/// Phase 5A / 5A-Fix: EditorSessionController with a fake IEditorSessionBackend,
/// runtime→controller state propagation, dependency scan of QML editor path,
/// and build-check that EditorSessionService does not link Qt Widgets.

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QEvent>
#include <QEventLoop>
#include <QObject>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "app/editor_panel_projection.hpp"
#include "app/editor_pending_input.hpp"
#include "app/editor_session_bootstrap.hpp"
#include "app/editor_session_service.hpp"
#include "app/editor_session_types.hpp"
#include "app/pipeline_document_history.hpp"
#include "support/editor_parameter_write_test.hpp"
#include "type/hash_type.hpp"
#include "ui/alcedo_main/album_backend/agent_control_owner.hpp"
#include "ui/alcedo_main/album_backend/background_task_controller.hpp"
#include "ui/alcedo_main/album_backend/editor_history_models.hpp"
#include "ui/alcedo_main/album_backend/editor_session_controller.hpp"
#include "ui/alcedo_main/album_backend/interaction_policy_controller.hpp"
#include "ui/alcedo_main/album_backend/workspace_router.hpp"
#include "ui/editor_rhi/editor_interaction_controller.hpp"
#include "ui/editor_rhi/editor_viewport_item.hpp"

namespace alcedo::ui {
namespace {

namespace fs = std::filesystem;

class FakeSessionBackend final : public IEditorSessionBackend {
 public:
  EditorSessionState    state_ = EditorSessionState::NoImage;
  EditorSessionIdentity identity_{};
  ImageLoadRequestId    image_load_request_{};
  std::uint64_t         next_image_load_request_ = 0;
  PresentationSinkId    sink_id_                 = 0;
  int                   open_count               = 0;
  int                   reload_count             = 0;
  std::function<void()> on_reload_source;
  std::uint64_t         queued_reload_operation_id = 0;
  int                   switch_count             = 0;
  int                   close_count              = 0;
  int                   persist_count            = 0;
  int                   shutdown_count           = 0;
  bool                  last_close_persist       = true;
  bool                  defer_close_             = false;
  bool                  defer_persist_           = false;
  std::uint64_t         persist_operation_id_    = 0;
  int                   presentation_width       = 0;
  int                   presentation_height      = 0;
  std::string           last_error_;
  bool                  async_switch_              = false;
  sl_element_id_t       pending_switch_element_id_ = 0;
  image_id_t            pending_switch_image_id_   = 0;

  auto                  state() const -> EditorSessionState override { return state_; }
  auto                  identity() const -> EditorSessionIdentity override { return identity_; }
  [[nodiscard]] auto    active_image_load_request() const -> ImageLoadRequestId override {
    return image_load_request_;
  }
  auto active() const -> bool override {
    return state_ != EditorSessionState::NoImage && state_ != EditorSessionState::ShuttingDown;
  }
  auto has_image() const -> bool override {
    return identity_.element_id > 0 && identity_.image_id > 0 && EditorSessionHasImage(state_);
  }
  auto last_error() const -> std::string override { return last_error_; }

  void SetPresentationSinkId(PresentationSinkId sink_id) override { sink_id_ = sink_id; }
  void SetPresentationSize(int width, int height) override {
    presentation_width  = width;
    presentation_height = height;
  }

  auto Open(sl_element_id_t element_id, image_id_t image_id) -> EditorSessionResult override {
    ++open_count;
    if (element_id == 0 || image_id == 0) {
      identity_ = {};
      state_    = EditorSessionState::NoImage;
    } else {
      image_load_request_  = ImageLoadRequestId{++next_image_load_request_};
      identity_.element_id = element_id;
      identity_.image_id   = image_id;
      state_               = EditorSessionState::Loading;
    }
    EditorSessionResult result;
    result.kind     = EditorSessionResultKind::StateChanged;
    result.state    = state_;
    result.identity = identity_;
    NotifyChange();
    return result;
  }

  auto ReloadSource(sl_element_id_t element_id, image_id_t image_id)
      -> EditorSessionResult override {
    ++reload_count;
    if (on_reload_source) {
      on_reload_source();
    }
    if (queued_reload_operation_id != 0) {
      EditorSessionResult result;
      result.kind         = EditorSessionResultKind::Accepted;
      result.operation_id = queued_reload_operation_id;
      return result;
    }
    return Open(element_id, image_id);
  }

  void RejectQueuedSourceReload() {
    EditorSessionResult result;
    result.kind         = EditorSessionResultKind::Rejected;
    result.operation_id = queued_reload_operation_id;
    NotifyResult(result);
  }

  auto Switch(sl_element_id_t element_id, image_id_t image_id) -> EditorSessionResult override {
    ++switch_count;
    if (async_switch_) {
      if (state_ == EditorSessionState::Saving && pending_switch_element_id_ != 0) {
        EditorSessionResult result;
        result.kind     = EditorSessionResultKind::Rejected;
        result.state    = state_;
        result.identity = identity_;
        NotifyChange();
        return result;
      }
      pending_switch_element_id_ = element_id;
      pending_switch_image_id_   = image_id;
      state_                     = EditorSessionState::Saving;
      EditorSessionResult result;
      result.kind     = EditorSessionResultKind::SaveStarted;
      result.state    = state_;
      result.identity = identity_;
      NotifyChange();
      return result;
    }
    return Open(element_id, image_id);
  }

  void CompletePendingSwitch() {
    ASSERT_NE(pending_switch_element_id_, 0u);
    ASSERT_NE(pending_switch_image_id_, 0u);
    image_load_request_        = ImageLoadRequestId{++next_image_load_request_};
    identity_.element_id       = pending_switch_element_id_;
    identity_.image_id         = pending_switch_image_id_;
    pending_switch_element_id_ = 0;
    pending_switch_image_id_   = 0;
    state_                     = EditorSessionState::Switching;
    NotifyChange();
  }

  auto Close(bool persist_changes) -> EditorSessionResult override {
    ++close_count;
    last_close_persist = persist_changes;
    if (defer_close_) {
      EditorSessionResult result;
      result.kind     = EditorSessionResultKind::Accepted;
      result.state    = state_;
      result.identity = identity_;
      result.message  = "Editor session command queued";
      return result;
    }
    state_               = EditorSessionState::NoImage;
    identity_.element_id = 0;
    identity_.image_id   = 0;
    EditorSessionResult result;
    result.kind     = EditorSessionResultKind::StateChanged;
    result.state    = state_;
    result.identity = identity_;
    NotifyChange();
    return result;
  }

  void CompleteDeferredClose() {
    defer_close_         = false;
    state_               = EditorSessionState::NoImage;
    identity_.element_id = 0;
    identity_.image_id   = 0;
    NotifyChange();
  }

  auto PersistCurrentImage() -> EditorSessionResult override {
    ++persist_count;
    EditorSessionResult result;
    result.state        = state_;
    result.identity     = identity_;
    result.operation_id = persist_operation_id_;
    if (defer_persist_) {
      result.kind    = EditorSessionResultKind::Accepted;
      result.message = "Editor session command queued";
      return result;
    }
    result.kind    = EditorSessionResultKind::SaveStarted;
    result.message = "Waiting for editor history checkpoint";
    return result;
  }

  void CompletePersist() {
    defer_persist_ = false;
    state_         = EditorSessionState::Saving;
    NotifyChange();
    state_ = EditorSessionState::Interactive;
    NotifyChange();
  }

  /// Production race: the owner thread enters and leaves Saving before the
  /// queued change notification runs, so the controller only ever reads
  /// Interactive. The persist's terminal result is the sole completion signal.
  void CompletePersistWithoutObservableSaving() {
    defer_persist_ = false;
    state_         = EditorSessionState::Interactive;
    EditorSessionResult terminal;
    terminal.kind         = EditorSessionResultKind::Accepted;
    terminal.operation_id = persist_operation_id_;
    terminal.state        = state_;
    terminal.identity     = identity_;
    terminal.message      = "Editor image persisted";
    NotifyResult(terminal);
    NotifyChange();
  }

  auto Shutdown() -> EditorSessionResult override {
    ++shutdown_count;
    state_    = EditorSessionState::ShuttingDown;
    identity_ = {};
    EditorSessionResult result;
    result.kind  = EditorSessionResultKind::StateChanged;
    result.state = state_;
    NotifyChange();
    return result;
  }

  auto Discard() -> EditorSessionResult override {
    EditorSessionResult result;
    result.kind  = EditorSessionResultKind::Accepted;
    result.state = state_;
    return result;
  }

  auto                           Undo() -> EditorSessionResult override { return Discard(); }

  // Load-only typed panel values published to QML.
  alcedo::EditorPanelProjection current_panel_projection_{};
  auto panel_projection() const -> alcedo::EditorPanelProjection override {
    return current_panel_projection_;
  }
  void SetPanelProjection(alcedo::EditorPanelProjection projection) {
    current_panel_projection_ = std::move(projection);
  }

  auto                                Redo() -> EditorSessionResult override { return Discard(); }

  // Phase 5D: record view-change routing so tests can assert the controller
  // forwards intents (and only intents) to the backend without bypassing it.
  bool                                view_change_recorded = false;
  EditorRenderReason                  view_change_reason   = EditorRenderReason::ZoomPan;
  std::optional<ViewportRenderRegion> view_change_region{std::nullopt};
  bool                                render_busy_            = false;
  bool                                geometry_overlay_active = false;

  void SetGeometryOverlayActive(bool active) override { geometry_overlay_active = active; }

  auto RequestViewChange(EditorRenderReason reason, std::optional<ViewportRenderRegion> region)
      -> EditorSessionResult override {
    view_change_recorded = true;
    view_change_reason   = reason;
    view_change_region   = std::move(region);
    EditorSessionResult result;
    result.kind     = EditorSessionResultKind::RenderRouted;
    result.state    = state_;
    result.identity = identity_;
    return result;
  }
  [[nodiscard]] auto render_busy() const -> bool override { return render_busy_; }

  [[nodiscard]] auto action_availability() const -> EditorActionAvailability override {
    EditorActionAvailability availability;
    if (state_ == EditorSessionState::Interactive && has_image()) {
      for (std::size_t i = 0; i < EditorActionCount(); ++i) {
        availability.decisions[i].allowed = true;
      }
    }
    return availability;
  }

  // Test helper: simulate async Interactive transition from first frame.
  void SimulateFirstFrameReady() {
    state_ = EditorSessionState::Interactive;
    NotifyChange();
  }

  void NotifyWithoutStateChange() { NotifyChange(); }
  void SimulateRenderProgress() { NotifyRenderProgress(); }

  // Patch/Commit remain owner-consume APIs for tests that call them directly.
  // GUI submitPatch uses EnqueueAdjustmentInput and must not copy live params
  // into the panel snapshot.
  int  patch_count   = 0;
  int  commit_count  = 0;
  int  enqueue_count = 0;
  EditorPendingInputQueue pending_input_;

  auto Patch(EditorAdjustmentPatch patch) -> EditorSessionResult override {
    ++patch_count;
    (void)patch;
    EditorSessionResult result;
    result.kind     = EditorSessionResultKind::RenderRouted;
    result.state    = state_;
    result.identity = identity_;
    NotifyChange();
    return result;
  }

  auto CommitAdjustment(EditorAdjustmentPatch patch) -> EditorSessionResult override {
    ++commit_count;
    (void)patch;
    // A settled consume mutates history, so bump the revision the same way
    // EditorSessionService::CommitAdjustment does. Enqueue below does not.
    ++history_revision_;
    EditorSessionResult result;
    result.kind     = EditorSessionResultKind::RenderRouted;
    result.state    = state_;
    result.identity = identity_;
    NotifyChange();
    return result;
  }

  auto EnqueueAdjustmentInput(EditorAdjustmentPatch patch) -> EditorSessionResult override {
    ++enqueue_count;
    const auto admitted = pending_input_.AdmitFieldChange(identity_, patch);
    EditorSessionResult result;
    result.state    = state_;
    result.identity = identity_;
    if (!admitted.accepted) {
      result.kind    = EditorSessionResultKind::Rejected;
      result.message = admitted.error;
      return result;
    }
    result.kind    = EditorSessionResultKind::Accepted;
    result.message = "Adjustment input queued";
    return result;
  }

  auto EnqueuePendingInputBoundary(EditorPendingInputBoundaryKind kind,
                                   std::optional<EditCommitAttribution> = std::nullopt)
      -> EditorSessionResult override {
    const auto admitted = pending_input_.AdmitBoundary(identity_, kind);
    EditorSessionResult result;
    result.state    = state_;
    result.identity = identity_;
    if (!admitted.accepted) {
      result.kind    = EditorSessionResultKind::Rejected;
      result.message = admitted.error;
      return result;
    }
    result.kind    = EditorSessionResultKind::Accepted;
    result.message = "Adjustment input boundary queued";
    return result;
  }

  [[nodiscard]] auto PeekPendingInput() const -> EditorPendingInputView override {
    return pending_input_.Peek();
  }

  // Phase 7A R0: deterministic counters + async Version-operation modeling for
  // terminal-event evidence. Async completion is driven by an explicit test
  // call (CompletePendingVersionOp), never a wall-clock sleep and never a fake
  // that completes synchronously inside the Q_INVOKABLE call.
  int                   history_snapshot_count_ = 0;
  EditorHistorySnapshot history_projection_;
  // Phase 7A R2: monotonic history revision; bumped on settled commit and on
  // async Version-op completion so the controller emits one HistoryChanged.
  std::uint64_t         history_revision_ = 0;
  [[nodiscard]] auto    history_revision() const -> std::uint64_t override {
    return history_revision_;
  }
  bool        async_version_ops_    = false;
  int         create_root_count_    = 0;
  int         branch_count_         = 0;
  int         checkout_async_count_ = 0;
  QString     last_action_;
  std::string pending_message_;
  bool        pending_success_ = false;
  bool        has_pending_     = false;

  auto        history_snapshot() -> EditorHistorySnapshot override {
    ++history_snapshot_count_;
    return history_projection_;
  }

  auto MakeSaveStarted() const -> EditorSessionResult {
    EditorSessionResult result;
    result.kind     = EditorSessionResultKind::SaveStarted;
    result.state    = state_;
    result.identity = identity_;
    result.message  = "Save started";
    return result;
  }

  auto CreateRootVersion(std::string display_name) -> EditorSessionResult override {
    if (!async_version_ops_)
      return IEditorSessionBackend::CreateRootVersion(std::move(display_name));
    ++create_root_count_;
    last_action_     = QStringLiteral("createRootVersion");
    auto result      = MakeSaveStarted();
    result.task_id   = ++next_task_id_;
    pending_task_id_ = result.task_id;
    return result;
  }

  auto BranchFromCommit(const commit_hash_t& commit_id, std::string display_name)
      -> EditorSessionResult override {
    if (!async_version_ops_)
      return IEditorSessionBackend::BranchFromCommit(commit_id, std::move(display_name));
    ++branch_count_;
    last_action_     = QStringLiteral("branchFromCommit");
    auto result      = MakeSaveStarted();
    result.task_id   = ++next_task_id_;
    pending_task_id_ = result.task_id;
    return result;
  }

  auto CheckoutVersion(const version_ref_id_t& version_id) -> EditorSessionResult override {
    if (!async_version_ops_) return IEditorSessionBackend::CheckoutVersion(version_id);
    ++checkout_async_count_;
    last_action_     = QStringLiteral("checkoutVersion");
    auto result      = MakeSaveStarted();
    result.task_id   = ++next_task_id_;
    pending_task_id_ = result.task_id;
    return result;
  }

  /// Deterministic async completion: mirrors EditorSessionService::Emit by
  /// delivering a terminal EditorSessionResult through the installed result
  /// observer, bumping history_revision, and notifying state change.
  void CompletePendingVersionOp(bool success, std::string message) {
    pending_success_ = success;
    pending_message_ = std::move(message);
    has_pending_     = true;
    ++history_revision_;

    EditorSessionResult terminal;
    terminal.kind =
        success ? EditorSessionResultKind::SaveFinished : EditorSessionResultKind::Failed;
    terminal.state    = state_;
    terminal.identity = identity_;
    terminal.task_id  = pending_task_id_;
    terminal.message  = pending_message_;
    NotifyResult(terminal);
    NotifyChange();
  }

  std::uint64_t next_task_id_    = 100;
  std::uint64_t pending_task_id_ = 0;
};

auto ScalarPanelField(std::string key, float value) -> alcedo::EditorPanelFieldPresentation {
  alcedo::EditorPanelFieldPresentation field;
  field.field_key = std::move(key);
  field.value     = alcedo::EditorPanelScalarValue{field.field_key, value};
  return field;
}

auto PanelProjection(std::uint64_t generation,
                     std::vector<alcedo::EditorPanelFieldPresentation> fields)
    -> alcedo::EditorPanelProjection {
  alcedo::EditorPanelProjection projection;
  projection.session_generation = generation;
  projection.fields             = std::move(fields);
  return projection;
}

auto OdtPanelProjection(std::uint64_t generation, std::string space, std::string eotf, float peak)
    -> alcedo::EditorPanelProjection {
  alcedo::EditorPanelOdtValue odt;
  odt.encoding_space = std::move(space);
  odt.encoding_eotf  = std::move(eotf);
  odt.peak_luminance = peak;
  alcedo::EditorPanelFieldPresentation field;
  field.field_key = "odt";
  field.value     = std::move(odt);
  return PanelProjection(generation, {std::move(field)});
}

TEST(EditorSessionControllerPhase5ATest, RoutesOpenThroughInjectedFakeBackend) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);
  int                     state_signals = 0;
  QObject::connect(&controller, &EditorSessionController::StateChanged, [&] { ++state_signals; });

  controller.Open(42, 84);
  EXPECT_EQ(backend.open_count, 1);
  EXPECT_TRUE(controller.active());
  EXPECT_TRUE(controller.has_image());
  EXPECT_EQ(controller.element_id(), 42u);
  EXPECT_EQ(controller.image_id(), 84u);
  EXPECT_EQ(controller.viewport_identity_key().split(QLatin1Char(':')).value(1).toULongLong(), 1u);
  EXPECT_EQ(controller.session_state(), EditorSessionState::Loading);
  EXPECT_GE(state_signals, 1);

  controller.Open(100, 200);
  EXPECT_EQ(backend.switch_count, 1);
  EXPECT_EQ(controller.element_id(), 100u);
  EXPECT_EQ(controller.last_element_id(), 100u);

  controller.Close();
  EXPECT_FALSE(controller.has_image());
  EXPECT_EQ(controller.session_state(), EditorSessionState::NoImage);
  EXPECT_EQ(backend.close_count, 1);
  EXPECT_TRUE(backend.last_close_persist);
}

TEST(EditorSessionControllerPhase5ATest, SourceRefreshWaitsForLoadingAndRunsOnceOnTheSameImage) {
  FakeSessionBackend             backend;
  EditorSessionController        controller(&backend);
  editor_rhi::EditorViewportItem viewport;
  controller.bindPresentationViewport(&viewport);
  controller.Open(42, 84);
  const auto previous_epoch = viewport.sessionEpoch();
  backend.on_reload_source  = [&] {
    EXPECT_EQ(viewport.imageIdentity(), 84);
    EXPECT_EQ(viewport.sessionEpoch(), previous_epoch + 1);
  };
  controller.NotifySourceChanged(42);
  EXPECT_EQ(backend.reload_count, 0);
  backend.SimulateFirstFrameReady();
  EXPECT_EQ(backend.reload_count, 1);
  EXPECT_EQ(backend.identity().element_id, 42);
  EXPECT_EQ(backend.identity().image_id, 84);
  backend.SimulateFirstFrameReady();
  EXPECT_EQ(backend.reload_count, 1);
}

TEST(EditorSessionControllerPhase5ATest, SourceRefreshForAnotherImageLeavesTheOpenSourceLoaded) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);
  controller.Open(42, 84);
  backend.SimulateFirstFrameReady();
  controller.NotifySourceChanged(43);
  EXPECT_EQ(backend.reload_count, 0);
  EXPECT_EQ(backend.open_count, 1);
}

TEST(EditorSessionControllerPhase5ATest, QueuedSourceReloadKeepsNewViewportIdentityUntilRejected) {
  FakeSessionBackend             backend;
  EditorSessionController        controller(&backend);
  editor_rhi::EditorViewportItem viewport;
  controller.bindPresentationViewport(&viewport);
  controller.Open(42, 84);
  const auto previous_epoch          = viewport.sessionEpoch();
  backend.queued_reload_operation_id = 1;
  controller.NotifySourceChanged(42);

  // First-frame delivery submits reload from OnBackendChanged before the backend starts its save.
  backend.SimulateFirstFrameReady();
  ASSERT_EQ(backend.reload_count, 1);
  EXPECT_EQ(viewport.sessionEpoch(), previous_epoch + 1);
  backend.NotifyWithoutStateChange();
  EXPECT_EQ(viewport.sessionEpoch(), previous_epoch + 1);
  backend.RejectQueuedSourceReload();
  EXPECT_EQ(viewport.sessionEpoch(), previous_epoch);
}

TEST(EditorSessionControllerPhase5ATest, NavigationAwayClearsThePendingSourceRefresh) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);
  controller.Open(42, 84);
  controller.NotifySourceChanged(42);
  controller.Open(100, 200);
  backend.SimulateFirstFrameReady();
  EXPECT_EQ(backend.reload_count, 0);
  EXPECT_EQ(controller.element_id(), 100);
  EXPECT_EQ(controller.image_id(), 200);
}

TEST(EditorSessionControllerPhase5ATest, WorkspaceSwitchesImagesWithoutClosingTheFirstSession) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);
  WorkspaceRouter         router(&controller);

  router.OpenEditor(1, 2);
  EXPECT_EQ(backend.open_count, 1);
  EXPECT_EQ(backend.switch_count, 0);
  EXPECT_EQ(backend.close_count, 0);

  router.OpenEditor(3, 4);
  EXPECT_EQ(backend.switch_count, 1);
  EXPECT_EQ(backend.close_count, 0);
  EXPECT_EQ(controller.element_id(), 3u);

  router.OpenLibrary();
  EXPECT_EQ(backend.close_count, 0);
  EXPECT_EQ(backend.persist_count, 1);
  EXPECT_TRUE(controller.persist_in_flight());
  EXPECT_TRUE(controller.active());
  EXPECT_EQ(controller.element_id(), 3u);
  EXPECT_EQ(controller.image_id(), 4u);
  EXPECT_EQ(router.workspace(), QStringLiteral("library"));
  backend.CompletePersist();
  EXPECT_FALSE(controller.persist_in_flight());
}

TEST(EditorSessionControllerPhase5ATest,
     AsyncImageSwitchKeepsViewportStampedForTargetUntilFirstFrameEnablesEditing) {
  FakeSessionBackend             backend;
  EditorSessionController        controller(&backend);
  editor_rhi::EditorViewportItem viewport;
  controller.bindPresentationViewport(&viewport);

  controller.Open(1, 2);
  backend.SimulateFirstFrameReady();
  ASSERT_TRUE(controller.can_edit());
  ASSERT_EQ(viewport.imageIdentity(), 2u);
  ASSERT_EQ(viewport.sessionEpoch(), 1u);

  backend.async_switch_ = true;
  controller.Open(3, 4);

  ASSERT_EQ(controller.session_state(), EditorSessionState::Saving);
  EXPECT_FALSE(controller.can_edit());
  EXPECT_EQ(viewport.imageIdentity(), 4u);
  EXPECT_EQ(viewport.sessionEpoch(), 2u);
  EXPECT_EQ(controller.scope_controller()->image_identity(), 4u);
  EXPECT_EQ(controller.scope_controller()->session_epoch(), 2u);

  controller.Open(5, 6);
  EXPECT_EQ(viewport.imageIdentity(), 4u);
  EXPECT_EQ(viewport.sessionEpoch(), 2u);
  EXPECT_EQ(controller.scope_controller()->image_identity(), 4u);
  EXPECT_EQ(controller.scope_controller()->session_epoch(), 2u);

  backend.CompletePendingSwitch();
  EXPECT_EQ(controller.session_state(), EditorSessionState::Switching);
  EXPECT_EQ(controller.element_id(), 3u);
  EXPECT_EQ(controller.image_id(), 4u);
  EXPECT_EQ(viewport.imageIdentity(), 4u);
  EXPECT_EQ(viewport.sessionEpoch(), 2u);

  backend.SimulateFirstFrameReady();
  EXPECT_EQ(controller.session_state(), EditorSessionState::Interactive);
  EXPECT_TRUE(controller.can_edit());
}

TEST(EditorSessionControllerPhase5ATest, FinalizeAndShutdownKeepLifecycleInTheBackend) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);

  controller.Open(1, 2);
  controller.Finalize(false);
  EXPECT_EQ(backend.close_count, 1);
  EXPECT_FALSE(backend.last_close_persist);

  controller.Open(3, 4);
  controller.Shutdown();
  EXPECT_EQ(backend.shutdown_count, 1);
  EXPECT_EQ(controller.session_state(), EditorSessionState::ShuttingDown);
}

TEST(EditorSessionControllerPhase5ATest,
     QueuedCloseKeepsCloseInFlightUntilBackendReachesNoImage) {
  FakeSessionBackend      backend;
  backend.defer_close_ = true;
  EditorSessionController controller(&backend);

  controller.Open(1, 2);
  backend.SimulateFirstFrameReady();
  controller.Finalize(true);
  EXPECT_EQ(backend.close_count, 1);
  EXPECT_TRUE(backend.last_close_persist);
  EXPECT_TRUE(controller.close_in_flight());
  EXPECT_EQ(controller.session_state(), EditorSessionState::Interactive);
  EXPECT_FALSE(controller.has_image());

  backend.CompleteDeferredClose();
  EXPECT_FALSE(controller.close_in_flight());
  EXPECT_EQ(controller.session_state(), EditorSessionState::NoImage);
}

TEST(EditorSessionControllerPhase5ATest,
     QueuedPersistKeepsPersistInFlightUntilBackendReturnsToInteractive) {
  FakeSessionBackend      backend;
  backend.defer_persist_ = true;
  EditorSessionController controller(&backend);

  controller.Open(1, 2);
  backend.SimulateFirstFrameReady();
  controller.PersistCurrentImage();
  EXPECT_EQ(backend.persist_count, 1);
  EXPECT_TRUE(controller.persist_in_flight());
  EXPECT_EQ(controller.session_state(), EditorSessionState::Interactive);

  backend.CompletePersist();
  EXPECT_FALSE(controller.persist_in_flight());
  EXPECT_EQ(controller.session_state(), EditorSessionState::Interactive);
}

TEST(EditorSessionControllerPhase5ATest,
     QueuedPersistClearsPersistInFlightFromTerminalResultWithoutObservedSaving) {
  FakeSessionBackend      backend;
  backend.defer_persist_        = true;
  backend.persist_operation_id_ = 77;
  EditorSessionController controller(&backend);

  controller.Open(1, 2);
  backend.SimulateFirstFrameReady();
  controller.PersistCurrentImage();
  ASSERT_TRUE(controller.persist_in_flight());

  // An unrelated terminal result must not release the wait.
  backend.persist_operation_id_ = 78;
  backend.CompletePersistWithoutObservableSaving();
  EXPECT_TRUE(controller.persist_in_flight());

  backend.persist_operation_id_ = 77;
  backend.CompletePersistWithoutObservableSaving();
  EXPECT_FALSE(controller.persist_in_flight());
  EXPECT_EQ(controller.session_state(), EditorSessionState::Interactive);
}

TEST(EditorSessionControllerPhase5ATest, PresentationSizeIsForwardedToTheBackend) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);

  controller.updatePresentationTargetSize(1920, 1080);

  EXPECT_EQ(backend.presentation_width, 1920);
  EXPECT_EQ(backend.presentation_height, 1080);
}

TEST(EditorSessionControllerPhase5ATest, SubmitViewChangeRoutesThroughBackend) {
  // Phase 5D A4/D2: the controller only reports the new view and forwards a
  // typed ViewChange intent to the backend; it never bypasses the coordinator.
  // ViewChangeKind maps 1:1 to EditorRenderReason; only DetailRefresh carries a
  // region (resolved from the bound frame sink — nullopt when no viewport is
  // bound).
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);
  controller.Open(7, 8);  // backend -> Loading with an image identity
  ASSERT_TRUE(controller.has_image());

  using VCK = alcedo::editor_rhi::EditorInteractionController::ViewChangeKind;

  controller.submitViewChange(static_cast<int>(VCK::DetailRefresh));
  EXPECT_TRUE(backend.view_change_recorded);
  EXPECT_EQ(backend.view_change_reason, alcedo::EditorRenderReason::DetailRefresh);
  EXPECT_FALSE(backend.view_change_region.has_value());  // no bound sink

  controller.submitViewChange(static_cast<int>(VCK::Resize));
  EXPECT_EQ(backend.view_change_reason, alcedo::EditorRenderReason::Resize);

  controller.submitViewChange(static_cast<int>(VCK::ZoomPan));
  EXPECT_EQ(backend.view_change_reason, alcedo::EditorRenderReason::ZoomPan);
}

// A plot that joins the scope mask (an Inspect card opens or expands, #1379) asks the backend for
// a scope refresh frame.
TEST(EditorSessionControllerPhase5ATest, PlotJoiningTheScopeMaskRoutesScopeRefreshThroughBackend) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);
  controller.Open(7, 8);
  backend.SimulateFirstFrameReady();
  ASSERT_TRUE(controller.has_image());

  // The mask of the stored card layout does not matter: start from an empty mask.
  controller.scope_controller()->SetScopeMask(0U);
  backend.view_change_recorded = false;
  controller.scope_controller()->SetScopeMask(static_cast<uint>(alcedo::ScopeType::Waveform));

  EXPECT_TRUE(backend.view_change_recorded);
  EXPECT_EQ(backend.view_change_reason, EditorRenderReason::ScopeRefresh);
}

TEST(EditorSessionControllerPhase5ATest, BoundInteractionRoutesDetailRefreshWithoutQmlRelay) {
  // The production workspace binds this signal directly. This protects the
  // double-click/zoom route from loss while a QML workspace item is rebuilt.
  FakeSessionBackend                      backend;
  EditorSessionController                 controller(&backend);
  editor_rhi::EditorInteractionController interaction;
  controller.Open(7, 8);
  controller.bindInteractionController(&interaction);

  interaction.setViewportMetrics(800, 600, 1.0);
  interaction.setDisplayedMaskGeometry(
      alcedo::MaskEditGeometry::MakeIdentityPhotographGeometry(alcedo::Extent2D{1600, 1200}));
  interaction.setRenderReferenceSize(1600, 1200);
  interaction.handleWheel(400, 300, 120, 0, 0, Qt::ControlModifier, false);

  // Zoomed DetailRefresh is intentionally settled so continuous wheel/pan
  // ticks coalesce into one production request.
  QEventLoop settle_loop;
  QTimer::singleShot(150, &settle_loop, &QEventLoop::quit);
  settle_loop.exec();

  EXPECT_TRUE(backend.view_change_recorded);
  EXPECT_EQ(backend.view_change_reason, EditorRenderReason::DetailRefresh);
}

TEST(EditorSessionControllerPhase5ATest, SubmitViewChangeIsNoOpWithoutImage) {
  // Phase 5D: a backend with no open image must not route a view change. The
  // view state itself already updated in the interaction controller; the
  // viewport re-samples whatever frame it last received.
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);
  EXPECT_FALSE(controller.has_image());
  controller.submitViewChange(
      static_cast<int>(alcedo::editor_rhi::EditorInteractionController::ViewChangeKind::ZoomPan));
  EXPECT_FALSE(backend.view_change_recorded);
}

TEST(EditorSessionControllerPhase5ATest, GeometryPanelSelectionUsesRotatedSourcePreview) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);

  controller.Open(7, 8);
  EXPECT_FALSE(backend.geometry_overlay_active);

  // Panel selection while still Loading only flips the preview flag; the
  // rotated-source refresh waits for Interactive (see next assertion block).
  controller.set_active_adjustment_panel(QStringLiteral("geometry"));
  EXPECT_TRUE(backend.geometry_overlay_active);
  EXPECT_FALSE(backend.view_change_recorded);

  controller.set_active_adjustment_panel(QStringLiteral("tone"));
  EXPECT_FALSE(backend.geometry_overlay_active);
}

TEST(EditorSessionControllerPhase5ATest,
     GeometryPanelSelectionWhileInteractiveRequestsCropRotateRefresh) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);

  controller.Open(7, 8);
  backend.SimulateFirstFrameReady();
  ASSERT_EQ(backend.state(), EditorSessionState::Interactive);

  backend.view_change_recorded = false;
  controller.set_active_adjustment_panel(QStringLiteral("geometry"));
  EXPECT_TRUE(backend.geometry_overlay_active);
  EXPECT_TRUE(backend.view_change_recorded);
  EXPECT_EQ(backend.view_change_reason, EditorRenderReason::CropRotate);

  backend.view_change_recorded = false;
  controller.set_active_adjustment_panel(QStringLiteral("tone"));
  EXPECT_FALSE(backend.geometry_overlay_active);
  EXPECT_TRUE(backend.view_change_recorded);
  EXPECT_EQ(backend.view_change_reason, EditorRenderReason::CropRotate);
}

TEST(EditorSessionControllerPhase5ATest, RenderBusyReflectsBackendDiagnostics) {
  // Phase 5D D6: render_busy is a thin reflection of backend diagnostics; it
  // never exposes a pipeline task object to QML.
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);
  EXPECT_FALSE(controller.render_busy());
  backend.render_busy_ = true;
  EXPECT_TRUE(controller.render_busy());
}

TEST(EditorSessionControllerPhase5ATest,
     RenderProgressDoesNotBroadcastStateOrReloadAdjustmentSnapshot) {
  FakeSessionBackend backend;
  backend.state_               = EditorSessionState::Interactive;
  backend.image_load_request_  = ImageLoadRequestId{1};
  backend.identity_.element_id = 1;
  backend.identity_.image_id   = 2;
  EditorSessionController controller(&backend);

  backend.SetPanelProjection(PanelProjection(1, {ScalarPanelField("exposure", 0.25f)}));
  backend.NotifyWithoutStateChange();
  const auto snapshot = controller.adjustment_snapshot();
  ASSERT_TRUE(snapshot.contains(QStringLiteral("exposure")));

  int state_signals    = 0;
  int snapshot_signals = 0;
  int busy_signals     = 0;
  int diag_signals     = 0;
  QObject::connect(&controller, &EditorSessionController::StateChanged, [&] { ++state_signals; });
  QObject::connect(&controller, &EditorSessionController::AdjustmentSnapshotChanged,
                   [&] { ++snapshot_signals; });
  QObject::connect(&controller, &EditorSessionController::RenderBusyChanged,
                   [&] { ++busy_signals; });
  QObject::connect(&controller, &EditorSessionController::RenderDiagnosticsChanged,
                   [&] { ++diag_signals; });

  backend.render_busy_ = true;
  backend.SetPanelProjection(PanelProjection(1, {ScalarPanelField("exposure", 9.0f),
                                                 ScalarPanelField("contrast", 40.0f)}));
  backend.SimulateRenderProgress();

  EXPECT_EQ(state_signals, 0);
  EXPECT_EQ(snapshot_signals, 0);
  EXPECT_EQ(busy_signals, 1);
  EXPECT_EQ(diag_signals, 1);
  EXPECT_TRUE(controller.render_busy());
  EXPECT_EQ(controller.adjustment_snapshot(), snapshot);
}

TEST(EditorSessionControllerPhase5ATest, WorksWithoutBackendForShellOnlyTests) {
  EditorSessionController controller;
  controller.Open(1, 2);
  EXPECT_TRUE(controller.has_image());
  EXPECT_EQ(controller.viewport_identity_key().split(QLatin1Char(':')).value(1).toULongLong(), 1u);
  controller.Close();
  EXPECT_FALSE(controller.has_image());
}

TEST(EditorSessionControllerPhase5ATest, AsyncBackendChangeEmitsStateChangedToQml) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);
  int                     state_signals = 0;
  QObject::connect(&controller, &EditorSessionController::StateChanged, [&] { ++state_signals; });

  controller.Open(7, 8);
  const int after_open = state_signals;
  EXPECT_EQ(controller.session_state(), EditorSessionState::Loading);

  backend.SimulateFirstFrameReady();
  EXPECT_GT(state_signals, after_open);
  EXPECT_EQ(controller.session_state(), EditorSessionState::Interactive);
  EXPECT_EQ(controller.session_state_name(), QStringLiteral("Interactive"));
}

TEST(EditorSessionControllerPhase5ATest, WorkerNotificationIsDeliveredOnTheControllerThread) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);
  QThread*                delivered_thread = nullptr;
  int                     state_signals    = 0;
  QObject::connect(&controller, &EditorSessionController::StateChanged, [&] {
    delivered_thread = QThread::currentThread();
    ++state_signals;
  });

  std::thread worker([&] { backend.NotifyWithoutStateChange(); });
  worker.join();
  QCoreApplication::sendPostedEvents(&controller, QEvent::MetaCall);

  EXPECT_EQ(state_signals, 1);
  EXPECT_EQ(delivered_thread, controller.thread());
}

TEST(EditorSessionControllerPhase5ATest, DestroyedControllerIsDetachedFromBackendNotifications) {
  FakeSessionBackend backend;
  {
    EditorSessionController controller(&backend);
    controller.Open(1, 2);
  }

  backend.NotifyWithoutStateChange();
  SUCCEED();
}

TEST(EditorSessionControllerPhase5ATest, RuntimeCoordinatorPresentationUpdatesController) {
  auto runtime = alcedo::EditorSessionRuntime::Create();
  runtime->service->SetPresentationSinkId(1);
  runtime->service->SetPresentationSize(640, 480);
  EditorSessionController controller(runtime->service.get());
  int                     state_signals = 0;
  QObject::connect(&controller, &EditorSessionController::StateChanged, [&] { ++state_signals; });

  controller.Open(3, 4);
  EXPECT_EQ(controller.session_state(), EditorSessionState::Loading);
  auto* bootstrap_scheduler =
      dynamic_cast<alcedo::EditorSessionBootstrapSchedulerPort*>(runtime->scheduler.get());
  ASSERT_NE(bootstrap_scheduler, nullptr);
  ASSERT_FALSE(bootstrap_scheduler->scheduled().empty());
  const auto request_id = bootstrap_scheduler->scheduled().front().request_id;

  runtime->service->NotifyImageAcquired(runtime->service->active_image_load_request(), true);
  runtime->service->DrainCommandQueueForTests();
  EXPECT_EQ(controller.session_state(), EditorSessionState::Loading);

  // Render completions arrive as posted messages on the session command
  // queue; drain between stages so the complete->submit->present handshake
  // advances in order.
  runtime->coordinator->NotifySchedulerCompleted(request_id, true);
  runtime->service->DrainCommandQueueForTests();

  EXPECT_EQ(controller.session_state(), EditorSessionState::Interactive);
  EXPECT_EQ(controller.session_state_name(), QStringLiteral("Interactive"));
  EXPECT_GT(state_signals, 0);
}

auto ReadFileText(const std::string& path) -> std::string {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return {};
  }
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

auto CollectSourceFiles(const fs::path& root, const std::vector<std::string>& extensions)
    -> std::vector<fs::path> {
  std::vector<fs::path> out;
  if (!fs::exists(root)) {
    return out;
  }
  for (const auto& entry : fs::recursive_directory_iterator(root)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const auto ext = entry.path().extension().string();
    for (const auto& want : extensions) {
      if (ext == want) {
        out.push_back(entry.path());
        break;
      }
    }
  }
  return out;
}

TEST(EditorSessionControllerPhase5ATest, QmlEditorPathDoesNotIncludePipelineScheduler) {
  // Phase 5A acceptance (scoped to the QML editor path + Phase 5A session/render
  // sources). The legacy QWidget editor still calls PipelineScheduler until
  // Phase 5D cutover; those files are explicit temporary exceptions.
  const fs::path              repo_root  = fs::path(ALCEDO_REPO_ROOT);
  const std::vector<fs::path> scan_roots = {
      repo_root / "alcedo_studio/src/ui/alcedo_main/album_backend",
      repo_root / "alcedo_studio/src/ui/editor_rhi",
      repo_root / "alcedo_studio/src/ui/edit_viewer",
      repo_root / "alcedo_studio/src/include/ui/alcedo_main/album_backend",
      repo_root / "alcedo_studio/src/include/ui/editor_rhi",
      repo_root / "alcedo_studio/src/include/ui/edit_viewer",
  };
  // Phase 5A session/render sources only (not entire app/, which owns export/
  // thumbnail schedulers outside the editor).
  const std::vector<fs::path> extra_files = {
      repo_root / "alcedo_studio/src/app/editor_session_service.cpp",
      repo_root / "alcedo_studio/src/app/editor_render_coordinator.cpp",
      repo_root / "alcedo_studio/src/include/app/editor_session_types.hpp",
      repo_root / "alcedo_studio/src/include/app/editor_adjustment_types.hpp",
      repo_root / "alcedo_studio/src/include/app/editor_render_intent.hpp",
      repo_root / "alcedo_studio/src/include/app/editor_session_ports.hpp",
      repo_root / "alcedo_studio/src/include/app/editor_session_service.hpp",
      repo_root / "alcedo_studio/src/include/app/editor_render_coordinator.hpp",
      repo_root / "alcedo_studio/src/include/app/editor_session_bootstrap.hpp",
  };
  // Phase 5B/5E production IEditorPipelineSchedulerPort is the only
  //   component allowed to call PipelineScheduler::ScheduleTask for the QML path)
  const std::vector<std::string> exception_substrings = {
      "editor_session_render_scheduler_port.cpp",
      "editor_session_render_scheduler_port.hpp",
  };

  const std::vector<std::string> forbidden = {
      "renderer/pipeline_scheduler.hpp",
      "ScheduleTask(",
  };

  auto should_scan = [&](const std::string& path_str) -> bool {
    for (const auto& ex : exception_substrings) {
      if (path_str.find(ex) != std::string::npos) {
        return false;
      }
    }
    return true;
  };

  int  scanned  = 0;
  auto scan_one = [&](const fs::path& path) {
    const std::string path_str = path.generic_string();
    if (!should_scan(path_str)) {
      return;
    }
    const std::string text = ReadFileText(path.string());
    ASSERT_FALSE(text.empty()) << "missing source: " << path_str;
    ++scanned;
    for (const auto& needle : forbidden) {
      EXPECT_EQ(text.find(needle), std::string::npos)
          << path_str << " must not reference " << needle
          << "; only alcedo::EditorRenderCoordinator may own scheduler calls "
             "(the production scheduler port is the sole exception)";
    }
  };

  for (const auto& root : scan_roots) {
    for (const auto& path : CollectSourceFiles(root, {".cpp", ".hpp", ".h"})) {
      scan_one(path);
    }
  }
  for (const auto& path : extra_files) {
    scan_one(path);
  }
  EXPECT_GT(scanned, 10) << "expected to scan editor QML path sources";
}

TEST(EditorSessionControllerPhase5ATest, Phase5AAppHeadersDoNotIncludeUi) {
  const fs::path app_include = fs::path(ALCEDO_REPO_ROOT) / "alcedo_studio/src/include/app";
  const std::vector<std::string> phase5a_headers = {
      "editor_session_types.hpp",     "editor_adjustment_types.hpp",
      "editor_render_intent.hpp",     "editor_session_ports.hpp",
      "editor_session_service.hpp",   "editor_render_coordinator.hpp",
      "editor_session_bootstrap.hpp",
  };
  for (const auto& name : phase5a_headers) {
    const fs::path    path = app_include / name;
    const std::string text = ReadFileText(path.string());
    ASSERT_FALSE(text.empty()) << "missing " << path.string();
    EXPECT_EQ(text.find("ui/"), std::string::npos)
        << path.string() << " must not include ui/ headers (Phase 5A-Fix)";
    EXPECT_EQ(text.find("edit_viewer/frame_sink.hpp"), std::string::npos)
        << path.string() << " must not include frame_sink.hpp";
  }
}

TEST(EditorSessionControllerPhase5ATest, EditorSessionServiceCMakeDoesNotLinkQtWidgets) {
  const fs::path              repo_root   = fs::path(ALCEDO_REPO_ROOT);
  const std::vector<fs::path> cmake_files = {
      repo_root / "alcedo_studio/src/app/CMakeLists.txt",
      repo_root / "alcedo_studio/src/CMakeLists.txt",
  };
  std::string text;
  for (const auto& cmake : cmake_files) {
    const std::string candidate = ReadFileText(cmake.string());
    if (candidate.find("def_library(EditorSessionService") != std::string::npos) {
      text = candidate;
      break;
    }
  }
  ASSERT_FALSE(text.empty());

  const auto start = text.find("def_library(EditorSessionService");
  ASSERT_NE(start, std::string::npos);
  const auto        next = text.find("\ndef_library(", start + 1);
  const std::string block =
      text.substr(start, next == std::string::npos ? std::string::npos : next - start);
  // Match real link dependency tokens, not comments that mention Widgets.
  // The facade may declare PRIVATE_DEPS on internal module libraries
  // (EditorPendingInput, EditorSaveCheckpointService, EditorSessionLifecycle,
  // etc.). It must never link Qt Widgets or expose PUBLIC_DEPS.
  EXPECT_EQ(block.find("PUBLIC_DEPS"), std::string::npos)
      << "EditorSessionService must not declare PUBLIC_DEPS";
  EXPECT_EQ(block.find("Qt6::Widgets"), std::string::npos)
      << "EditorSessionService must not link Qt6::Widgets";
  EXPECT_EQ(block.find("Qt5::Widgets"), std::string::npos);
  EXPECT_NE(block.find("no Widgets"), std::string::npos);
}

// ── Phase 6C-7: adjustment snapshot publication ────────────────────────

TEST(EditorSessionControllerPhase5ATest, SnapshotStartsEmpty) {
  EditorSessionController controller;
  EXPECT_TRUE(controller.adjustment_snapshot().isEmpty());
}

TEST(EditorSessionControllerPhase5ATest, BackendSnapshotIsPublishedToController) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);

  backend.SetPanelProjection(
      PanelProjection(0, {ScalarPanelField("exposure", 1.5f), ScalarPanelField("contrast", 18.0f)}));
  backend.NotifyWithoutStateChange();

  const auto map = controller.adjustment_snapshot();
  EXPECT_TRUE(map.contains(QStringLiteral("exposure")));
  EXPECT_TRUE(map.contains(QStringLiteral("contrast")));
}

TEST(EditorSessionControllerPhase5ATest,
     DisplayTransformSnapshotConfiguresUnifiedViewportWindowOutput) {
  FakeSessionBackend             backend;
  EditorSessionController        controller(&backend);
  editor_rhi::EditorViewportItem viewport;
  controller.bindPresentationViewport(&viewport);

  backend.SetPanelProjection(OdtPanelProjection(0, "rec2020", "st2084", 1600.0f));
  backend.NotifyWithoutStateChange();

  const auto config = viewport.displayConfig();
  EXPECT_EQ(config.encoding_space, ColorUtils::ColorSpace::REC2020);
  EXPECT_EQ(config.encoding_eotf, ColorUtils::EOTF::ST2084);
  EXPECT_FLOAT_EQ(config.peak_luminance, 1600.0f);
  EXPECT_TRUE(viewport.extendedDynamicRangeRequested());
}

TEST(EditorSessionControllerPhase5ATest, SnapshotContentUpdatesOnChange) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);

  backend.SetPanelProjection(PanelProjection(0, {ScalarPanelField("exposure", 0.0f)}));
  backend.NotifyWithoutStateChange();
  const auto map1 = controller.adjustment_snapshot();
  EXPECT_TRUE(map1.contains(QStringLiteral("exposure")));

  backend.SetPanelProjection(PanelProjection(0, {ScalarPanelField("exposure", 1.5f)}));
  backend.NotifyWithoutStateChange();

  const auto map2 = controller.adjustment_snapshot();
  EXPECT_NE(map1.value(QStringLiteral("exposure")), map2.value(QStringLiteral("exposure")));
}

TEST(EditorSessionControllerPhase5ATest, SameSnapshotDoesNotReemitSignal) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);

  int                     signal_count = 0;
  QObject::connect(&controller, &EditorSessionController::AdjustmentSnapshotChanged,
                   [&] { ++signal_count; });

  backend.SetPanelProjection(PanelProjection(0, {ScalarPanelField("exposure", 0.75f)}));
  backend.NotifyWithoutStateChange();
  const auto map1 = controller.adjustment_snapshot();
  EXPECT_GE(signal_count, 1);

  backend.NotifyWithoutStateChange();
  EXPECT_EQ(controller.adjustment_snapshot(), map1);
  EXPECT_EQ(signal_count, 1);
}

TEST(EditorSessionControllerPhase5ATest, NoBackendReturnsEmptySnapshot) {
  EditorSessionController controller;
  controller.Open(1, 2);
  EXPECT_TRUE(controller.has_image());
  EXPECT_TRUE(controller.adjustment_snapshot().isEmpty());
}

TEST(EditorSessionControllerPhase5ATest, SnapshotSignalFiresOnChange) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);

  int                     signal_count = 0;
  QObject::connect(&controller, &EditorSessionController::AdjustmentSnapshotChanged,
                   [&] { ++signal_count; });

  backend.SetPanelProjection(PanelProjection(0, {ScalarPanelField("contrast", 10.0f)}));
  backend.NotifyWithoutStateChange();
  EXPECT_GE(signal_count, 1);
}

TEST(EditorSessionControllerPhase5ATest,
     InteractiveSubmitPatchDoesNotEmitAdjustmentSnapshotChanged) {
  // Repro: multi-slider handoff freezes when every interactive submitPatch
  // emits AdjustmentSnapshotChanged → QML loadFromSnapshot on the GUI stack.
  FakeSessionBackend backend;
  backend.state_               = EditorSessionState::Interactive;
  backend.image_load_request_  = ImageLoadRequestId{1};
  backend.identity_.element_id = 1;
  backend.identity_.image_id   = 2;
  EditorSessionController controller(&backend);

  int                     snapshot_signals = 0;
  int                     state_signals    = 0;
  QObject::connect(&controller, &EditorSessionController::AdjustmentSnapshotChanged,
                   [&] { ++snapshot_signals; });
  QObject::connect(&controller, &EditorSessionController::StateChanged, [&] { ++state_signals; });

  // Rapid interactive moves across two fields (saturation then vibrance).
  for (int i = 1; i <= 8; ++i) {
    ASSERT_TRUE(controller.submitPatch(QStringLiteral("saturation"),
                                       QStringLiteral("{\"saturation\":%1}").arg(i * 5), false));
  }
  for (int i = 1; i <= 8; ++i) {
    ASSERT_TRUE(controller.submitPatch(QStringLiteral("vibrance"),
                                       QStringLiteral("{\"vibrance\":%1}").arg(i * 3), false));
  }

  EXPECT_EQ(backend.patch_count, 0);
  EXPECT_EQ(backend.commit_count, 0);
  EXPECT_EQ(backend.enqueue_count, 16);
  const auto pending = backend.PeekPendingInput();
  ASSERT_EQ(pending.sequences.size(), 1u);
  EXPECT_EQ(pending.sequences.front().seal, EditorPendingInputBoundaryKind::None);
  const auto* saturation = FindPendingField(pending, "saturation");
  const auto* vibrance   = FindPendingField(pending, "vibrance");
  ASSERT_NE(saturation, nullptr);
  ASSERT_NE(vibrance, nullptr);
  EXPECT_EQ(PendingScalarValue(*saturation), 40.0f);
  EXPECT_EQ(PendingScalarValue(*vibrance), 24.0f);
  EXPECT_EQ(snapshot_signals, 0)
      << "interactive submitPatch must not flood AdjustmentSnapshotChanged "
         "(each emit re-enters QML loadFromSnapshot during pointer moves)";
  EXPECT_EQ(state_signals, 0) << "enqueue must not NotifyChange or apply live parameters";
  EXPECT_FALSE(controller.adjustment_snapshot().contains(QStringLiteral("saturation")));
  EXPECT_FALSE(controller.adjustment_snapshot().contains(QStringLiteral("vibrance")));
}

TEST(EditorSessionControllerPhase5ATest, SettledSubmitPatchDoesNotCommitOrPublishAdjustmentSnapshot) {
  FakeSessionBackend backend;
  backend.state_               = EditorSessionState::Interactive;
  backend.image_load_request_  = ImageLoadRequestId{1};
  backend.identity_.element_id = 1;
  backend.identity_.image_id   = 2;
  EditorSessionController controller(&backend);

  int                     snapshot_signals = 0;
  QObject::connect(&controller, &EditorSessionController::AdjustmentSnapshotChanged,
                   [&] { ++snapshot_signals; });

  ASSERT_TRUE(controller.submitPatch(QStringLiteral("exposure"),
                                     QStringLiteral("{\"exposure\":0.5}"), false));
  EXPECT_EQ(snapshot_signals, 0);

  ASSERT_TRUE(controller.submitPatch(QStringLiteral("exposure"),
                                     QStringLiteral("{\"exposure\":0.8}"), true));
  EXPECT_EQ(snapshot_signals, 0) << "settled enqueue is accepted, not history-committed";
  EXPECT_EQ(backend.commit_count, 0);
  EXPECT_EQ(backend.patch_count, 0);
  EXPECT_EQ(backend.enqueue_count, 2);
  const auto pending = backend.PeekPendingInput();
  ASSERT_EQ(pending.sequences.size(), 1u);
  EXPECT_EQ(pending.sequences.front().seal, EditorPendingInputBoundaryKind::Release);
  const auto* exposure = FindPendingField(pending, "exposure");
  ASSERT_NE(exposure, nullptr);
  EXPECT_EQ(PendingScalarValue(*exposure), 0.8f);
}

TEST(EditorSessionControllerPhase5ATest, InteractiveSubmitStartsPresentLoopAndSettledStopsIt) {
  FakeSessionBackend backend;
  backend.state_               = EditorSessionState::Interactive;
  backend.image_load_request_  = ImageLoadRequestId{1};
  backend.identity_.element_id = 1;
  backend.identity_.image_id   = 2;
  EditorSessionController        controller(&backend);
  editor_rhi::EditorViewportItem viewport;
  controller.bindPresentationViewport(&viewport);
  viewport.resumePresentation();

  EXPECT_FALSE(viewport.interactivePresentLoopActive());
  ASSERT_TRUE(controller.submitPatch(QStringLiteral("exposure"),
                                     QStringLiteral("{\"exposure\":0.1}"), false));
  EXPECT_TRUE(viewport.interactivePresentLoopActive());
  ASSERT_TRUE(controller.submitPatch(QStringLiteral("exposure"),
                                     QStringLiteral("{\"exposure\":0.2}"), false));
  EXPECT_TRUE(viewport.interactivePresentLoopActive());

  ASSERT_TRUE(controller.submitPatch(QStringLiteral("exposure"),
                                     QStringLiteral("{\"exposure\":0.3}"), true));
  EXPECT_FALSE(viewport.interactivePresentLoopActive());
}

TEST(EditorSessionControllerPhase5ATest,
     PresentLoopContinueDoesNotTickWhenNoReadyFrameIsWaiting) {
  editor_rhi::EditorViewportItem viewport;
  const auto ticks_idle = viewport.interactivePresentLoopTickCount();
  viewport.continueInteractivePresentLoop();
  EXPECT_EQ(viewport.interactivePresentLoopTickCount(), ticks_idle);

  viewport.beginInteractivePresentLoop();
  EXPECT_TRUE(viewport.interactivePresentLoopActive());
  viewport.continueInteractivePresentLoop();
  EXPECT_EQ(viewport.interactivePresentLoopTickCount(), ticks_idle)
      << "continue must not tick while presentation is unavailable";

  viewport.resumePresentation();
  viewport.continueInteractivePresentLoop();
  EXPECT_EQ(viewport.interactivePresentLoopTickCount(), ticks_idle)
      << "continue must not pump vsync frames when no Ready slot is waiting";
  viewport.continueInteractivePresentLoop();
  EXPECT_EQ(viewport.interactivePresentLoopTickCount(), ticks_idle);

  viewport.endInteractivePresentLoop();
  EXPECT_FALSE(viewport.interactivePresentLoopActive());
  viewport.continueInteractivePresentLoop();
  EXPECT_EQ(viewport.interactivePresentLoopTickCount(), ticks_idle);
}

TEST(EditorSessionControllerPhase5ATest, SessionEpochChangeStopsPresentLoop) {
  editor_rhi::EditorViewportItem viewport;
  viewport.resumePresentation();
  viewport.setImageIdentity(2);
  viewport.setSessionEpoch(1);
  viewport.beginInteractivePresentLoop();
  ASSERT_TRUE(viewport.interactivePresentLoopActive());
  viewport.setSessionEpoch(2);
  EXPECT_FALSE(viewport.interactivePresentLoopActive());
}

TEST(EditorSessionControllerPhase5ATest, SuspendPresentationStopsPresentLoop) {
  editor_rhi::EditorViewportItem viewport;
  viewport.resumePresentation();
  viewport.beginInteractivePresentLoop();
  ASSERT_TRUE(viewport.interactivePresentLoopActive());
  viewport.suspendPresentation();
  EXPECT_FALSE(viewport.interactivePresentLoopActive());
}

TEST(EditorSessionControllerPhase5ATest, SettledSubmitStopsPresentLoopWhenEditIsLost) {
  FakeSessionBackend backend;
  backend.state_               = EditorSessionState::Interactive;
  backend.image_load_request_  = ImageLoadRequestId{1};
  backend.identity_.element_id = 1;
  backend.identity_.image_id   = 2;
  EditorSessionController        controller(&backend);
  editor_rhi::EditorViewportItem viewport;
  controller.bindPresentationViewport(&viewport);
  viewport.resumePresentation();

  ASSERT_TRUE(controller.submitPatch(QStringLiteral("exposure"),
                                     QStringLiteral("{\"exposure\":0.1}"), false));
  ASSERT_TRUE(viewport.interactivePresentLoopActive());

  backend.state_    = EditorSessionState::NoImage;
  backend.identity_ = {};
  backend.NotifyWithoutStateChange();
  EXPECT_FALSE(controller.can_edit());
  EXPECT_FALSE(controller.submitPatch(QStringLiteral("exposure"),
                                      QStringLiteral("{\"exposure\":0.2}"), true));
  EXPECT_FALSE(viewport.interactivePresentLoopActive());
}

TEST(EditorSessionControllerPhase5ATest, SnapshotSignalDoesNotRetriggerOnSameNotify) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);

  int                     signal_count = 0;
  QObject::connect(&controller, &EditorSessionController::AdjustmentSnapshotChanged,
                   [&] { ++signal_count; });

  backend.SetPanelProjection(PanelProjection(0, {ScalarPanelField("contrast", 10.0f)}));
  backend.NotifyWithoutStateChange();
  EXPECT_GE(signal_count, 1);

  const auto before = signal_count;
  backend.NotifyWithoutStateChange();
  EXPECT_EQ(signal_count, before);

  backend.SetPanelProjection(PanelProjection(0, {ScalarPanelField("contrast", 42.0f)}));
  backend.NotifyWithoutStateChange();
  EXPECT_GT(signal_count, before);
}

TEST(EditorSessionControllerPhase5ATest, SnapshotIncludesTypedPanelValues) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);

  backend.SetPanelProjection(PanelProjection(0, {ScalarPanelField("exposure", -1.75f)}));
  backend.NotifyWithoutStateChange();

  const auto map = controller.adjustment_snapshot();
  ASSERT_TRUE(map.contains(QStringLiteral("exposure")));
  const auto entry = map[QStringLiteral("exposure")].toMap();
  ASSERT_TRUE(entry.contains(QStringLiteral("exposure")));
  EXPECT_DOUBLE_EQ(entry[QStringLiteral("exposure")].toDouble(), -1.75);
}

TEST(EditorSessionControllerPhase5ATest, StaleSessionGenerationLeavesPanelSnapshotUnchanged) {
  FakeSessionBackend backend;
  backend.image_load_request_ = ImageLoadRequestId{7};
  EditorSessionController controller(&backend);

  backend.SetPanelProjection(PanelProjection(7, {ScalarPanelField("exposure", 1.25f)}));
  backend.NotifyWithoutStateChange();
  const auto live = controller.adjustment_snapshot();
  ASSERT_TRUE(live.contains(QStringLiteral("exposure")));

  int signal_count = 0;
  QObject::connect(&controller, &EditorSessionController::AdjustmentSnapshotChanged,
                   [&] { ++signal_count; });
  backend.SetPanelProjection(PanelProjection(6, {ScalarPanelField("exposure", 9.0f),
                                                 ScalarPanelField("contrast", 40.0f)}));
  backend.NotifyWithoutStateChange();
  EXPECT_EQ(signal_count, 0);
  EXPECT_EQ(controller.adjustment_snapshot(), live);
  EXPECT_FALSE(controller.adjustment_snapshot().contains(QStringLiteral("contrast")));
}

TEST(EditorSessionControllerPhase5ATest, SameSessionProjectionMergesChangedFieldsOnly) {
  FakeSessionBackend      backend;
  EditorSessionController controller(&backend);

  backend.SetPanelProjection(
      PanelProjection(0, {ScalarPanelField("exposure", 0.5f), ScalarPanelField("contrast", 12.0f)}));
  backend.NotifyWithoutStateChange();
  ASSERT_TRUE(controller.adjustment_snapshot().contains(QStringLiteral("contrast")));

  backend.SetPanelProjection(PanelProjection(0, {ScalarPanelField("exposure", 1.5f)}));
  backend.NotifyWithoutStateChange();
  const auto map = controller.adjustment_snapshot();
  EXPECT_DOUBLE_EQ(map.value(QStringLiteral("exposure")).toMap().value(QStringLiteral("exposure"))
                       .toDouble(),
                   1.5);
  EXPECT_TRUE(map.contains(QStringLiteral("contrast")));
}

TEST(EditorSessionControllerPhase5ATest, NewSessionGenerationReplacesPanelSnapshot) {
  FakeSessionBackend backend;
  backend.image_load_request_ = ImageLoadRequestId{1};
  EditorSessionController controller(&backend);

  backend.SetPanelProjection(
      PanelProjection(1, {ScalarPanelField("exposure", 0.5f), ScalarPanelField("contrast", 12.0f)}));
  backend.NotifyWithoutStateChange();
  ASSERT_TRUE(controller.adjustment_snapshot().contains(QStringLiteral("contrast")));

  backend.image_load_request_ = ImageLoadRequestId{2};
  backend.SetPanelProjection(PanelProjection(2, {ScalarPanelField("exposure", 1.5f)}));
  backend.NotifyWithoutStateChange();
  const auto map = controller.adjustment_snapshot();
  EXPECT_TRUE(map.contains(QStringLiteral("exposure")));
  EXPECT_FALSE(map.contains(QStringLiteral("contrast")));
}

// ---------------------------------------------------------------------------
// Phase 7A R0: failing evidence for the history-notification amplification,
// lost async terminal results, and swallowed validation errors. Each test
// asserts the repaired target behavior and fails against the current defect.
// Counters are deterministic (lambda signal counters + FakeSessionBackend
// counters); no wall-clock sleeps; async completion is driven by an explicit
// test call (CompletePendingVersionOp), never a synchronous fake completion.
// ---------------------------------------------------------------------------

TEST(EditorSessionControllerPhase5ATest,
     InteractivePreviewDoesNotPublishHistoryRevisionOrReadHistorySnapshot) {
  FakeSessionBackend backend;
  backend.state_    = EditorSessionState::Interactive;
  backend.identity_ = {42, 84};
  backend.history_projection_.commits.resize(100);
  for (std::size_t i = 0; i < backend.history_projection_.commits.size(); ++i) {
    backend.history_projection_.commits[i].commit_hash = Hash128(i + 1, 0);
  }
  EditorSessionController controller(&backend);
  EditorHistoryModel      model;
  model.setEditorSession(&controller);
  ASSERT_EQ(model.count(), 100);

  int history_signals = 0;
  int model_refreshes = 0;
  QObject::connect(&controller, &EditorSessionController::HistoryChanged,
                   [&] { ++history_signals; });
  QObject::connect(&model, &EditorHistoryModel::StateChanged, [&] { ++model_refreshes; });
  backend.history_snapshot_count_ = 0;

  for (int i = 0; i < 100; ++i) {
    ASSERT_TRUE(controller.submitPatch(QStringLiteral("exposure"),
                                       QStringLiteral(R"({"exposure":0.5})"), false));
  }

  EXPECT_EQ(history_signals, 0) << "interactive preview must not emit HistoryChanged";
  EXPECT_EQ(model_refreshes, 0) << "interactive preview must not refresh the history model";
  EXPECT_EQ(backend.history_snapshot_count_, 0)
      << "interactive preview must not read a history snapshot";
}

TEST(EditorSessionControllerPhase5ATest, SettledCommitPublishesOneHistoryRevisionAndOneProjection) {
  FakeSessionBackend backend;
  backend.state_    = EditorSessionState::Interactive;
  backend.identity_ = {42, 84};
  EditorSessionController controller(&backend);
  EditorHistoryModel      model;
  model.setEditorSession(&controller);

  int history_signals = 0;
  int model_refreshes = 0;
  QObject::connect(&controller, &EditorSessionController::HistoryChanged,
                   [&] { ++history_signals; });
  QObject::connect(&model, &EditorHistoryModel::StateChanged, [&] { ++model_refreshes; });
  backend.history_snapshot_count_ = 0;

  EditorAdjustmentPatch patch;
  patch.field_key   = "exposure";
  patch.params_json = R"({"exposure":0.8})";
  patch.settled     = true;
  const auto result = backend.CommitAdjustment(std::move(patch));
  EXPECT_EQ(result.kind, EditorSessionResultKind::RenderRouted);
  controller.OnBackendChanged();

  EXPECT_EQ(history_signals, 1) << "one settled commit publishes one history revision";
  EXPECT_EQ(model_refreshes, 1) << "one settled commit performs one projection";
  EXPECT_EQ(backend.history_snapshot_count_, 1) << "one settled commit reads one history snapshot";
}

TEST(EditorSessionControllerPhase5ATest, SubmitPatchSettledDoesNotPublishHistoryRevision) {
  FakeSessionBackend backend;
  backend.state_    = EditorSessionState::Interactive;
  backend.identity_ = {42, 84};
  EditorSessionController controller(&backend);
  EditorHistoryModel      model;
  model.setEditorSession(&controller);

  int history_signals = 0;
  QObject::connect(&controller, &EditorSessionController::HistoryChanged,
                   [&] { ++history_signals; });
  backend.history_snapshot_count_ = 0;

  ASSERT_TRUE(controller.submitPatch(QStringLiteral("exposure"),
                                     QStringLiteral(R"({"exposure":0.8})"), true));

  EXPECT_EQ(history_signals, 0);
  EXPECT_EQ(backend.history_snapshot_count_, 0);
  EXPECT_EQ(backend.commit_count, 0);
  EXPECT_EQ(backend.history_revision(), 0u);
}

TEST(EditorSessionControllerPhase5ATest, NodeSwitchBoundaryStartsANewQueuedSequence) {
  FakeSessionBackend backend;
  backend.state_    = EditorSessionState::Interactive;
  backend.identity_ = {42, 84};
  EditorSessionController controller(&backend);

  ASSERT_TRUE(controller.submitPatch(QStringLiteral("exposure"),
                                     QStringLiteral(R"({"value":0.4})"), false));
  ASSERT_TRUE(controller.enqueueNodeSwitchBoundary());
  ASSERT_TRUE(controller.submitPatch(QStringLiteral("exposure"),
                                     QStringLiteral(R"({"value":0.9})"), false));

  EXPECT_EQ(backend.patch_count, 0);
  EXPECT_EQ(backend.commit_count, 0);
  const auto pending = backend.PeekPendingInput();
  ASSERT_EQ(pending.sequences.size(), 2u);
  EXPECT_EQ(pending.sequences[0].seal, EditorPendingInputBoundaryKind::NodeSwitch);
  ASSERT_EQ(pending.sequences[0].fields.size(), 1u);
  EXPECT_EQ(alcedo::PendingScalarValue(pending.sequences[0].fields.front()), 0.4f);
  ASSERT_FALSE(pending.sequences[1].fields.empty());
  EXPECT_EQ(alcedo::PendingScalarValue(pending.sequences[1].fields.front()), 0.9f);
}

TEST(EditorSessionControllerPhase5ATest, RenderBusyAndFrameCompletionDoNotRefreshHistoryModels) {
  FakeSessionBackend backend;
  backend.state_    = EditorSessionState::Interactive;
  backend.identity_ = {42, 84};
  EditorSessionController controller(&backend);
  EditorHistoryModel      model;
  model.setEditorSession(&controller);

  int history_signals = 0;
  int model_refreshes = 0;
  QObject::connect(&controller, &EditorSessionController::HistoryChanged,
                   [&] { ++history_signals; });
  QObject::connect(&model, &EditorHistoryModel::StateChanged, [&] { ++model_refreshes; });

  // Settle the session to Interactive (first-frame presented) before measuring.
  backend.SimulateFirstFrameReady();
  history_signals                 = 0;
  model_refreshes                 = 0;
  backend.history_snapshot_count_ = 0;

  // A render-busy toggle is a renderer notification, not a history mutation.
  backend.render_busy_            = true;
  backend.NotifyWithoutStateChange();

  EXPECT_EQ(history_signals, 0) << "render-busy must not emit HistoryChanged";
  EXPECT_EQ(model_refreshes, 0) << "render-busy must not refresh the history model";
  EXPECT_EQ(backend.history_snapshot_count_, 0) << "render-busy must not read a history snapshot";
}

TEST(EditorSessionControllerPhase5ATest, AsyncRootVersionCompletionClosesMatchingDraft) {
  FakeSessionBackend backend;
  backend.state_             = EditorSessionState::Interactive;
  backend.identity_          = {42, 84};
  backend.async_version_ops_ = true;
  EditorSessionController controller(&backend);

  int                     finished = 0;
  QObject::connect(&controller, &EditorSessionController::HistoryOperationFinished,
                   [&] { ++finished; });

  controller.CreateRootVersion(QStringLiteral("New Look"));
  ASSERT_EQ(finished, 1) << "the immediate SaveStarted result must publish one event";
  EXPECT_EQ(controller.last_history_result().value("action").toString(),
            QStringLiteral("createRootVersion"));
  EXPECT_EQ(controller.last_history_result().value("kind").toInt(),
            static_cast<int>(EditorSessionResultKind::SaveStarted));
  const auto operation_id =
      controller.last_history_result().value(QStringLiteral("operationId")).toULongLong();
  EXPECT_GT(operation_id, 0u);
  EXPECT_FALSE(controller.last_history_result().value(QStringLiteral("terminal")).toBool());

  // Deterministic async completion of the save checkpoint. The QML inline draft
  // closes on the terminal HistoryOperationFinished for this operation id.
  backend.CompletePendingVersionOp(true, "Editor session materialized");

  EXPECT_EQ(finished, 2) << "async completion must publish a terminal event";
  EXPECT_EQ(controller.last_history_result().value("kind").toInt(),
            static_cast<int>(EditorSessionResultKind::SaveFinished))
      << "async completion must publish a terminal SaveFinished, not SaveStarted";
  EXPECT_EQ(controller.last_history_result().value(QStringLiteral("operationId")).toULongLong(),
            operation_id)
      << "terminal event must reuse the starting operation id";
  EXPECT_TRUE(controller.last_history_result().value(QStringLiteral("terminal")).toBool());
  EXPECT_EQ(controller.last_history_message().toStdString(), "Editor session materialized")
      << "the terminal event must carry the exact backend message";
}

TEST(EditorSessionControllerPhase5ATest, AsyncRootVersionFailureShowsExactBackendMessage) {
  FakeSessionBackend backend;
  backend.state_             = EditorSessionState::Interactive;
  backend.identity_          = {42, 84};
  backend.async_version_ops_ = true;
  EditorSessionController controller(&backend);

  int                     finished = 0;
  QObject::connect(&controller, &EditorSessionController::HistoryOperationFinished,
                   [&] { ++finished; });

  controller.CreateRootVersion(QStringLiteral("Broken Root"));
  ASSERT_EQ(finished, 1);

  backend.CompletePendingVersionOp(false, "root Version creation failed: disk full");

  EXPECT_EQ(finished, 2) << "async failure must publish a terminal event";
  EXPECT_TRUE(controller.last_history_failed())
      << "async failure must mark the result failed at the QML boundary";
  EXPECT_EQ(controller.last_history_message().toStdString(),
            "root Version creation failed: disk full")
      << "the terminal event must carry the exact backend failure message";
}

TEST(EditorSessionControllerPhase5ATest,
     AsyncBranchFailureKeepsSelectedCommitAndShowsExactBackendMessage) {
  FakeSessionBackend backend;
  backend.state_             = EditorSessionState::Interactive;
  backend.identity_          = {42, 84};
  backend.async_version_ops_ = true;
  EditorSessionController controller(&backend);
  const QString           selected_commit = QStringLiteral("abcdef0123456789fedcba9876543210");

  int                     finished        = 0;
  QObject::connect(&controller, &EditorSessionController::HistoryOperationFinished,
                   [&] { ++finished; });

  controller.BranchFromCommit(selected_commit, QStringLiteral("Branch Look"));
  ASSERT_EQ(finished, 1);
  EXPECT_EQ(backend.branch_count_, 1);
  // identity = {element_id=42, image_id=84, ...}; session must stay on the open image.
  EXPECT_EQ(controller.element_id(), 42u);
  EXPECT_EQ(controller.image_id(), 84u);

  backend.CompletePendingVersionOp(false, "branch creation failed: selected commit missing");

  EXPECT_EQ(finished, 2) << "async branch failure must publish a terminal event";
  EXPECT_EQ(controller.last_history_result().value("action").toString(),
            QStringLiteral("branchFromCommit"));
  EXPECT_TRUE(controller.last_history_failed());
  EXPECT_EQ(controller.last_history_message().toStdString(),
            "branch creation failed: selected commit missing")
      << "the terminal event must carry the exact backend failure message";
  // The open-image identity must survive the failed branch (no live mutation
  // before the durable candidate succeeds). The QML-level selectedCommitId
  // preservation is asserted in R5 alongside the inline draft flow.
  EXPECT_EQ(controller.element_id(), 42u);
  EXPECT_EQ(controller.image_id(), 84u);
  EXPECT_EQ(controller.last_history_result().value(QStringLiteral("selectedId")).toString(),
            selected_commit);
}

TEST(EditorSessionControllerPhase5ATest, InvalidVersionOrCommitIdPublishesRejectedTerminalResult) {
  FakeSessionBackend backend;
  backend.state_    = EditorSessionState::Interactive;
  backend.identity_ = {42, 84};
  EditorSessionController controller(&backend);

  int                     finished = 0;
  QObject::connect(&controller, &EditorSessionController::HistoryOperationFinished,
                   [&] { ++finished; });

  controller.CheckoutVersion(QStringLiteral("not-a-hex-version-id"));
  EXPECT_EQ(finished, 1)
      << "an invalid Version id must publish a terminal rejected result, not fail silently";
  EXPECT_TRUE(controller.last_history_failed());
  EXPECT_EQ(controller.last_history_result().value("action").toString(),
            QStringLiteral("checkoutVersion"));
  EXPECT_FALSE(controller.last_history_message().isEmpty());

  controller.MoveHeadToCommit(QStringLiteral("zzz"));
  EXPECT_EQ(finished, 2)
      << "an invalid commit id must publish a terminal rejected result, not fail silently";
  EXPECT_EQ(controller.last_history_result().value("action").toString(),
            QStringLiteral("moveHeadToCommit"));
}

TEST(EditorSessionControllerPhase5ATest, HistoryModelPresentsTypedAddColorGradeTitleAndName) {
  FakeSessionBackend backend;
  backend.state_    = EditorSessionState::Interactive;
  backend.identity_ = {42, 84};

  alcedo::EditorHistoryCommit add;
  add.commit_hash       = alcedo::Hash128(1, 0);
  add.presentation_key  = alcedo::PresentationKeyForOperation(
      alcedo::PipelineEditOperationKind::AddColorGrade);
  add.node_display_name = "Color Grade 2";
  add.after_value_json  = R"({"display_name":"Color Grade 2"})";
  add.position          = alcedo::EditorHistoryTimelinePosition::Current;
  backend.history_projection_.commits.push_back(std::move(add));

  EditorSessionController controller(&backend);
  EditorHistoryModel      model;
  model.setEditorSession(&controller);
  ASSERT_EQ(model.count(), 1);
  EXPECT_EQ(model.data(model.index(0), EditorHistoryModel::DisplayNameRole).toString(),
            QStringLiteral("Add Color Grade"));
  EXPECT_EQ(model.data(model.index(0), EditorHistoryModel::DeltaTextRole).toString(),
            QStringLiteral("Color Grade 2"));
}

TEST(EditorSessionControllerTest, UserWriteIsRejectedWhileAgentHoldsControl) {
  FakeSessionBackend backend;
  backend.state_               = EditorSessionState::Interactive;
  backend.image_load_request_  = ImageLoadRequestId{1};
  backend.identity_.element_id = 1;
  backend.identity_.image_id   = 2;
  EditorSessionController     controller(&backend);
  BackgroundTaskController    tasks;
  InteractionPolicyController policy(&tasks);
  AgentControlOwner           control(&tasks);
  controller.SetInteractionPolicy(&policy);

  ASSERT_EQ(control.TryAcquire(QStringLiteral("claude-code")), AgentControlRefusal::None);
  ASSERT_FALSE(policy.CanChangeStateAsUser());

  // The user write is refused before the session sees it.
  EXPECT_FALSE(controller.submitPatch(QStringLiteral("exposure"),
                                      QStringLiteral("{\"exposure\":0.5}"), true));
  EXPECT_EQ(backend.enqueue_count, 0);
  EXPECT_TRUE(backend.PeekPendingInput().sequences.empty());
  EXPECT_FALSE(controller.actions()->can_undo());
  EXPECT_FALSE(controller.actions()->can_checkout_version());

  // The shared write that the agent commands use still runs.
  std::string error;
  auto        write = alcedo::ParseEditorParameterWrite(
      "exposure", nlohmann::json::parse(R"({"exposure":0.8})"), &error);
  ASSERT_TRUE(write.has_value()) << error;
  EXPECT_FALSE(alcedo::EditorSessionResultIsFailure(
      controller.EnqueueFieldWrite(QStringLiteral("exposure"), std::move(*write), true).kind));
  EXPECT_EQ(backend.enqueue_count, 1);

  // After the agent gives control back, the user write runs again.
  ASSERT_TRUE(control.Release());
  EXPECT_TRUE(policy.CanChangeStateAsUser());
  EXPECT_TRUE(controller.submitPatch(QStringLiteral("exposure"),
                                     QStringLiteral("{\"exposure\":0.6}"), true));
  EXPECT_EQ(backend.enqueue_count, 2);
}

}  // namespace
}  // namespace alcedo::ui
