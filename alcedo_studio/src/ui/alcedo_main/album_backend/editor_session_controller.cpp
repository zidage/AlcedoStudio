//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/editor_session_controller.hpp"

#include <QSettings>
#include <QStringList>
#include <QThread>
#include <QTimer>
#include <QtGlobal>
#include <algorithm>
#include <cstdint>
#include <exception>
#include <optional>
#include <utility>

#include "app/editor_adjustment_context.hpp"
#include "app/editor_panel_projection.hpp"
#include "app/editor_parameter_write.hpp"
#include "app/editor_render_intent.hpp"
#include "app/editor_session_ports.hpp"
#include "app/editor_session_service.hpp"
#include "app/version_name_rules.hpp"
#include "edit/frame_presentation_types.hpp"
#include "edit/input/ai_denoise_error.hpp"
#include "edit/runtime/render_progress.hpp"
#include "edit/operators/utils/color_utils.hpp"
#include "type/hash_type.hpp"
#include "ui/alcedo_main/album_backend/album_catalog.hpp"
#include "ui/alcedo_main/album_backend/editor_node_controller.hpp"
#include "ui/alcedo_main/album_backend/editor_panel_presentation.hpp"
#include "ui/alcedo_main/album_backend/interaction_policy_controller.hpp"
#include "ui/edit_viewer/frame_sink.hpp"
#include "ui/editor_rhi/direct_frame_sink.hpp"
#include "ui/editor_rhi/editor_interaction_controller.hpp"
#include "ui/editor_rhi/editor_viewport_item.hpp"
#include "utils/diagnostics/preview_performance.hpp"

namespace alcedo::ui {
namespace {

constexpr auto   kFilmstripCollapsedKey          = "editor/filmstripCollapsed";
constexpr auto   kFilmstripExpandedHeightKey     = "editor/filmstripExpandedHeight";
constexpr auto   kActiveAdjustmentPanelKey       = "editor/activeAdjustmentPanel";
constexpr auto   kColorProbeEnabledKey           = "editor/colorProbeEnabled";
constexpr auto   kDetailMagnificationKey         = "editor/detailMagnification";
constexpr auto   kDetailViewHeightKey            = "editor/detailViewHeight";
// Floor matches the default expanded dock (minimum scale = current proportion).
// Ceiling is intentionally high: QML clamps live drag to ≤ 50% of the window.
// 168 px leaves an unobstructed thumbnail of about 80 px above the two caption lines (stars and
// file name). A saved smaller height is raised to this value when it is read.
constexpr double kFilmstripExpandedHeightMin     = 168.0;
constexpr double kFilmstripExpandedHeightMax     = 4096.0;
constexpr double kFilmstripExpandedHeightDefault = 168.0;

auto RenderStepToken(alcedo::RenderStep step) -> QString {
  switch (step) {
    case alcedo::RenderStep::ReadRaw:
      return QStringLiteral("read_raw");
    case alcedo::RenderStep::AiDenoise:
      return QStringLiteral("ai_denoise");
    case alcedo::RenderStep::Develop:
      return QStringLiteral("develop");
  }
  return {};
}

auto DevelopGroupToken(alcedo::DevelopGroup group) -> QString {
  switch (group) {
    case alcedo::DevelopGroup::Sensor:
      return QStringLiteral("sensor");
    case alcedo::DevelopGroup::LensAndGeometry:
      return QStringLiteral("lens_and_geometry");
    case alcedo::DevelopGroup::Color:
      return QStringLiteral("color");
    case alcedo::DevelopGroup::ColorGrade:
      return QStringLiteral("color_grade");
    case alcedo::DevelopGroup::Display:
      return QStringLiteral("display");
  }
  return {};
}

/// The QML form of the render progress (DN14): `steps` (the tokens of the steps of the render, in
/// order), `step`, `completed`, `total`, and for `develop` `group`, `gradeIndex`, `gradeCount`.
/// Empty without a progress.
auto RenderProgressToVariant(const std::optional<alcedo::RenderProgress>& progress)
    -> QVariantMap {
  QVariantMap out;
  if (!progress.has_value()) {
    return out;
  }
  QStringList steps;
  if (progress->read_raw) {
    steps.append(RenderStepToken(alcedo::RenderStep::ReadRaw));
  }
  if (progress->ai_denoise) {
    steps.append(RenderStepToken(alcedo::RenderStep::AiDenoise));
  }
  steps.append(RenderStepToken(alcedo::RenderStep::Develop));
  out.insert(QStringLiteral("steps"), steps);
  out.insert(QStringLiteral("step"), RenderStepToken(progress->step));
  out.insert(QStringLiteral("completed"), progress->completed);
  out.insert(QStringLiteral("total"), progress->total);
  if (progress->step == alcedo::RenderStep::Develop) {
    out.insert(QStringLiteral("group"), DevelopGroupToken(progress->group));
    out.insert(QStringLiteral("gradeIndex"), progress->grade_index);
    out.insert(QStringLiteral("gradeCount"), progress->grade_count);
  }
  return out;
}

}  // namespace

EditorSessionController::EditorSessionController(QObject* parent)
    : EditorSessionController(nullptr, parent) {}

EditorSessionController::EditorSessionController(alcedo::IEditorSessionBackend* session_backend,
                                                 QObject*                       parent)
    : QObject(parent), session_backend_(session_backend), actions_(this) {
  connect(&actions_, &EditorActionAvailabilityModel::AvailabilityChanged, this,
          &EditorSessionController::ActionAvailabilityChanged);
  scope_controller_ = std::make_unique<EditorScopeController>(this);
  // The card types whose kernels the scope analyzer has (#1379): every backend has the histogram
  // and the waveform; the Navigator's Overview is in Vulkan and Metal.
  inspect_cards_    = std::make_unique<EditorInspectCardsModel>(
      EditorInspectCardsModel::TypesForScopeMask(scope_controller_->supported_scope_mask()), this);
  // Each photo slot has a scope tap (#1379 step 5); the cards give the mask of each slot.
  const auto apply_scope_masks = [this]() {
    for (int slot = 0; slot < EditorScopeController::kSlotCount; ++slot) {
      scope_controller_->SetScopeMask(inspect_cards_->TargetScopeMask(slot), slot);
    }
  };
  apply_scope_masks();
  connect(inspect_cards_.get(), &EditorInspectCardsModel::ScopeMaskChanged, this,
          apply_scope_masks);
  // The Detail page (#1490) shows its region in a target of its own through this
  // controller; the main view gives the center at which it opens.
  EditorDetailInspector::Dependencies detail_deps;
  detail_deps.registry     = presentation_registry_;
  detail_deps.show_region  = [this](alcedo::PresentationSinkId          target,
                                   const alcedo::ViewportRenderRegion& region) {
    ShowDetailRegion(target, region);
  };
  detail_deps.close_region = [this](alcedo::PresentationSinkId target) { CloseDetailRegion(target); };
  detail_deps.region_error = [this](alcedo::PresentationSinkId target) -> std::string {
    return session_backend_ ? session_backend_->detail_region_error(target) : std::string{};
  };
  detail_deps.visible_center = [this]() -> std::optional<QPointF> {
    auto* interaction =
        qobject_cast<editor_rhi::EditorInteractionController*>(interaction_controller_.data());
    if (interaction == nullptr) {
      return std::nullopt;
    }
    const QRectF visible = interaction->visibleImageRect();
    if (visible.width() <= 0.0 || visible.height() <= 0.0) {
      return std::nullopt;
    }
    return visible.center();
  };
  detail_inspector_ = std::make_unique<EditorDetailInspector>(std::move(detail_deps), this);
  // The magnification and the view height of the Detail page stay across images and restarts.
  // The inspector ignores a stored value out of range.
  {
    const QSettings settings;
    detail_inspector_->setMagnification(
        settings.value(QLatin1String(kDetailMagnificationKey), 1).toInt());
    detail_inspector_->setViewHeight(
        settings.value(QLatin1String(kDetailViewHeightKey), 0.0).toDouble());
  }
  connect(detail_inspector_.get(), &EditorDetailInspector::MagnificationChanged, this, [this]() {
    QSettings{}.setValue(QLatin1String(kDetailMagnificationKey),
                         detail_inspector_->magnification());
  });
  connect(detail_inspector_.get(), &EditorDetailInspector::ViewHeightChanged, this, [this]() {
    QSettings{}.setValue(QLatin1String(kDetailViewHeightKey), detail_inspector_->view_height());
  });
  // The color probe (#1388): the model owns the samples, the scope controller reads their values
  // from the staged frames. A change of image removes the samples.
  color_probe_ = std::make_unique<EditorColorProbeModel>(this);
  color_probe_->SetAvailable(scope_controller_->probe_supported());
  // On or off (#1404) is a preference: it stays across images and restarts.
  color_probe_->SetEnabled(QSettings{}.value(QLatin1String(kColorProbeEnabledKey), true).toBool());
  connect(color_probe_.get(), &EditorColorProbeModel::EnabledChanged, this, [this]() {
    QSettings{}.setValue(QLatin1String(kColorProbeEnabledKey), color_probe_->enabled());
  });
  connect(color_probe_.get(), &EditorColorProbeModel::PointsChanged, scope_controller_.get(),
          [this]() { scope_controller_->SetProbePoints(color_probe_->ProbePoints()); });
  connect(scope_controller_.get(), &EditorScopeController::ProbeReadingsReady, color_probe_.get(),
          [this](int slot, const std::vector<ColorProbeReading>& readings) {
            color_probe_->ApplyReadings(slot, readings);
          });
  connect(scope_controller_.get(), &EditorScopeController::ImageIdentityChanged, color_probe_.get(),
          [this]() { color_probe_->Clear(); });
  curve_histogram_controller_ = std::make_unique<EditorCurveHistogramController>(this);
  connect(curve_histogram_controller_.get(), &EditorCurveHistogramController::RequestChanged, this,
          &EditorSessionController::ApplyCurveHistogramRequest);
  // The samples read their curve inputs from the map of the Tone Curve histogram (#1388).
  connect(curve_histogram_controller_.get(), &EditorCurveHistogramController::InputMapChanged,
          color_probe_.get(),
          [this]() { color_probe_->SetCurveInputMap(curve_histogram_controller_->input_map()); });
  // The eyedroppers (#1458) sample the pipeline through the session backend of the moment. A
  // change of photograph disarms the armed tool: its point is a point of another frame.
  eyedropper_ = std::make_unique<EditorEyedropperController>(this);
  eyedropper_->SetSampleFunction(
      [this](const alcedo::PipelinePointSampleRequest& request, std::string* error) {
        if (!session_backend_) {
          *error = "no editor session";
          return false;
        }
        const auto result = session_backend_->SamplePipelinePoint(
            request.stage, request.grade_id, request.u, request.v, request.sink);
        if (result.kind == alcedo::EditorSessionResultKind::Rejected ||
            result.kind == alcedo::EditorSessionResultKind::Failed) {
          *error = result.message;
          return false;
        }
        return true;
      });
  eyedropper_->SetDevelopSolveFunction(
      [this](const std::array<double, 3>& camera_rgb,
             std::string* error) -> std::optional<alcedo::WhiteBalanceTemperatureTint> {
        if (!session_backend_) {
          *error = "no editor session";
          return std::nullopt;
        }
        return session_backend_->SolveDevelopWhiteBalanceForCameraNeutral(camera_rgb, error);
      });
  connect(scope_controller_.get(), &EditorScopeController::ImageIdentityChanged, eyedropper_.get(),
          [this]() {
            eyedropper_->SetImageIdentity(scope_controller_->image_identity(),
                                          scope_controller_->session_epoch());
          });
  mask_creation_    = std::make_unique<EditorMaskCreationAdapter>(this);
  connect(mask_creation_.get(), &EditorMaskCreationAdapter::maskCreationChanged, this,
          &EditorSessionController::SyncMaskAdjustmentPanel);
  connect(scope_controller_.get(), &EditorScopeController::FrameRequested, this, [this]() {
    if (!session_backend_ || !has_image() ||
        session_backend_->state() != alcedo::EditorSessionState::Interactive) {
      return;
    }
    session_backend_->RequestViewChange(alcedo::EditorRenderReason::ScopeRefresh,
                                        presentation_view_region());
  });
  scope_controller_->SetImageIdentity(image_id(), SessionEpoch());
  curve_histogram_controller_->SetImageIdentity(image_id(), SessionEpoch());
  LoadFilmstripUiPrefs();
  LoadDesktopUiPrefs();
  if (session_backend_) {
    session_backend_->SetGeometryOverlayActive(active_adjustment_panel_ ==
                                               QLatin1String("geometry"));
    SyncIdentityFromBackend();
    ApplyActionAvailability();
  }
  InstallBackendNotifier();
}

EditorSessionController::~EditorSessionController() {
  // The render port may hold the registry past this controller: the viewport sinks and the scope
  // taps go with it.
  detail_inspector_->ReleaseTarget();
  UnregisterPresentationTarget();
  for (int slot = 0; slot < EditorScopeController::kSlotCount; ++slot) {
    presentation_registry_->RemoveTap(scope_controller_->frame_tap(slot));
  }
  if (session_backend_) {
    session_backend_->SetChangeNotifier({});
    session_backend_->SetRenderProgressObserver({});
    session_backend_->SetResultObserver({});
    session_backend_->SetActionAvailabilityObserver({});
  }
}

void EditorSessionController::InstallBackendNotifier() {
  if (!session_backend_) {
    return;
  }
  QPointer<EditorSessionController> self(this);
  session_backend_->SetChangeNotifier([self] {
    if (!self) {
      return;
    }
    if (QThread::currentThread() == self->thread()) {
      self->OnBackendChanged();
      return;
    }
    QMetaObject::invokeMethod(
        self,
        [self] {
          if (self) {
            self->OnBackendChanged();
          }
        },
        Qt::QueuedConnection);
  });
  session_backend_->SetRenderProgressObserver([self] {
    if (!self) {
      return;
    }
    if (QThread::currentThread() == self->thread()) {
      self->OnRenderProgressChanged();
      return;
    }
    QMetaObject::invokeMethod(
        self,
        [self] {
          if (self) {
            self->OnRenderProgressChanged();
          }
        },
        Qt::QueuedConnection);
  });
  // Phase 7A R4: install the session result observer so async SaveFinished /
  // Failed / Rejected outcomes reach QML as correlated HistoryOperationFinished
  // events. ChangeNotifier alone only mirrors state; it does not carry action
  // identity or the exact backend message for the initiating create/branch/checkout.
  session_backend_->SetResultObserver([self](const alcedo::EditorSessionResult& result) {
    if (!self) {
      return;
    }
    if (QThread::currentThread() == self->thread()) {
      self->OnBackendSessionResult(result);
      return;
    }
    QMetaObject::invokeMethod(
        self,
        [self, result] {
          if (self) {
            self->OnBackendSessionResult(result);
          }
        },
        Qt::QueuedConnection);
  });
  session_backend_->SetActionAvailabilityObserver(
      [self](const alcedo::EditorActionAvailability& availability) {
        if (!self) {
          return;
        }
        if (QThread::currentThread() == self->thread()) {
          self->actions_.Apply(availability);
          return;
        }
        QMetaObject::invokeMethod(
            self,
            [self, availability] {
              if (self) {
                self->actions_.Apply(availability);
              }
            },
            Qt::QueuedConnection);
      });
}

void EditorSessionController::SetSessionBackend(alcedo::IEditorSessionBackend* session_backend) {
  if (session_backend_ == session_backend) {
    return;
  }
  if (session_backend_) {
    session_backend_->SetChangeNotifier({});
    session_backend_->SetRenderProgressObserver({});
    session_backend_->SetResultObserver({});
    session_backend_->SetActionAvailabilityObserver({});
  }
  session_backend_ = session_backend;
  if (session_backend_) {
    session_backend_->SetGeometryOverlayActive(active_adjustment_panel_ ==
                                               QLatin1String("geometry"));
    InstallBackendNotifier();
    SyncIdentityFromBackend();
    ApplyActionAvailability();
  } else {
    actions_.Apply({});
  }
  if (scope_controller_) {
    scope_controller_->SetImageIdentity(image_id(), SessionEpoch());
    curve_histogram_controller_->SetImageIdentity(image_id(), SessionEpoch());
  }
  // A new backend has no request yet: show the request of an active consumer on it.
  if (curve_histogram_controller_->request().has_value()) {
    ApplyCurveHistogramRequest();
  }
}

void EditorSessionController::SyncCurveHistogramGrade(
    const alcedo::EditorPanelProjection& projection) {
  // The Tone Curve section shows and writes the curve of the node that the projection read the
  // `curve` field from; its histogram is the input of that Grade's Curve.
  QString grade_node_id;
  for (const auto& field : projection.fields) {
    if (field.field_key == "curve") {
      const auto value = field.source.node_id.Value();
      grade_node_id    = QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
      break;
    }
  }
  curve_histogram_controller_->set_grade_node_id(grade_node_id);
}

void EditorSessionController::SyncEyedropperGrade(const alcedo::EditorPanelProjection& projection) {
  // The Selective Color section shows the bands of the node that the projection read the `hls`
  // field from; the HSL eyedropper samples the HLS input of that node.
  alcedo::NodeId hls_node_id;
  for (const auto& field : projection.fields) {
    if (field.field_key == "hls") {
      hls_node_id = field.source.node_id;
      break;
    }
  }
  eyedropper_->SetGradeHslNodeId(hls_node_id);
}

void EditorSessionController::ApplyCurveHistogramRequest() {
  if (!session_backend_ || !curve_histogram_controller_) {
    return;
  }
  if (const auto request = curve_histogram_controller_->request()) {
    (void)session_backend_->ShowCurveInputHistogram(request->grade_id, request->sink);
  } else {
    (void)session_backend_->HideCurveInputHistogram();
  }
}

void EditorSessionController::SetInteractionPolicy(
    InteractionPolicyController* interaction_policy) {
  if (interaction_policy_ == interaction_policy) {
    return;
  }
  if (interaction_policy_) {
    QObject::disconnect(interaction_policy_connection_);
    interaction_policy_connection_ = {};
  }
  interaction_policy_ = interaction_policy;
  if (interaction_policy_) {
    interaction_policy_connection_ =
        connect(interaction_policy_, &InteractionPolicyController::PolicyChanged, this,
                &EditorSessionController::SyncBackgroundActionRestrictions);
    SyncBackgroundActionRestrictions();
  }
}

void EditorSessionController::SetCopiedPackageAvailable(bool available) {
  if (!session_backend_) {
    return;
  }
  session_backend_->SetCopiedPackageAvailable(available);
  ApplyActionAvailability();
}

void EditorSessionController::SetErrorRecordService(ErrorRecordService* records) {
  error_records_ = records;
}

void EditorSessionController::SetAlbumCatalog(IAlbumCatalog* album_catalog) {
  album_catalog_ = album_catalog;
}

void EditorSessionController::SetMaskThumbnailService(
    std::shared_ptr<alcedo::MaskThumbnailService> service) {
  mask_thumbnail_service_ = std::move(service);
}

void EditorSessionController::NotifyLutResourcesChanged() {
  if (!session_backend_ || !has_image() ||
      session_backend_->state() != alcedo::EditorSessionState::Interactive) {
    return;
  }
  session_backend_->RequestViewChange(alcedo::EditorRenderReason::ResourceChanged,
                                      presentation_view_region());
}

auto EditorSessionController::mask_thumbnail_service() const
    -> std::shared_ptr<alcedo::MaskThumbnailService> {
  return mask_thumbnail_service_;
}

void EditorSessionController::SyncBackgroundActionRestrictions() {
  if (!session_backend_ || !interaction_policy_) {
    return;
  }
  alcedo::EditorBackgroundActionRestrictions restrictions;
  restrictions.blocks_select_image = !interaction_policy_->CanSelectEditorImage();
  restrictions.blocks_paste        = !interaction_policy_->CanPasteAdjustments();
  restrictions.blocks_checkout     = !interaction_policy_->CanCheckoutVersion();
  restrictions.blocks_workspace    = !interaction_policy_->CanSwitchWorkspace();
  session_backend_->SetBackgroundActionRestrictions(restrictions);
  ApplyActionAvailability();
}

auto EditorSessionController::UserStateChangeRefusalText() const -> QString {
  return UserStateChangeRefusal(interaction_policy_);
}

auto EditorSessionController::RejectedResult(const QString& message) const
    -> alcedo::EditorSessionResult {
  alcedo::EditorSessionResult rejected;
  rejected.kind    = alcedo::EditorSessionResultKind::Rejected;
  rejected.state   = session_state();
  rejected.message = message.toStdString();
  return rejected;
}

void EditorSessionController::ApplyActionAvailability() {
  if (!session_backend_) {
    actions_.Apply({});
    return;
  }
  alcedo::EditorActionAvailability availability = session_backend_->action_availability();
  // While an automation agent holds control, the QML projection disables the user actions that
  // change the session state. The backend admission stays as it is: the agent runs the same
  // operations. The editor controls and the viewport tools read the policy themselves, so that
  // the user can still pan and zoom.
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    for (const alcedo::EditorAction action :
         {alcedo::EditorAction::SelectImage, alcedo::EditorAction::Undo, alcedo::EditorAction::Redo,
          alcedo::EditorAction::MoveHead, alcedo::EditorAction::DiscardChanges,
          alcedo::EditorAction::CheckoutVersion, alcedo::EditorAction::CreateRootVersion,
          alcedo::EditorAction::BranchVersion, alcedo::EditorAction::RenameVersion,
          alcedo::EditorAction::RemoveVersion, alcedo::EditorAction::ApplyPaste,
          alcedo::EditorAction::DiscardAndContinue}) {
      auto& decision   = availability.decisions[static_cast<std::size_t>(action)];
      decision.allowed = false;
      decision.reason  = refusal.toStdString();
    }
  }
  actions_.Apply(availability);
}

void EditorSessionController::OnBackendChanged() {
  if (!session_backend_) {
    return;
  }
  SyncIdentityFromBackend();
  SyncViewportIdentity();
  SyncRenderError();
  detail_inspector_->SyncError();
  SyncRenderProgress();
  ApplyActionAvailability();

  const auto state = session_state();
  if (close_in_flight_) {
    if (state == alcedo::EditorSessionState::NoImage ||
        state == alcedo::EditorSessionState::Failed ||
        state == alcedo::EditorSessionState::RetainedImageFailure ||
        state == alcedo::EditorSessionState::ShuttingDown) {
      SetCloseInFlight(false);
    }
  }
  if (persist_in_flight_) {
    if (state == alcedo::EditorSessionState::Saving ||
        state == alcedo::EditorSessionState::Switching) {
      persist_observed_saving_ = true;
    } else if (persist_observed_saving_ || state == alcedo::EditorSessionState::Failed ||
               state == alcedo::EditorSessionState::RetainedImageFailure ||
               state == alcedo::EditorSessionState::NoImage ||
               state == alcedo::EditorSessionState::ShuttingDown) {
      persist_observed_saving_ = false;
      SetPersistInFlight(false);
    }
  }

  // Interactive FrameReady no longer NotifyChange, so this path does not run
  // on pointer moves. Authoritative snapshot publish still happens here after
  // Release, image/node switch, Undo/Redo, error, and parameter normalization.
  // Typed panel values are copied at the owner boundary; stale session
  // generations are dropped here.
  const auto projection = session_backend_->panel_projection();
  const auto epoch      = static_cast<std::uint64_t>(SessionEpoch());
  if (alcedo::EditorPanelProjectionIsCurrent(projection, epoch)) {
    QVariantMap panel_snapshot;
    if (projection.session_generation != last_applied_panel_generation_) {
      panel_snapshot = PanelProjectionToVariantMap(projection);
    } else {
      panel_snapshot = adjustment_snapshot_;
      (void)ApplyPanelProjectionToSnapshotMap(projection, epoch, &panel_snapshot);
    }
    last_applied_panel_generation_ = projection.session_generation;
    SyncCurveHistogramGrade(projection);
    SyncEyedropperGrade(projection);
    if (panel_snapshot != adjustment_snapshot_) {
      adjustment_snapshot_ = std::move(panel_snapshot);
      if (!suppress_snapshot_publish_) {
        emit AdjustmentSnapshotChanged();
        SyncAlbumHdrFlagFromSnapshot();
      }
    }
  }
  SyncViewportDisplayConfig();
  if (mask_creation_) {
    if (!has_image()) {
      mask_creation_->OnImageClosed();
    } else {
      mask_creation_->SyncFromSession();
    }
  }
  SyncComparisonAdjustmentPanel();
  emit       StateChanged();
  PublishRenderProgressIfChanged();
  // Phase 7A R2: emit the dedicated history signal only when the backend's
  // monotonic history_revision advances. Render-busy, frame-ready, preview,
  // progress, viewport, and task-detail notifications leave the revision
  // unchanged, so EditorHistoryModel no longer projects on every renderer
  // event. Settled commits, head moves, Version ref changes, image open/close,
  // and recovery each bump the revision once and trigger exactly one
  // projection.
  const auto history_revision = session_backend_->history_revision();
  if (history_revision != last_history_revision_) {
    last_history_revision_ = history_revision;
    SyncAlbumEditStateFromHistory();
    emit HistoryChanged();
  }
}

void EditorSessionController::SyncRenderError() {
  const auto  current = session_backend_ ? session_backend_->render_error() : std::nullopt;
  QVariantMap error;
  if (current.has_value()) {
    error = ErrorRecordVariant(*current);
  }
  if (error == render_error_) {
    return;
  }
  render_error_ = std::move(error);
  emit RenderErrorChanged();
  if (current.has_value() && error_records_ != nullptr) {
    // The AI Denoise alert of the viewport shows the AI Denoise records itself (DN7).
    const auto category   = current->category;
    const bool ai_denoise = category == alcedo::ErrorCategory::AiDenoiseModelNotInstalled ||
                            category == alcedo::ErrorCategory::AiDenoiseDeviceTooSlow ||
                            category == alcedo::ErrorCategory::AiDenoiseRunFailed ||
                            category == alcedo::ErrorCategory::AiDenoiseSensorNotSupported;
    error_records_->Report(*current, ai_denoise ? FunctionErrorDisplay::ReportingPath
                                                : FunctionErrorDisplay::ServiceMessage);
  }
}

void EditorSessionController::SyncRenderProgress() {
  auto progress = RenderProgressToVariant(
      session_backend_ ? session_backend_->render_progress() : std::nullopt);
  if (progress == render_progress_) {
    return;
  }
  render_progress_ = std::move(progress);
  emit RenderProgressChanged();
}

void EditorSessionController::OnRenderProgressChanged() {
  SyncRenderProgress();
  PublishRenderProgressIfChanged();
}

auto EditorSessionController::active() const -> bool {
  // Workspace membership: true for empty editor as well as loading/interactive.
  // Backend NoImage is still an active editor session until Close/Finalize.
  return active_;
}

auto EditorSessionController::has_image() const -> bool {
  if (session_backend_) {
    // The backend may keep the current identity while an asynchronous close
    // checkpoint finishes.  The workspace route has already left the editor
    // at that point, so do not expose the stale image to QML controls.
    return active_ && session_backend_->has_image();
  }
  return active_ && element_id_ > 0 && image_id_ > 0;
}

auto EditorSessionController::has_pending_recovery() const -> bool {
  return session_backend_ != nullptr && session_backend_->has_pending_recovery();
}

auto EditorSessionController::close_in_flight() const -> bool { return close_in_flight_; }

void EditorSessionController::SetCloseInFlight(bool in_flight) {
  if (close_in_flight_ == in_flight) {
    return;
  }
  close_in_flight_ = in_flight;
}

auto EditorSessionController::persist_in_flight() const -> bool { return persist_in_flight_; }

void EditorSessionController::SetPersistInFlight(bool in_flight) {
  if (persist_in_flight_ == in_flight) {
    return;
  }
  persist_in_flight_ = in_flight;
}

auto EditorSessionController::element_id() const -> uint {
  if (session_backend_) {
    return session_backend_->identity().element_id;
  }
  return element_id_;
}

auto EditorSessionController::image_id() const -> uint {
  if (session_backend_) {
    return session_backend_->identity().image_id;
  }
  return image_id_;
}

auto EditorSessionController::SessionEpoch() const -> qulonglong {
  if (session_backend_) {
    return static_cast<qulonglong>(session_backend_->active_image_load_request().value);
  }
  return session_generation_;
}

auto EditorSessionController::viewport_identity_key() const -> QString {
  return QStringLiteral("%1:%2:%3").arg(image_id()).arg(SessionEpoch()).arg(active_ ? 1 : 0);
}

auto EditorSessionController::session_state() const -> alcedo::EditorSessionState {
  if (session_backend_) {
    return session_backend_->state();
  }
  return session_state_;
}

auto EditorSessionController::session_state_name() const -> QString {
  return QString::fromUtf8(alcedo::EditorSessionStateName(session_state()));
}

void EditorSessionController::SyncIdentityFromBackend() {
  if (!session_backend_) {
    return;
  }
  const auto id = session_backend_->identity();
  element_id_   = id.element_id;
  image_id_     = id.image_id;
  session_generation_ =
      static_cast<qulonglong>(session_backend_->active_image_load_request().value);
  session_state_ = session_backend_->state();
  // active_ is workspace membership owned by Open/Close/Finalize, not by
  // backend NoImage vs Loading (empty editor remains active).
  RefreshImageExifDisplay();
}

void EditorSessionController::RefreshImageExifDisplay() {
  if (image_id_ == exif_image_id_ && session_generation_ == exif_session_generation_) {
    return;
  }
  exif_image_id_           = image_id_;
  exif_session_generation_ = session_generation_;
  alcedo::EditorImageExifDisplay display;
  if (image_id_ != 0 && image_exif_reader_) {
    try {
      display = image_exif_reader_(image_id_);
    } catch (...) {
      display = {};
    }
  }
  ApplyImageIdentity(display);
  ApplyExifRowText(alcedo::FormatEditorImageExifDisplay(display));
}

void EditorSessionController::ApplyImageIdentity(const alcedo::EditorImageExifDisplay& display) {
  const auto lens_make    = QString::fromStdString(display.auto_lens_make);
  const auto lens_model   = QString::fromStdString(display.auto_lens_model);
  const auto camera_make  = QString::fromStdString(display.camera_make);
  const auto camera_model = QString::fromStdString(display.camera_model);
  const auto file_name    = QString::fromStdWString(display.file_name);
  const auto exif_lens    = QString::fromStdString(display.lens_model).trimmed();
  if (auto_lens_make_ == lens_make && auto_lens_model_ == lens_model &&
      camera_make_ == camera_make && camera_model_ == camera_model &&
      image_file_name_ == file_name && exif_lens_text_ == exif_lens) {
    return;
  }
  auto_lens_make_  = lens_make;
  auto_lens_model_ = lens_model;
  camera_make_     = camera_make;
  camera_model_    = camera_model;
  image_file_name_ = file_name;
  exif_lens_text_  = exif_lens;
  emit ImageExifChanged();
}

void EditorSessionController::ApplyExifRowText(const alcedo::EditorExifRowText& text) {
  const auto shutter =
      QString::fromUtf8(text.shutter.data(), static_cast<int>(text.shutter.size()));
  const auto iso = QString::fromUtf8(text.iso.data(), static_cast<int>(text.iso.size()));
  const auto aperture =
      QString::fromUtf8(text.aperture.data(), static_cast<int>(text.aperture.size()));
  const auto focal     = QString::fromUtf8(text.focal.data(), static_cast<int>(text.focal.size()));
  const auto line_utf8 = alcedo::FormatEditorImageExifLine(text);
  const auto line      = QString::fromUtf8(line_utf8.data(), static_cast<int>(line_utf8.size()));
  if (exif_line_text_ == line && exif_shutter_text_ == shutter && exif_iso_text_ == iso &&
      exif_aperture_text_ == aperture && exif_focal_text_ == focal) {
    return;
  }
  exif_line_text_     = line;
  exif_shutter_text_  = shutter;
  exif_iso_text_      = iso;
  exif_aperture_text_ = aperture;
  exif_focal_text_    = focal;
  emit ImageExifChanged();
}

void EditorSessionController::ApplyOpenLocal(uint elementId, uint imageId) {
  active_        = true;
  element_id_    = elementId;
  image_id_      = imageId;
  session_state_ = (elementId > 0 && imageId > 0) ? alcedo::EditorSessionState::Loading
                                                  : alcedo::EditorSessionState::NoImage;
  if (elementId > 0 && imageId > 0 &&
      (last_element_id_ != elementId || last_image_id_ != imageId)) {
    last_element_id_ = elementId;
    last_image_id_   = imageId;
    emit LastEditedImageChanged();
  }
  ++session_generation_;
  RefreshImageExifDisplay();
}

void EditorSessionController::ApplyCloseLocal() {
  if (!active_ && element_id_ == 0 && image_id_ == 0 &&
      session_state_ == alcedo::EditorSessionState::NoImage) {
    return;
  }
  active_        = false;
  element_id_    = 0;
  image_id_      = 0;
  session_state_ = alcedo::EditorSessionState::NoImage;
  RefreshImageExifDisplay();
}

void EditorSessionController::SyncViewportIdentity() {
  qulonglong target_image_id   = static_cast<qulonglong>(image_id());
  qulonglong target_generation = SessionEpoch();
  if (session_backend_) {
    if (const auto pending = session_backend_->pending_presentation_target()) {
      target_image_id   = static_cast<qulonglong>(pending->image_id);
      target_generation = static_cast<qulonglong>(pending->image_load_request.value);
    } else if (session_state() == alcedo::EditorSessionState::Saving) {
      // Preserve the Open() pre-stamp until the backend publishes a pending target.
      if (auto* item =
              qobject_cast<editor_rhi::EditorViewportItem*>(presentation_viewport_.data())) {
        if (item->sessionEpoch() > target_generation) {
          target_image_id   = item->imageIdentity();
          target_generation = item->sessionEpoch();
        }
      }
    }
  }
  if (scope_controller_) {
    scope_controller_->SetImageIdentity(target_image_id, target_generation);
    curve_histogram_controller_->SetImageIdentity(target_image_id, target_generation);
  }
  const bool presentation_active =
      target_image_id > 0 &&
      (has_image() || (session_backend_ && session_backend_->pending_presentation_target()));
  // The Detail page shows the same image session (#1490).
  detail_inspector_->SetImageSession(target_image_id, target_generation, presentation_active);
  if (auto* item = qobject_cast<editor_rhi::EditorViewportItem*>(presentation_viewport_.data())) {
    if (presentation_active) {
      item->setImageIdentity(target_image_id);
      item->setSessionEpoch(target_generation);
      // Side B of a comparison is a document of the same image session (#1326 step 3).
      item->setPhotoSlotImageIdentity(1, target_image_id);
      item->setPhotoSlotSessionEpoch(1, target_generation);
    }
  }
}

void EditorSessionController::Open(uint elementId, uint imageId) {
  // Remember the last real image so re-entering the editor from the library can
  // restore it (Phase 4A-Fix). Close/Finalize never touch this; only an explicit
  // clearLastEditedImage() (delete / project switch) forgets it.
  if (elementId > 0 && imageId > 0 &&
      (last_element_id_ != elementId || last_image_id_ != imageId)) {
    last_element_id_ = elementId;
    last_image_id_   = imageId;
    emit LastEditedImageChanged();
  }

  if (session_backend_) {
    // Stamp the viewport before Open/Switch can schedule its worker. Otherwise
    // EnsureSize may publish a generation-0 target and the guaranteed first
    // frame races permanently ahead of the controller's post-call mirror.
    if (elementId > 0 && imageId > 0) {
      const bool same_image = session_backend_->has_image() &&
                              session_backend_->identity().element_id == elementId &&
                              session_backend_->identity().image_id == imageId;
      bool skip_prestamp = false;
      if (session_state() == alcedo::EditorSessionState::Saving) {
        if (auto* item =
                qobject_cast<editor_rhi::EditorViewportItem*>(presentation_viewport_.data())) {
          skip_prestamp =
              item->sessionEpoch() >
              static_cast<qulonglong>(session_backend_->active_image_load_request().value);
        }
      }
      if (!skip_prestamp) {
        const qulonglong presentation_image_id   = static_cast<qulonglong>(imageId);
        const qulonglong presentation_generation = static_cast<qulonglong>(
            session_backend_->active_image_load_request().value + (same_image ? 0 : 1));
        if (scope_controller_) {
          scope_controller_->SetImageIdentity(presentation_image_id, presentation_generation);
          curve_histogram_controller_->SetImageIdentity(presentation_image_id,
                                                        presentation_generation);
        }
        if (auto* item =
                qobject_cast<editor_rhi::EditorViewportItem*>(presentation_viewport_.data())) {
          item->setImageIdentity(presentation_image_id);
          item->setSessionEpoch(presentation_generation);
        }
      }
    }
    if (elementId == 0 || imageId == 0) {
      if (scope_controller_) {
        scope_controller_->SetImageIdentity(0, 0);
        curve_histogram_controller_->SetImageIdentity(0, 0);
      }
      // Empty editor is an explicit persisted close, not a fake image open.
      if (auto* item =
              qobject_cast<editor_rhi::EditorViewportItem*>(presentation_viewport_.data())) {
        item->suspendPresentation();
      }
      session_backend_->Close(/*persist_changes=*/true);
    } else if (session_backend_->has_image() &&
               (session_backend_->identity().element_id != elementId ||
                session_backend_->identity().image_id != imageId)) {
      session_backend_->Switch(elementId, imageId);
    } else {
      session_backend_->Open(elementId, imageId);
    }
    SyncIdentityFromBackend();
    active_ = true;
  } else {
    ApplyOpenLocal(elementId, imageId);
  }

  SyncViewportIdentity();
  emit StateChanged();
}

void EditorSessionController::CheckoutVersion(const QString& versionId) {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    PublishHistoryRejected(QStringLiteral("checkoutVersion"), refusal, versionId);
    return;
  }
  (void)RequestCheckoutVersion(versionId);
}

auto EditorSessionController::RequestCheckoutVersion(const QString& versionId)
    -> alcedo::EditorSessionResult {
  const QString action = QStringLiteral("checkoutVersion");
  if (!session_backend_) {
    return RejectHistoryAction(action, QStringLiteral("Editor session backend is unavailable"),
                               versionId);
  }
  const QString trimmed = versionId.trimmed();
  if (trimmed.isEmpty()) {
    return RejectHistoryAction(action, QStringLiteral("Version id is required"));
  }
  try {
    const auto version_id = alcedo::Hash128::FromString(trimmed.toStdString());
    auto       result     = session_backend_->CheckoutVersion(version_id);
    SyncIdentityFromBackend();
    emit StateChanged();
    PublishHistoryInvokableReturn(action, result, trimmed);
    return result;
  } catch (const std::exception& ex) {
    const QString message = QString::fromUtf8(ex.what()).trimmed();
    return RejectHistoryAction(
        action, message.isEmpty() ? QStringLiteral("Invalid Version id") : message, trimmed);
  }
}

void EditorSessionController::CreateRootVersion(const QString& displayName) {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    PublishHistoryRejected(QStringLiteral("createRootVersion"), refusal);
    return;
  }
  (void)RequestCreateRootVersion(displayName);
}

auto EditorSessionController::RequestCreateRootVersion(const QString& displayName)
    -> alcedo::EditorSessionResult {
  const QString action = QStringLiteral("createRootVersion");
  if (!session_backend_) {
    return RejectHistoryAction(action, QStringLiteral("Editor session backend is unavailable"));
  }
  auto name = alcedo::NormalizeVersionName(displayName.toStdString());
  if (!name.has_value()) {
    return RejectHistoryAction(action, QStringLiteral("Version name is required"));
  }
  auto result = session_backend_->CreateRootVersion(std::move(*name));
  SyncIdentityFromBackend();
  emit StateChanged();
  PublishHistoryInvokableReturn(action, result);
  return result;
}

void EditorSessionController::BranchFromCommit(const QString& commitId,
                                               const QString& displayName) {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    PublishHistoryRejected(QStringLiteral("branchFromCommit"), refusal, commitId);
    return;
  }
  (void)RequestBranchFromCommit(commitId, displayName);
}

auto EditorSessionController::RequestBranchFromCommit(const QString& commitId,
                                                      const QString& displayName)
    -> alcedo::EditorSessionResult {
  const QString action = QStringLiteral("branchFromCommit");
  if (!session_backend_) {
    return RejectHistoryAction(action, QStringLiteral("Editor session backend is unavailable"),
                               commitId);
  }
  const QString trimmed_commit = commitId.trimmed();
  auto          name           = alcedo::NormalizeVersionName(displayName.toStdString());
  if (trimmed_commit.isEmpty()) {
    return RejectHistoryAction(action, QStringLiteral("Commit id is required"));
  }
  if (!name.has_value()) {
    return RejectHistoryAction(action, QStringLiteral("Branch name is required"), trimmed_commit);
  }
  try {
    const auto id     = alcedo::Hash128::FromString(trimmed_commit.toStdString());
    auto       result = session_backend_->BranchFromCommit(id, std::move(*name));
    SyncIdentityFromBackend();
    emit StateChanged();
    PublishHistoryInvokableReturn(action, result, trimmed_commit);
    return result;
  } catch (const std::exception& ex) {
    const QString message = QString::fromUtf8(ex.what()).trimmed();
    return RejectHistoryAction(
        action, message.isEmpty() ? QStringLiteral("Invalid commit id") : message, trimmed_commit);
  }
}

void EditorSessionController::RetrySave() {
  const QString action = QStringLiteral("retrySave");
  if (!session_backend_) {
    PublishHistoryRejected(action, QStringLiteral("Editor session backend is unavailable"));
    return;
  }
  auto result = session_backend_->RetrySave();
  SyncIdentityFromBackend();
  emit StateChanged();
  PublishHistoryInvokableReturn(action, result);
}

void EditorSessionController::DiscardAndContinue() {
  const QString action = QStringLiteral("discardAndContinue");
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    PublishHistoryRejected(action, refusal);
    return;
  }
  if (!session_backend_) {
    PublishHistoryRejected(action, QStringLiteral("Editor session backend is unavailable"));
    return;
  }
  auto result = session_backend_->DiscardAndContinue();
  SyncIdentityFromBackend();
  emit StateChanged();
  PublishHistoryInvokableReturn(action, result);
}

void EditorSessionController::Discard() {
  const QString action = QStringLiteral("discard");
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    PublishHistoryRejected(action, refusal);
    return;
  }
  if (!session_backend_) {
    PublishHistoryRejected(action, QStringLiteral("Editor session backend is unavailable"));
    return;
  }
  auto result = session_backend_->Discard();
  SyncIdentityFromBackend();
  emit StateChanged();
  PublishHistoryInvokableReturn(action, result);
}

void EditorSessionController::CancelPendingNavigation() {
  const QString action = QStringLiteral("cancelPendingNavigation");
  if (!session_backend_) {
    PublishHistoryRejected(action, QStringLiteral("Editor session backend is unavailable"));
    return;
  }
  auto result = session_backend_->CancelPendingNavigation();
  SyncIdentityFromBackend();
  emit StateChanged();
  PublishHistoryInvokableReturn(action, result);
}

void EditorSessionController::RenameVersion(const QString& versionId, const QString& displayName) {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    PublishHistoryRejected(QStringLiteral("renameVersion"), refusal, versionId);
    return;
  }
  (void)RequestRenameVersion(versionId, displayName);
}

auto EditorSessionController::RequestRenameVersion(const QString& versionId,
                                                   const QString& displayName)
    -> alcedo::EditorSessionResult {
  const QString action = QStringLiteral("renameVersion");
  if (!session_backend_) {
    return RejectHistoryAction(action, QStringLiteral("Editor session backend is unavailable"),
                               versionId);
  }
  const QString trimmed = versionId.trimmed();
  auto          name    = alcedo::NormalizeVersionName(displayName.toStdString());
  if (trimmed.isEmpty()) {
    return RejectHistoryAction(action, QStringLiteral("Version id is required"));
  }
  if (!name.has_value()) {
    return RejectHistoryAction(action, QStringLiteral("Version name is required"), trimmed);
  }
  try {
    const auto id     = alcedo::Hash128::FromString(trimmed.toStdString());
    auto       result = session_backend_->RenameVersion(id, std::move(*name));
    emit       StateChanged();
    PublishHistoryInvokableReturn(action, result, trimmed);
    return result;
  } catch (const std::exception& ex) {
    const QString message = QString::fromUtf8(ex.what()).trimmed();
    return RejectHistoryAction(
        action, message.isEmpty() ? QStringLiteral("Invalid Version id") : message, trimmed);
  }
}

void EditorSessionController::RemoveVersion(const QString& versionId) {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    PublishHistoryRejected(QStringLiteral("removeVersion"), refusal, versionId);
    return;
  }
  (void)RequestRemoveVersion(versionId);
}

auto EditorSessionController::RequestRemoveVersion(const QString& versionId)
    -> alcedo::EditorSessionResult {
  const QString action = QStringLiteral("removeVersion");
  if (!session_backend_) {
    return RejectHistoryAction(action, QStringLiteral("Editor session backend is unavailable"),
                               versionId);
  }
  const QString trimmed = versionId.trimmed();
  if (trimmed.isEmpty()) {
    return RejectHistoryAction(action, QStringLiteral("Version id is required"));
  }
  try {
    const auto id     = alcedo::Hash128::FromString(trimmed.toStdString());
    auto       result = session_backend_->RemoveVersion(id);
    emit       StateChanged();
    PublishHistoryInvokableReturn(action, result, trimmed);
    return result;
  } catch (const std::exception& ex) {
    const QString message = QString::fromUtf8(ex.what()).trimmed();
    return RejectHistoryAction(
        action, message.isEmpty() ? QStringLiteral("Invalid Version id") : message, trimmed);
  }
}

void EditorSessionController::Undo() {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    PublishHistoryRejected(QStringLiteral("undo"), refusal);
    return;
  }
  (void)RequestUndo();
}

void EditorSessionController::Redo() {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    PublishHistoryRejected(QStringLiteral("redo"), refusal);
    return;
  }
  (void)RequestRedo();
}

auto EditorSessionController::RequestUndo() -> alcedo::EditorSessionResult {
  return RequestUndoRedo(true);
}

auto EditorSessionController::RequestRedo() -> alcedo::EditorSessionResult {
  return RequestUndoRedo(false);
}

auto EditorSessionController::RequestUndoRedo(bool undo) -> alcedo::EditorSessionResult {
  const QString action = undo ? QStringLiteral("undo") : QStringLiteral("redo");
  if (!session_backend_) {
    alcedo::EditorSessionResult rejected;
    rejected.kind    = alcedo::EditorSessionResultKind::Rejected;
    rejected.message = "Editor session backend is unavailable";
    PublishHistoryRejected(action, QString::fromStdString(rejected.message));
    return rejected;
  }
  auto result = undo ? session_backend_->Undo() : session_backend_->Redo();
  emit StateChanged();
  PublishHistoryInvokableReturn(action, result);
  return result;
}

auto EditorSessionController::SubmitRenameColorGrade(const alcedo::NodeId& node_id,
                                                     std::string           display_name)
    -> alcedo::EditorSessionResult {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    return RejectedResult(refusal);
  }
  if (!session_backend_) {
    alcedo::EditorSessionResult result;
    result.kind    = alcedo::EditorSessionResultKind::Rejected;
    result.state   = session_state();
    result.message = "Editor session backend is unavailable";
    return result;
  }
  return session_backend_->RenameColorGrade(node_id, std::move(display_name));
}

auto EditorSessionController::SubmitSetColorGradeDeletionProtected(
    const alcedo::NodeId& node_id, bool deletion_protected) -> alcedo::EditorSessionResult {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    return RejectedResult(refusal);
  }
  if (!session_backend_) {
    alcedo::EditorSessionResult result;
    result.kind    = alcedo::EditorSessionResultKind::Rejected;
    result.state   = session_state();
    result.message = "Editor session backend is unavailable";
    return result;
  }
  return session_backend_->SetColorGradeDeletionProtected(node_id, deletion_protected);
}

auto EditorSessionController::SubmitSetColorGradeEnabled(const alcedo::NodeId& node_id,
                                                         bool enabled)
    -> alcedo::EditorSessionResult {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    return RejectedResult(refusal);
  }
  return RequestSetColorGradeEnabled(node_id, enabled);
}

auto EditorSessionController::RequestSetColorGradeEnabled(const alcedo::NodeId& node_id,
                                                          bool                  enabled)
    -> alcedo::EditorSessionResult {
  if (!session_backend_) {
    alcedo::EditorSessionResult result;
    result.kind    = alcedo::EditorSessionResultKind::Rejected;
    result.state   = session_state();
    result.message = "Editor session backend is unavailable";
    return result;
  }
  return session_backend_->SetColorGradeEnabled(node_id, enabled);
}

auto EditorSessionController::SubmitNodeGraphTopologyEdit(
    const alcedo::NodeGraphTopologyChange& change) -> alcedo::EditorSessionResult {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    return RejectedResult(refusal);
  }
  if (!session_backend_) {
    alcedo::EditorSessionResult result;
    result.kind    = alcedo::EditorSessionResultKind::Rejected;
    result.state   = session_state();
    result.message = "Editor session backend is unavailable";
    return result;
  }
  return session_backend_->EditNodeGraph(change);
}

auto EditorSessionController::SubmitInsertColorGradeAtTop(
    const alcedo::NodeId& new_id, const alcedo::NodeId& expected_predecessor_id)
    -> alcedo::EditorSessionResult {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    return RejectedResult(refusal);
  }
  if (!session_backend_) {
    alcedo::EditorSessionResult result;
    result.kind    = alcedo::EditorSessionResultKind::Rejected;
    result.state   = session_state();
    result.message = "Editor session backend is unavailable";
    return result;
  }
  return session_backend_->InsertColorGradeAtTop(new_id, expected_predecessor_id);
}

auto EditorSessionController::SubmitRemoveColorGradeAndBridge(const alcedo::NodeId& node_id)
    -> alcedo::EditorSessionResult {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    return RejectedResult(refusal);
  }
  if (!session_backend_) {
    alcedo::EditorSessionResult result;
    result.kind    = alcedo::EditorSessionResultKind::Rejected;
    result.state   = session_state();
    result.message = "Editor session backend is unavailable";
    return result;
  }
  return session_backend_->RemoveColorGradeAndBridge(node_id);
}

void EditorSessionController::MoveHeadToCommit(const QString& commitId) {
  const QString action = QStringLiteral("moveHeadToCommit");
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    PublishHistoryRejected(action, refusal, commitId);
    return;
  }
  if (!session_backend_) {
    PublishHistoryRejected(action, QStringLiteral("Editor session backend is unavailable"),
                           commitId);
    return;
  }
  const QString trimmed = commitId.trimmed();
  if (trimmed.isEmpty()) {
    PublishHistoryRejected(action, QStringLiteral("Commit id is required"));
    return;
  }
  try {
    const auto id     = alcedo::Hash128::FromString(trimmed.toStdString());
    auto       result = session_backend_->MoveHeadToCommit(id);
    SyncIdentityFromBackend();
    emit StateChanged();
    PublishHistoryInvokableReturn(action, result, trimmed);
  } catch (const std::exception& ex) {
    const QString message = QString::fromUtf8(ex.what()).trimmed();
    PublishHistoryRejected(
        action, message.isEmpty() ? QStringLiteral("Invalid commit id") : message, trimmed);
  }
}

void EditorSessionController::ApplyPublishedHistory(
    const EditorHistoryOperationPublisher::Published& published) {
  Q_UNUSED(published);
  // lastHistory* getters read history_ops_.last_published(); notify QML once.
  emit HistoryOperationFinished();
}

void EditorSessionController::PublishHistoryRejected(const QString& action, const QString& message,
                                                     const QString& selected_id) {
  const auto operation_id = history_ops_.AllocateOperationId();
  ApplyPublishedHistory(history_ops_.PublishRejected(operation_id, action, message, selected_id));
}

auto EditorSessionController::RejectHistoryAction(const QString& action, const QString& message,
                                                  const QString& selected_id)
    -> alcedo::EditorSessionResult {
  PublishHistoryRejected(action, message, selected_id);
  alcedo::EditorSessionResult rejected;
  rejected.kind    = alcedo::EditorSessionResultKind::Rejected;
  rejected.state   = session_state();
  rejected.message = message.toStdString();
  return rejected;
}

void EditorSessionController::PublishHistoryInvokableReturn(
    const QString& action, const alcedo::EditorSessionResult& result, const QString& selected_id) {
  const auto operation_id = history_ops_.AllocateOperationId();
  ApplyPublishedHistory(
      history_ops_.PublishInvokableReturn(operation_id, action, result, selected_id));
}

void EditorSessionController::OnBackendSessionResult(const alcedo::EditorSessionResult& result) {
  const bool failed = result.kind == alcedo::EditorSessionResultKind::Rejected ||
                      result.kind == alcedo::EditorSessionResultKind::Failed;
  if (failed && (close_in_flight_ || persist_in_flight_)) {
    if (!result.message.empty()) {
      if (close_in_flight_) {
        close_error_ = QString::fromStdString(result.message);
      }
      if (persist_in_flight_) {
        persist_error_ = QString::fromStdString(result.message);
      }
    }
    SetCloseInFlight(false);
    persist_observed_saving_ = false;
    SetPersistInFlight(false);
    emit StateChanged();
  } else if (persist_in_flight_ && persist_operation_id_ != 0 &&
             result.operation_id == persist_operation_id_ &&
             alcedo::EditorSessionResultIsTerminal(result.kind)) {
    // The persist's own terminal result is authoritative. State notifications
    // are queued and read live state, so a fast checkpoint can return to
    // Interactive before the Saving transition is ever observed here.
    persist_observed_saving_ = false;
    SetPersistInFlight(false);
    emit StateChanged();
  }
  emit SessionResultObserved(result);
  if (failed && session_backend_ &&
      (result.adjustment_field == "geometry_transform" ||
       result.adjustment_field == "crop_rotate") &&
      result.identity.element_id == session_backend_->identity().element_id &&
      result.identity.image_id == session_backend_->identity().image_id) {
    OnBackendChanged();
    emit GeometryAdjustmentRejected(QString::fromStdString(result.message));
  }
  auto published = history_ops_.CorrelateObservedResult(result);
  if (!published.has_value()) {
    return;
  }
  SyncIdentityFromBackend();
  ApplyPublishedHistory(*published);
}

void EditorSessionController::Close() {
  if (scope_controller_) {
    scope_controller_->SetImageIdentity(0, 0);
    curve_histogram_controller_->SetImageIdentity(0, 0);
  }
  if (scope_controller_) {
    scope_controller_->Shutdown();
  }
  if (!active_ && element_id_ == 0 && image_id_ == 0 &&
      session_state_ == alcedo::EditorSessionState::NoImage) {
    return;
  }
  if (session_backend_) {
    if (auto* item = qobject_cast<editor_rhi::EditorViewportItem*>(presentation_viewport_.data())) {
      item->suspendPresentation();
    }
    SyncAlbumHdrFlagFromSnapshot();
    session_backend_->Close(/*persist_changes=*/true);
    SyncIdentityFromBackend();
  } else {
    ApplyCloseLocal();
  }
  active_ = false;
  emit StateChanged();
}

void EditorSessionController::Shutdown() {
  detail_inspector_->ReleaseTarget();
  if (scope_controller_) {
    scope_controller_->SetImageIdentity(0, 0);
    curve_histogram_controller_->SetImageIdentity(0, 0);
  }
  if (scope_controller_) {
    scope_controller_->Shutdown();
  }
  if (session_backend_) {
    if (auto* item = qobject_cast<editor_rhi::EditorViewportItem*>(presentation_viewport_.data())) {
      item->suspendPresentation();
    }
    session_backend_->Shutdown();
    SyncIdentityFromBackend();
  } else {
    ApplyCloseLocal();
    session_state_ = alcedo::EditorSessionState::ShuttingDown;
  }
  active_ = false;
  emit StateChanged();
}

void EditorSessionController::Finalize(bool persistChanges) {
  // Explicit close path for application/project lifecycle and empty-editor
  // transitions. Ordinary workspace routing keeps the session and calls
  // PersistCurrentImage so re-entry stays immediate.
  // The navigation layer releases guards only after save and render-idle both
  // complete, so keep presentation available for the in-flight handoff.
  if (!session_backend_) {
    if (scope_controller_) {
      scope_controller_->SetImageIdentity(0, 0);
      curve_histogram_controller_->SetImageIdentity(0, 0);
      scope_controller_->Shutdown();
    }
    Close();
    return;
  }

  if (persistChanges && close_in_flight_) {
    emit StateChanged();
    return;
  }

  close_error_.clear();
  if (persistChanges) {
    SyncAlbumHdrFlagFromSnapshot();
  }

  const auto result = session_backend_->Close(persistChanges);
  SyncIdentityFromBackend();

  if (result.kind == alcedo::EditorSessionResultKind::Rejected) {
    if (!result.message.empty()) {
      close_error_ = QString::fromStdString(result.message);
    }
    emit StateChanged();
    return;
  }

  active_ = false;

  const bool close_waiting =
      result.kind == alcedo::EditorSessionResultKind::SaveStarted ||
      (result.kind == alcedo::EditorSessionResultKind::Accepted && session_backend_->has_image());
  SetCloseInFlight(close_waiting);

  // Synchronous close can drop presentation now. Async SaveStarted or a queued
  // owner-thread Close keeps the viewport until the backend publishes NoImage.
  if (result.kind != alcedo::EditorSessionResultKind::SaveStarted && !close_waiting) {
    if (scope_controller_) {
      scope_controller_->SetImageIdentity(0, 0);
      curve_histogram_controller_->SetImageIdentity(0, 0);
      scope_controller_->Shutdown();
    }
    if (auto* item = qobject_cast<editor_rhi::EditorViewportItem*>(presentation_viewport_.data())) {
      item->suspendPresentation();
    }
  }
  emit StateChanged();
}

void EditorSessionController::PersistCurrentImage() {
  if (!session_backend_ || close_in_flight_ || persist_in_flight_ || !has_image()) {
    return;
  }
  persist_error_.clear();
  persist_observed_saving_ = false;
  const auto result        = session_backend_->PersistCurrentImage();
  if (result.kind == alcedo::EditorSessionResultKind::Rejected ||
      result.kind == alcedo::EditorSessionResultKind::Failed) {
    if (!result.message.empty()) {
      persist_error_ = QString::fromStdString(result.message);
    }
    emit StateChanged();
    return;
  }
  const auto state = session_backend_->state();
  if (result.kind == alcedo::EditorSessionResultKind::SaveStarted ||
      state == alcedo::EditorSessionState::Saving ||
      state == alcedo::EditorSessionState::Switching) {
    persist_observed_saving_ = true;
  }
  const bool persist_waiting =
      result.kind == alcedo::EditorSessionResultKind::SaveStarted ||
      state == alcedo::EditorSessionState::Saving ||
      state == alcedo::EditorSessionState::Switching ||
      (result.kind == alcedo::EditorSessionResultKind::Accepted &&
       result.message == "Editor session command queued");
  persist_operation_id_ = persist_waiting ? result.operation_id : 0;
  SetPersistInFlight(persist_waiting);
  emit StateChanged();
}

auto EditorSessionController::last_error() const -> QString {
  if (!close_error_.isEmpty()) {
    return close_error_;
  }
  if (!persist_error_.isEmpty()) {
    return persist_error_;
  }
  if (!session_backend_) {
    return {};
  }
  return QString::fromUtf8(session_backend_->last_error().c_str());
}

void EditorSessionController::clearLastEditedImage() {
  if (last_element_id_ == 0 && last_image_id_ == 0) {
    return;
  }
  last_element_id_ = 0;
  last_image_id_   = 0;
  emit LastEditedImageChanged();
}

void EditorSessionController::restoreLastEditedImage(uint elementId, uint imageId) {
  if (elementId == 0 || imageId == 0 || last_element_id_ != 0 || last_image_id_ != 0) {
    return;
  }
  last_element_id_ = elementId;
  last_image_id_   = imageId;
  emit LastEditedImageChanged();
}

void EditorSessionController::bindPresentationViewport(QObject* viewportItem) {
  if (presentation_viewport_ == viewportItem) {
    return;
  }
  if (presented_geometry_connection_) {
    QObject::disconnect(presented_geometry_connection_);
    presented_geometry_connection_ = {};
  }
  if (photo_slot_geometry_connection_) {
    QObject::disconnect(photo_slot_geometry_connection_);
    photo_slot_geometry_connection_ = {};
  }
  if (presentation_suspended_connection_) {
    QObject::disconnect(presentation_suspended_connection_);
    presentation_suspended_connection_ = {};
  }
  if (mask_coverage_lost_connection_) {
    QObject::disconnect(mask_coverage_lost_connection_);
    mask_coverage_lost_connection_ = {};
  }
  if (viewport_destroyed_connection_) {
    QObject::disconnect(viewport_destroyed_connection_);
    viewport_destroyed_connection_ = {};
  }
  // The frame in flight to the previous viewport completes before its target goes.
  UnregisterPresentationTarget();
  presentation_viewport_ = viewportItem;
  if (auto* item = qobject_cast<editor_rhi::EditorViewportItem*>(viewportItem)) {
    // The viewport item names its target (#1326); the scope observes it.
    const auto target_id =
        static_cast<alcedo::PresentationSinkId>(reinterpret_cast<std::uintptr_t>(item));
    RegisterPresentationTarget(
        target_id,
        PresentationTarget{.frame_sink                = item->frameSink(),
                           .mask_coverage_sink        = item->maskCoverageSink(),
                           .detail_mask_coverage_sink = item->detailMaskCoverageSink()},
        /*observe_scope=*/true);
    RegisterComparisonTarget(item);
    viewport_destroyed_connection_ =
        connect(item, &QObject::destroyed, this, [this, target_id] {
          if (presentation_target_id_ == target_id) {
            UnregisterPresentationTarget();
          }
        });
    SyncViewportIdentity();
    photo_slot_geometry_connection_ =
        connect(item, &editor_rhi::EditorViewportItem::PresentedFrameGeometryChanged, this,
                [this, item](int slot) { OnPhotoSlotGeometryChanged(item, slot); });
    SyncViewportDisplayConfig();
    // Forward the presented frame's resolved geometry to the interaction
    // controller so Mask pointer mapping shares the displayed frame's
    // reference space. The connection resolves the interaction controller at
    // fire time; an unbound interaction simply skips the update.
    presented_geometry_connection_ =
        connect(item, &editor_rhi::EditorViewportItem::PresentedMaskGeometryChanged, this,
                [this, item] {
                  auto* interaction =
                      qobject_cast<editor_rhi::EditorInteractionController*>(
                          interaction_controller_.data());
                  if (interaction != nullptr) {
                    interaction->setDisplayedMaskGeometry(item->presentedMaskGeometry());
                  }
                  // The Detail page measures its region in edited pixels (#1490).
                  const auto& edit = item->presentedMaskGeometry().edit_extent;
                  detail_inspector_->SetEditExtent(QSize(static_cast<int>(edit.width),
                                                         static_cast<int>(edit.height)));
                });
    // A minimized window refuses frames without rendering them; the backend
    // renders the current state again when the viewport is shown.
    presentation_suspended_connection_ =
        connect(item, &editor_rhi::EditorViewportItem::PresentationSuspendedChanged, this,
                [this, item] {
                  if (session_backend_) {
                    session_backend_->SetPresentationSuspended(item->presentationSuspended());
                  }
                });
    // A QRhi release (for example the window moved to another display) dropped the displayed
    // coverage while the preview state stayed Current (#514): present the newest request again.
    mask_coverage_lost_connection_ =
        connect(item, &editor_rhi::EditorViewportItem::MaskCoverageDisplayLost, this, [this] {
          if (!session_backend_) {
            return;
          }
          QPointer<EditorSessionController> self(this);
          (void)session_backend_->PresentMaskCoverageAgain([self](EditorMaskCoverageResult result) {
            QMetaObject::invokeMethod(
                self,
                [self, result = std::move(result)]() mutable {
                  if (self && result.outcome != EditorMaskCoverageOutcome::Rejected) {
                    emit self->MaskCoveragePresentedAgain(std::move(result));
                  }
                },
                Qt::QueuedConnection);
          });
        });
    // Stamp a stable presentation sink identity for render intents (Phase 5A).
    // DirectFrameSink owns the short scene-graph startup wait when this binding
    // precedes QQuickRhiItem::synchronize().
    if (session_backend_) {
      session_backend_->SetPresentationSuspended(item->presentationSuspended());
      session_backend_->SetPresentationSinkId(
          static_cast<alcedo::PresentationSinkId>(reinterpret_cast<std::uintptr_t>(item)));
    }
  }
  emit PresentationBindingChanged();
}

void EditorSessionController::SyncViewportDisplayConfig() {
  ViewerDisplayConfig config{};
  const QVariantMap   wrapper = adjustment_snapshot_.value(QStringLiteral("odt")).toMap();
  QVariantMap         odt     = wrapper.value(QStringLiteral("odt")).toMap();
  if (odt.isEmpty()) {
    odt = wrapper;
  }

  const QString space = odt.value(QStringLiteral("encoding_space")).toString();
  if (!space.isEmpty()) {
    config.encoding_space = ColorUtils::ColorSpaceFromString(space.toStdString());
  }
  const QString eotf = odt.value(QStringLiteral("encoding_eotf")).toString();
  if (!eotf.isEmpty()) {
    config.encoding_eotf = ColorUtils::EOTFFromString(eotf.toStdString());
  }
  bool        peak_ok = false;
  const float peak    = odt.value(QStringLiteral("peak_luminance")).toFloat(&peak_ok);
  if (peak_ok && std::isfinite(peak)) {
    config.peak_luminance = std::clamp(peak, 100.0f, 10000.0f);
  }
  // The Detail page shows the same encoding (#1490).
  detail_inspector_->SetDisplayConfig(config);
  if (auto* item = qobject_cast<editor_rhi::EditorViewportItem*>(presentation_viewport_.data())) {
    item->setDisplayConfig(config);
  }
}

void EditorSessionController::SyncAlbumHdrFlagFromSnapshot() {
  if (!album_catalog_ || element_id_ == 0 || image_id_ == 0) {
    return;
  }

  const QVariantMap wrapper = adjustment_snapshot_.value(QStringLiteral("odt")).toMap();
  QVariantMap       odt     = wrapper.value(QStringLiteral("odt")).toMap();
  if (odt.isEmpty()) {
    odt = wrapper;
  }
  const QString eotf_text = odt.value(QStringLiteral("encoding_eotf")).toString();
  if (eotf_text.isEmpty()) {
    return;
  }
  const auto eotf   = ColorUtils::EOTFFromString(eotf_text.toStdString());
  const bool is_hdr = eotf == ColorUtils::EOTF::ST2084 || eotf == ColorUtils::EOTF::HLG;
  album_catalog_->PersistImageHdrFlag(static_cast<sl_element_id_t>(element_id_),
                                      static_cast<image_id_t>(image_id_), is_hdr);
}

void EditorSessionController::SyncAlbumEditStateFromHistory() {
  if (!album_catalog_ || !session_backend_ || !has_image() || element_id_ == 0 || image_id_ == 0) {
    return;
  }
  // A closed history (image switch or close in progress) reads as an empty snapshot; the card
  // keeps its last state, which the close checkpoint writes to storage.
  const auto snapshot = session_backend_->history_snapshot();
  if (snapshot.active_version_id == alcedo::version_ref_id_t{}) {
    return;
  }
  std::optional<std::int64_t> edited_at_ns;
  if (snapshot.active_head.has_value()) {
    const auto head = std::find_if(snapshot.commits.begin(), snapshot.commits.end(),
                                   [&snapshot](const alcedo::EditorHistoryCommit& commit) {
                                     return commit.commit_hash == *snapshot.active_head;
                                   });
    if (head == snapshot.commits.end()) {
      return;
    }
    edited_at_ns = static_cast<std::int64_t>(head->created_at_ns);
  }
  QString version_name;
  for (const auto& version : snapshot.versions) {
    if (version.version_id == snapshot.active_version_id) {
      version_name = QString::fromStdString(version.display_name);
      break;
    }
  }
  album_catalog_->SetAlbumItemEditState(static_cast<sl_element_id_t>(element_id_),
                                        static_cast<image_id_t>(image_id_), edited_at_ns,
                                        version_name);
}

void EditorSessionController::updatePresentationTargetSize(int width, int height) {
  if (session_backend_) {
    session_backend_->SetPresentationSize(width, height);
  }
}

void EditorSessionController::bindInteractionController(QObject* interactionController) {
  if (interaction_controller_ == interactionController) {
    return;
  }
  if (interaction_view_change_connection_) {
    QObject::disconnect(interaction_view_change_connection_);
    interaction_view_change_connection_ = {};
  }
  interaction_controller_ = interactionController;

  auto* interaction = qobject_cast<editor_rhi::EditorInteractionController*>(interactionController);
  if (mask_creation_) {
    mask_creation_->bindInteractionItem(interaction);
  }
  if (!interaction) {
    return;
  }
  // A frame may have been presented before this binding; push the stored
  // presented-frame geometry so Mask mapping does not wait for the next frame.
  if (auto* item = qobject_cast<editor_rhi::EditorViewportItem*>(presentation_viewport_.data())) {
    const auto& geometry = item->presentedMaskGeometry();
    if (!geometry.full_reference_extent.Empty()) {
      interaction->setDisplayedMaskGeometry(geometry);
    }
  }
  // viewChangeReported follows viewStateChanged. QML has therefore already
  // updated DirectFrameSink with the matching ROI when this route reads it.
  interaction_view_change_connection_ =
      connect(interaction, &editor_rhi::EditorInteractionController::viewChangeReported, this,
              [this](int kind) { submitViewChange(kind); });
}

void EditorSessionController::unbindPresentationViewport() {
  if (!presentation_viewport_) {
    return;
  }
  if (presented_geometry_connection_) {
    QObject::disconnect(presented_geometry_connection_);
    presented_geometry_connection_ = {};
  }
  if (photo_slot_geometry_connection_) {
    QObject::disconnect(photo_slot_geometry_connection_);
    photo_slot_geometry_connection_ = {};
  }
  if (presentation_suspended_connection_) {
    QObject::disconnect(presentation_suspended_connection_);
    presentation_suspended_connection_ = {};
  }
  if (viewport_destroyed_connection_) {
    QObject::disconnect(viewport_destroyed_connection_);
    viewport_destroyed_connection_ = {};
  }
  if (auto* item = qobject_cast<editor_rhi::EditorViewportItem*>(presentation_viewport_.data())) {
    // Suspended first: a frame in flight that waits for the scene graph fails at once, so the
    // target can go without waiting for the GUI thread.
    item->suspendPresentation();
  }
  UnregisterPresentationTarget();
  presentation_viewport_.clear();
  if (session_backend_) {
    session_backend_->SetPresentationSinkId(0);
    // No viewport is bound; a later binding reports its own suspension.
    session_backend_->SetPresentationSuspended(false);
  }
  emit PresentationBindingChanged();
}

void EditorSessionController::SetWorkspacePresentationActive(bool active) {
  auto* item = qobject_cast<editor_rhi::EditorViewportItem*>(presentation_viewport_.data());
  if (!item) {
    return;
  }
  if (!active) {
    item->suspendPresentation();
    return;
  }
  item->refreshPresentationAvailability();
}

auto EditorSessionController::BindHeadlessPresentationSink(alcedo::IFrameSink* sink, int width,
                                                           int height) -> bool {
  if (session_backend_ == nullptr || sink == nullptr || width <= 0 || height <= 0) {
    return false;
  }
  // The same identity rule as bindPresentationViewport: the sink address names the target.
  const auto id = static_cast<alcedo::PresentationSinkId>(reinterpret_cast<std::uintptr_t>(sink));
  RegisterPresentationTarget(id, PresentationTarget{.frame_sink = sink}, /*observe_scope=*/false);
  session_backend_->SetPresentationSinkId(id);
  session_backend_->SetPresentationSize(width, height);
  emit PresentationBindingChanged();
  return true;
}

auto EditorSessionController::presentation_viewport() const -> QObject* {
  return presentation_viewport_.data();
}

auto EditorSessionController::PresentedSourceExtent() const -> alcedo::Extent2D {
  if (const auto* viewport =
          qobject_cast<const editor_rhi::EditorViewportItem*>(presentation_viewport_.data())) {
    return viewport->presentedMaskGeometry().full_reference_extent;
  }
  const auto* sink = presentation_target_frame_sink();
  return sink ? sink->GetPresentedSourceExtent() : alcedo::Extent2D{};
}

auto EditorSessionController::presentation_frame_sink() const -> alcedo::IFrameSink* {
  return presentation_registry_->FrameSink(presentation_registry_->primary_target());
}

auto EditorSessionController::presentation_target_frame_sink() const -> alcedo::IFrameSink* {
  return presentation_registry_->TargetFrameSink(presentation_registry_->primary_target());
}

auto EditorSessionController::presentation_view_region() const
    -> std::optional<alcedo::ViewportRenderRegion> {
  return presentation_registry_->ViewportRenderRegion(presentation_registry_->primary_target());
}

void EditorSessionController::RegisterPresentationTarget(alcedo::PresentationSinkId id,
                                                         PresentationTarget         target,
                                                         bool observe_scope) {
  UnregisterPresentationTarget();
  if (!presentation_registry_->Register(id, target)) {
    return;
  }
  presentation_target_id_ = id;
  if (observe_scope) {
    presentation_registry_->AddTap(
        id, scope_controller_->frame_tap(EditorScopeController::kPrimarySlot));
  }
  presentation_registry_->SetPrimaryTarget(id);
}

void EditorSessionController::UnregisterPresentationTarget() {
  if (comparison_target_id_ != 0) {
    if (session_backend_) {
      session_backend_->SetComparisonPresentationSinkId(0);
    }
    presentation_registry_->Unregister(std::exchange(comparison_target_id_, 0));
  }
  if (presentation_target_id_ == 0) {
    return;
  }
  presentation_registry_->Unregister(std::exchange(presentation_target_id_, 0));
}

void EditorSessionController::RegisterComparisonTarget(editor_rhi::EditorViewportItem* item) {
  auto*      sink = item->photoSlotFrameSink(1);
  // The same identity rule as the editor target: the sink address names the target.
  const auto id   = static_cast<alcedo::PresentationSinkId>(reinterpret_cast<std::uintptr_t>(sink));
  if (!presentation_registry_->Register(id, PresentationTarget{.frame_sink = sink})) {
    return;
  }
  comparison_target_id_ = id;
  // Side B has its own scope tap (#1379 step 5); it stages nothing while no card follows B.
  presentation_registry_->AddTap(
      id, scope_controller_->frame_tap(EditorScopeController::kComparisonSlot));
  if (session_backend_) {
    session_backend_->SetComparisonPresentationSinkId(id);
  }
}

void EditorSessionController::SetComparisonPresentation(
    bool active, const editor_rhi::ViewportSlotLayout& layout) {
  if (active != comparison_presented_) {
    comparison_presented_ = active;
    // During a comparison each scope card follows its side; after it every card follows the
    // editor target again (#1379 step 5).
    inspect_cards_->SetComparisonActive(active);
    // One image UV probes side A and side B (#1388 step 4).
    color_probe_->SetComparisonActive(active);
    scope_controller_->SetComparisonActive(active);
  }
  if (auto* item = qobject_cast<editor_rhi::EditorViewportItem*>(presentation_viewport_.data())) {
    item->setPhotoSlotLayout(active ? layout : editor_rhi::ViewportSlotLayout{});
  }
}

void EditorSessionController::OnPhotoSlotGeometryChanged(editor_rhi::EditorViewportItem* item,
                                                         int                             slot) {
  auto* interaction =
      qobject_cast<editor_rhi::EditorInteractionController*>(interaction_controller_.data());
  if (interaction == nullptr || item == nullptr) {
    return;
  }
  const bool comparison = session_backend_ && session_backend_->comparison_state().active();
  if (comparison || comparison_presented_ || slot == 1) {
    // Slot 1 follows the view of slot 0 through the geometry of both frames.
    interaction->applyViewStateToViewport(item);
  }
  const bool zoomed = interaction->viewerViewState().allow_detail_patch;
  if (slot == 1 && comparison && zoomed) {
    // The first frame of a pair is a full frame; with both geometries known, the zoomed view
    // renders the detail regions of A and B.
    submitViewChange(static_cast<int>(
        editor_rhi::EditorInteractionController::ViewChangeKind::DetailRefresh));
    return;
  }
  if (slot == 0 && !comparison && std::exchange(detail_after_comparison_, false) && zoomed) {
    // Slot 0 shows the editor document again: its detail region replaces that of side A.
    submitViewChange(static_cast<int>(
        editor_rhi::EditorInteractionController::ViewChangeKind::DetailRefresh));
  }
}

auto EditorSessionController::render_busy() const -> bool {
  // Reflects coordinator diagnostics only — never a pipeline task pointer.
  return session_backend_ && session_backend_->render_busy();
}

auto EditorSessionController::first_frame_time_ms() const -> double {
  return session_backend_ ? session_backend_->first_frame_time_ms() : -1.0;
}

namespace {

auto ReasonName(alcedo::EditorRenderReason reason) -> const char* {
  using R = alcedo::EditorRenderReason;
  switch (reason) {
    case R::InitialFrame:
      return "InitialFrame";
    case R::InteractiveAdjustment:
      return "InteractiveAdjustment";
    case R::SettledAdjustment:
      return "SettledAdjustment";
    case R::ZoomPan:
      return "ZoomPan";
    case R::Resize:
      return "Resize";
    case R::DetailRefresh:
      return "DetailRefresh";
    case R::UndoRedo:
      return "UndoRedo";
    case R::ImageSwitch:
      return "ImageSwitch";
    case R::Retry:
      return "Retry";
    case R::CropRotate:
      return "CropRotate";
    case R::ScopeRefresh:
      return "ScopeRefresh";
    case R::GraphTopologyChanged:
      return "GraphTopologyChanged";
    case R::SettledMaskEdit:
      return "SettledMaskEdit";
    case R::VersionDocumentChanged:
      return "VersionDocumentChanged";
    case R::PastedPipelineDocument:
      return "PastedPipelineDocument";
    case R::ResourceChanged:
      return "ResourceChanged";
    case R::ComparisonClosed:
      return "ComparisonClosed";
    case R::MaskCoverageProbeChanged:
      return "MaskCoverageProbeChanged";
    case R::CurveInputHistogramRequested:
      return "CurveInputHistogramRequested";
    case R::PipelinePointSampleRequested:
      return "PipelinePointSampleRequested";
    case R::ComparisonSourcesChanged:
      return "ComparisonSourcesChanged";
  }
  return "Unknown";
}

auto FrameRoleName(alcedo::FrameRole role) -> const char* {
  switch (role) {
    case alcedo::FrameRole::InteractivePrimary:
      return "InteractivePrimary";
    case alcedo::FrameRole::QualityBase:
      return "QualityBase";
    case alcedo::FrameRole::DetailPatch:
      return "DetailPatch";
  }
  return "Unknown";
}

}  // namespace

void EditorSessionController::PublishRenderProgressIfChanged() {
  if (!session_backend_) {
    if (last_published_render_busy_ || !last_published_inflight_reason_.isEmpty()) {
      last_published_render_busy_ = false;
      last_published_inflight_reason_.clear();
      emit RenderBusyChanged();
      emit RenderDiagnosticsChanged();
    }
    return;
  }
  const bool busy = session_backend_->render_busy();
  const auto diag = session_backend_->render_diagnostics();
  QString    inflight_reason;
  if (diag.inflight_reason) {
    inflight_reason = QString::fromUtf8(ReasonName(*diag.inflight_reason));
  }
  if (busy == last_published_render_busy_ && inflight_reason == last_published_inflight_reason_) {
    return;
  }
  last_published_render_busy_        = busy;
  last_published_inflight_reason_    = std::move(inflight_reason);
  emit RenderBusyChanged();
  emit RenderDiagnosticsChanged();
}

auto EditorSessionController::render_diagnostics() const -> QVariantMap {
  QVariantMap out;
  if (!session_backend_) {
    return out;
  }
  const auto diag = session_backend_->render_diagnostics();
  out.insert(QStringLiteral("hasInflight"), diag.has_inflight);
  out.insert(QStringLiteral("pendingCount"), static_cast<qulonglong>(diag.pending_count));
  out.insert(QStringLiteral("replacedCount"), static_cast<qulonglong>(diag.replaced_count));
  out.insert(QStringLiteral("cancelledCount"), static_cast<qulonglong>(diag.cancelled_count));
  out.insert(QStringLiteral("acceptedCount"), static_cast<qulonglong>(diag.accepted_count));
  out.insert(QStringLiteral("failedCount"), static_cast<qulonglong>(diag.failed_count));
  out.insert(QStringLiteral("readyCount"), static_cast<qulonglong>(diag.ready_count));
  out.insert(QStringLiteral("imageLoadRequestId"),
             static_cast<qulonglong>(diag.image_load_request_id));
  out.insert(QStringLiteral("lastError"), QString::fromUtf8(diag.last_error.c_str()));
  out.insert(QStringLiteral("lastRejectionReason"),
             QString::fromUtf8(diag.last_rejection_reason.c_str()));
  if (diag.inflight_reason) {
    out.insert(QStringLiteral("inflightReason"),
               QString::fromUtf8(ReasonName(*diag.inflight_reason)));
  }
  if (diag.last_rejected_render_reason) {
    out.insert(QStringLiteral("lastRejectedRenderReason"),
               QString::fromUtf8(ReasonName(*diag.last_rejected_render_reason)));
  }
  if (diag.last_ready_frame_role) {
    out.insert(QStringLiteral("lastReadyFrameRole"),
               QString::fromUtf8(FrameRoleName(*diag.last_ready_frame_role)));
  }
  if (diag.last_ready_render_reason) {
    out.insert(QStringLiteral("lastReadyRenderReason"),
               QString::fromUtf8(ReasonName(*diag.last_ready_render_reason)));
  }
  out.insert(QStringLiteral("firstFrameTimeMs"), first_frame_time_ms());
  return out;
}

void EditorSessionController::submitViewChange(int kind) {
  if (!session_backend_ || !has_image()) {
    // No backend (legacy shell) or empty editor: nothing to route. The view
    // state itself already updated in the interaction controller; the viewport
    // re-samples whatever frame it last received.
    return;
  }
  // Map the UI-level ViewChangeKind to a render reason. The interaction
  // controller owns the geometry; this controller owns only the routing seam,
  // so it must not recompute the view transform or read renderer state (D2/D7).
  auto reason = alcedo::EditorRenderReason::ZoomPan;
  switch (static_cast<editor_rhi::EditorInteractionController::ViewChangeKind>(kind)) {
    case editor_rhi::EditorInteractionController::ViewChangeKind::ZoomPan:
      reason = alcedo::EditorRenderReason::ZoomPan;
      break;
    case editor_rhi::EditorInteractionController::ViewChangeKind::Resize:
      reason = alcedo::EditorRenderReason::Resize;
      break;
    case editor_rhi::EditorInteractionController::ViewChangeKind::DetailRefresh:
      reason = alcedo::EditorRenderReason::DetailRefresh;
      break;
  }
  // Only DetailRefresh carries a requested region (the visible viewport ROI).
  // The service drops any region for full-frame reasons, so we read the sink
  // region only when it is meaningful. The sink region is kept current by the
  // interaction controller's applyViewStateToViewport push, which QML runs from
  // onViewStateChanged BEFORE this handler (viewChangeReported is emitted after
  // viewStateChanged), so the region matches the just-applied view (D5).
  std::optional<alcedo::ViewportRenderRegion> region{std::nullopt};
  if (reason == alcedo::EditorRenderReason::DetailRefresh) {
    region = presentation_view_region();
  }
  if (comparison_target_id_ != 0 && session_backend_->comparison_state().active()) {
    // The frame renders both sides of the pair (#1326 step 3): side B has the region of its own
    // photo slot, which follows the view of slot 0 through the geometry of its frame.
    std::optional<alcedo::ViewportRenderRegion> comparison_region{std::nullopt};
    if (reason == alcedo::EditorRenderReason::DetailRefresh) {
      comparison_region = presentation_registry_->ViewportRenderRegion(comparison_target_id_);
    }
    session_backend_->RequestComparisonViewChange(reason, std::move(region),
                                                  std::move(comparison_region));
    return;
  }
  session_backend_->RequestViewChange(reason, std::move(region));
}

void EditorSessionController::ShowDetailRegion(alcedo::PresentationSinkId          target,
                                               const alcedo::ViewportRenderRegion& region) {
  if (session_backend_) {
    (void)session_backend_->ShowDetailRegion(target, region);
  }
}

void EditorSessionController::CloseDetailRegion(alcedo::PresentationSinkId target) {
  if (session_backend_) {
    session_backend_->CloseDetailRegion(target);
  }
}

auto EditorSessionController::can_edit() const -> bool {
  if (session_backend_) {
    return actions_.can_edit();
  }
  return false;
}

auto EditorSessionController::can_discard_current_commit() const -> bool {
  if (session_backend_) {
    return actions_.can_discard_changes();
  }
  return false;
}

bool EditorSessionController::submitWrite(QString fieldKey, alcedo::EditorParameterWrite write,
                                          bool settled) {
  const bool geometry =
      fieldKey == QLatin1String("geometry_transform") || fieldKey == QLatin1String("crop_rotate");
  const QString refusal = UserStateChangeRefusalText();
  const auto    result = refusal.isEmpty()
                             ? EnqueueFieldWrite(std::move(fieldKey), std::move(write), settled)
                             : EnqueueAdjustmentPatch(std::nullopt, settled, refusal.toStdString());
  const bool    accepted = !alcedo::EditorSessionResultIsFailure(result.kind);
  if (!accepted && geometry) {
    emit GeometryAdjustmentRejected(QString::fromStdString(result.message));
  }
  return accepted;
}

auto EditorSessionController::EnqueueFieldWrite(
    QString fieldKey, alcedo::EditorParameterWrite write, bool settled,
    std::optional<alcedo::EditCommitAttribution> attribution) -> alcedo::EditorSessionResult {
  alcedo::EditorAdjustmentPatch patch;
  patch.field_key   = fieldKey.toStdString();
  patch.write       = std::move(write);
  patch.settled     = settled;
  patch.attribution = std::move(attribution);
  if (can_edit() && session_backend_ != nullptr && node_controller_ != nullptr) {
    const auto document = pipeline_document();
    if (!document) {
      return EnqueueAdjustmentPatch(std::nullopt, settled, "Editor document is unavailable");
    }
    std::string error;
    auto        target = alcedo::CompleteSelectedNodeParameterTarget(
        *document,
        alcedo::PanelWriteOwnerNode(*document, node_controller_->selected_node_id(),
                                           patch.field_key),
        patch.field_key, &error);
    if (!target.has_value()) {
      return EnqueueAdjustmentPatch(std::nullopt, settled, std::move(error));
    }
    patch.target = std::move(*target);
  }
  return EnqueueAdjustmentPatch(std::move(patch), settled, {});
}

auto EditorSessionController::EnqueueTargetedFieldWrite(
    alcedo::EditorParameterTarget target, alcedo::EditorParameterWrite write, bool settled,
    std::optional<alcedo::EditCommitAttribution> attribution) -> alcedo::EditorSessionResult {
  auto target_error = alcedo::DescribeEditorParameterTargetError(target, target.field_key);
  if (!target_error.empty()) {
    return EnqueueAdjustmentPatch(std::nullopt, settled, std::move(target_error));
  }
  alcedo::EditorAdjustmentPatch patch;
  patch.field_key   = target.field_key;
  patch.write       = std::move(write);
  patch.settled     = settled;
  patch.attribution = std::move(attribution);
  patch.target      = std::move(target);
  return EnqueueAdjustmentPatch(std::move(patch), settled, {});
}

auto EditorSessionController::SubmitTargetedWrite(const alcedo::EditorParameterTarget& target,
                                                  alcedo::EditorParameterWrite         write,
                                                  bool settled) -> bool {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    return !alcedo::EditorSessionResultIsFailure(
        EnqueueAdjustmentPatch(std::nullopt, settled, refusal.toStdString()).kind);
  }
  auto target_error = alcedo::DescribeEditorParameterTargetError(target, target.field_key);
  if (!target_error.empty()) {
    return !alcedo::EditorSessionResultIsFailure(
        EnqueueAdjustmentPatch(std::nullopt, settled, std::move(target_error)).kind);
  }
  alcedo::EditorAdjustmentPatch patch;
  patch.field_key = target.field_key;
  patch.write     = std::move(write);
  patch.settled   = settled;
  patch.target    = target;
  return !alcedo::EditorSessionResultIsFailure(
      EnqueueAdjustmentPatch(std::move(patch), settled, {}).kind);
}

auto EditorSessionController::selected_node_id() const -> alcedo::NodeId {
  return node_controller_ != nullptr ? node_controller_->selected_node_id() : alcedo::NodeId{};
}

auto EditorSessionController::lut_panel_node_id() const -> alcedo::NodeId {
  return node_controller_ != nullptr
             ? node_controller_->AdjustmentPanelOwnerCandidate(QStringLiteral("lut"))
             : alcedo::NodeId{};
}

auto EditorSessionController::EnqueueAdjustmentPatch(
    std::optional<alcedo::EditorAdjustmentPatch> patch, bool settled, std::string rejection)
    -> alcedo::EditorSessionResult {
  auto* viewport = qobject_cast<editor_rhi::EditorViewportItem*>(presentation_viewport_.data());
  if (!patch.has_value() || !can_edit() || session_backend_ == nullptr) {
    if (settled && viewport) {
      viewport->endInteractivePresentLoop();
    }
    alcedo::EditorSessionResult rejected;
    rejected.kind  = alcedo::EditorSessionResultKind::Rejected;
    rejected.state = session_state();
    if (session_backend_ == nullptr) {
      rejected.message = "Editor session backend is unavailable";
    } else if (!patch.has_value()) {
      rejected.message = std::move(rejection);
    } else {
      rejected.message = session_backend_->action_availability()
                             .For(alcedo::EditorAction::CommitAdjustment)
                             .reason;
    }
    return rejected;
  }
  if (patch->target.owner_kind == alcedo::EditorParameterOwnerKind::Document ||
      patch->field_key == "geometry_transform" || patch->field_key == "crop_rotate") {
    patch->source_extent = PresentedSourceExtent();
  }
  if (viewport) {
    if (settled) {
      viewport->endInteractivePresentLoop();
    } else {
      viewport->beginInteractivePresentLoop();
    }
    viewport->prepareForAdjustmentFrame();
  }
  if (alcedo::diag::PreviewPerformanceEnabled()) {
    patch->qml_write_ns = alcedo::diag::PreviewPerformance::NowNs();
  }
  // An adjustment input hides the Mask range coverage (Mask ranges D12, master plan 10.4).
  if (mask_creation_) {
    mask_creation_->OnAdjustmentInputStarted();
  }
  return session_backend_->EnqueueAdjustmentInput(std::move(*patch));
}

bool EditorSessionController::submitPatch(QString fieldKey, QString paramsJson, bool settled) {
  nlohmann::json parsed;
  try {
    parsed = paramsJson.isEmpty() ? nlohmann::json::object()
                                  : nlohmann::json::parse(paramsJson.toStdString());
  } catch (const std::exception&) {
    return false;
  }
  std::string error;
  auto        write = alcedo::ParseEditorParameterWrite(fieldKey.toStdString(), parsed, &error);
  if (!write.has_value()) {
    if (fieldKey == QLatin1String("geometry_transform") ||
        fieldKey == QLatin1String("crop_rotate")) {
      emit GeometryAdjustmentRejected(QString::fromStdString(error));
    }
    return false;
  }
  return submitWrite(std::move(fieldKey), std::move(*write), settled);
}

QString EditorSessionController::submitGeometryCommand(const QString& command) {
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    return refusal;
  }
  const auto* interaction =
      qobject_cast<const editor_rhi::EditorInteractionController*>(interaction_controller_.data());
  if (interaction == nullptr || interaction->sourceImageWidth() <= 0 ||
      interaction->sourceImageHeight() <= 0) {
    return tr("Image geometry requires source dimensions.");
  }
  const alcedo::Extent2D       source{static_cast<std::uint32_t>(interaction->sourceImageWidth()),
                                      static_cast<std::uint32_t>(interaction->sourceImageHeight())};
  alcedo::EditorParameterWrite write = alcedo::EditorResetCropRotateWrite{};
  if (command == QStringLiteral("geometry.rotate_left") ||
      command == QStringLiteral("geometry.rotate_right")) {
    const auto direction = command == QStringLiteral("geometry.rotate_left")
                               ? alcedo::QuarterTurnDirection::Left
                               : alcedo::QuarterTurnDirection::Right;
    write                = alcedo::EditorRotateImageWrite{direction, source};
  } else if (command == QStringLiteral("geometry.flip_horizontal") ||
             command == QStringLiteral("geometry.flip_vertical")) {
    const auto axis = command == QStringLiteral("geometry.flip_horizontal")
                          ? alcedo::ImageFlipAxis::Horizontal
                          : alcedo::ImageFlipAxis::Vertical;
    write           = alcedo::EditorFlipImageWrite{axis, source};
  } else if (command == QStringLiteral("geometry.swap_aspect")) {
    write = alcedo::EditorSwapCropAspectWrite{source};
  } else if (command == QStringLiteral("geometry.lock_aspect") ||
             command == QStringLiteral("geometry.unlock_aspect")) {
    write = alcedo::EditorSetCropAspectLockWrite{source,
                                                 command == QStringLiteral("geometry.lock_aspect")};
  } else if (command == QStringLiteral("geometry.reset_original_crop")) {
    write = alcedo::EditorResetOriginalCropWrite{source};
  } else if (command != QStringLiteral("geometry.reset_crop_rotate")) {
    return tr("Unknown geometry command.");
  }
  alcedo::EditorParameterTarget target;
  target.owner_kind = alcedo::EditorParameterOwnerKind::Document;
  target.field_key  = "crop_rotate";
  const auto result =
      EnqueueTargetedFieldWrite(std::move(target), std::move(write), true, std::nullopt);
  return alcedo::EditorSessionResultIsFailure(result.kind) ? QString::fromStdString(result.message)
                                                           : QString{};
}

bool EditorSessionController::enqueueNodeSwitchBoundary() {
  if (session_backend_ == nullptr || !can_edit()) {
    return false;
  }
  const auto result = session_backend_->EnqueuePendingInputBoundary(
      alcedo::EditorPendingInputBoundaryKind::NodeSwitch);
  return result.kind != alcedo::EditorSessionResultKind::Rejected &&
         result.kind != alcedo::EditorSessionResultKind::Failed;
}

void EditorSessionController::BindNodeSelectionSource(EditorNodeController* nodes) {
  if (node_controller_ == nodes) {
    return;
  }
  if (node_controller_ != nullptr) {
    disconnect(node_controller_, &EditorNodeController::SelectionChanged, this,
               &EditorSessionController::NodeSelectionChanged);
  }
  node_controller_ = nodes;
  if (node_controller_ != nullptr) {
    connect(node_controller_, &EditorNodeController::SelectionChanged, this,
            &EditorSessionController::NodeSelectionChanged);
  }
  emit NodeSelectionChanged();
}

auto EditorSessionController::EnqueueMaskCreation(alcedo::EditorMaskCreationCommand command)
    -> bool {
  if (session_backend_ == nullptr || !UserStateChangeRefusalText().isEmpty()) {
    return false;
  }
  // The AI Mask edit holds the document writes, so can_edit() is false during it. The range edit
  // of its stored Mask still writes (Mask ranges MR4); the session checks the target.
  const bool range_edit_during_ai_edit =
      session_backend_->ai_mask_edit_open() && alcedo::IsMaskRangeEditCommand(command);
  if (!can_edit() && !range_edit_during_ai_edit) {
    return false;
  }
  const auto result = session_backend_->EnqueueMaskCreation(std::move(command));
  return result.kind != alcedo::EditorSessionResultKind::Rejected &&
         result.kind != alcedo::EditorSessionResultKind::Failed;
}

auto EditorSessionController::mask_creation_mask_id() const -> alcedo::MaskId {
  return session_backend_ ? session_backend_->mask_creation_mask_id() : alcedo::MaskId{};
}

auto EditorSessionController::mask_creation_node_id() const -> alcedo::NodeId {
  return session_backend_ ? session_backend_->mask_creation_node_id() : alcedo::NodeId{};
}

auto EditorSessionController::mask_creation_state() const -> alcedo::EditorMaskCreationState {
  return session_backend_ ? session_backend_->mask_creation_state()
                          : alcedo::EditorMaskCreationState::Inactive;
}

auto EditorSessionController::mask_creation_source() const -> std::optional<alcedo::MaskSource> {
  return session_backend_ ? session_backend_->mask_creation_source() : std::nullopt;
}

auto EditorSessionController::mask_creation_last_removed_mask_id() const -> alcedo::MaskId {
  return session_backend_ ? session_backend_->mask_creation_last_removed_mask_id()
                          : alcedo::MaskId{};
}

auto EditorSessionController::mask_creation_commands_pending() const -> bool {
  return session_backend_ && session_backend_->mask_creation_commands_pending();
}

void EditorSessionController::SetImageExifReader(
    std::function<alcedo::EditorImageExifDisplay(uint)> reader) {
  image_exif_reader_       = std::move(reader);
  exif_image_id_           = 0;
  exif_session_generation_ = 0;
  RefreshImageExifDisplay();
}

void EditorSessionController::ApplySelectedAdjustmentNode(const alcedo::NodeId&  node_id,
                                                          alcedo::EditorNodeKind kind) {
  if (mask_creation_ && mask_creation_->mask_controls_active() &&
      node_id != mask_creation_->edit_node_id()) {
    mask_panel_transition_ = true;
    mask_creation_->finishBody();
    mask_panel_transition_ = false;
    SetActiveAdjustmentPanel(panel_before_mask_edit_, true);
  }
  if (session_backend_ != nullptr) {
    (void)session_backend_->SetAdjustmentProjectionNode(node_id);
  }
  if (node_id.Empty()) {
    return;
  }
  const auto current = active_adjustment_panel_.toStdString();
  if (!alcedo::AdjustmentPanelIsSupported(kind, current)) {
    const auto fallback = alcedo::DefaultAdjustmentPanel(kind);
    SetActiveAdjustmentPanel(
        QString::fromLatin1(fallback.data(), static_cast<int>(fallback.size())), false);
    return;
  }
  if (session_backend_ != nullptr) {
    session_backend_->SetGeometryOverlayActive(active_adjustment_panel_ ==
                                               QLatin1String("geometry"));
  }
}

auto EditorSessionController::PeekPendingInput() const -> alcedo::EditorPendingInputView {
  return session_backend_ ? session_backend_->PeekPendingInput() : alcedo::EditorPendingInputView{};
}

void EditorSessionController::set_filmstrip_collapsed(bool collapsed) {
  if (filmstrip_collapsed_ == collapsed) {
    return;
  }
  filmstrip_collapsed_ = collapsed;
  SaveFilmstripUiPrefs();
  emit FilmstripUiChanged();
}

void EditorSessionController::set_filmstrip_expanded_height(double height) {
  const double clamped = qBound(kFilmstripExpandedHeightMin, height, kFilmstripExpandedHeightMax);
  if (qFuzzyCompare(filmstrip_expanded_height_, clamped)) {
    return;
  }
  filmstrip_expanded_height_ = clamped;
  SaveFilmstripUiPrefs();
  emit FilmstripUiChanged();
}

void EditorSessionController::set_filmstrip_scroll_position(double position) {
  const double clamped = qMax(0.0, position);
  if (qFuzzyCompare(filmstrip_scroll_position_ + 1.0, clamped + 1.0)) {
    return;
  }
  filmstrip_scroll_position_ = clamped;
  emit FilmstripUiChanged();
}

void EditorSessionController::LoadFilmstripUiPrefs() {
  QSettings settings;
  filmstrip_collapsed_ = settings.value(QLatin1String(kFilmstripCollapsedKey), false).toBool();
  filmstrip_expanded_height_ = qBound(
      kFilmstripExpandedHeightMin,
      settings.value(QLatin1String(kFilmstripExpandedHeightKey), kFilmstripExpandedHeightDefault)
          .toDouble(),
      kFilmstripExpandedHeightMax);
}

void EditorSessionController::SaveFilmstripUiPrefs() const {
  QSettings settings;
  settings.setValue(QLatin1String(kFilmstripCollapsedKey), filmstrip_collapsed_);
  settings.setValue(QLatin1String(kFilmstripExpandedHeightKey), filmstrip_expanded_height_);
  settings.sync();
}

auto EditorSessionController::NormalizeAdjustmentPanel(const QString& panel) -> QString {
  const QString key = panel.trimmed().toLower();
  if (key == QLatin1String("look") || key == QLatin1String("color")) {
    return QStringLiteral("look");
  }
  if (key == QLatin1String("lut") || key == QLatin1String("lmt") ||
      key == QLatin1String("ocio_lmt")) {
    return QStringLiteral("lut");
  }
  if (key == QLatin1String("display") || key == QLatin1String("drt") ||
      key == QLatin1String("displayrenderingtransform")) {
    return QStringLiteral("display");
  }
  if (key == QLatin1String("geometry") || key == QLatin1String("crop")) {
    return QStringLiteral("geometry");
  }
  if (key == QLatin1String("raw") || key == QLatin1String("rawdecode")) {
    return QStringLiteral("raw");
  }
  if (key == QLatin1String("masks") || key == QLatin1String("mask")) {
    return QStringLiteral("masks");
  }
  if (key == QLatin1String("compare") || key == QLatin1String("comparison")) {
    return QStringLiteral("compare");
  }
  if (key == QLatin1String("post")) {
    return QStringLiteral("post");
  }
  // The Detail page (#1490). The id was once an earlier Detail page that became Post Processing;
  // a preference stored then opens this page.
  if (key == QLatin1String("detail")) {
    return QStringLiteral("detail");
  }
  return QStringLiteral("tone");
}

auto EditorSessionController::NormalizeToolPanelPage(const QString& page) -> QString {
  const QString key = page.trimmed().toLower();
  if (key == QLatin1String("history")) {
    return QStringLiteral("history");
  }
  if (key == QLatin1String("versions")) {
    return QStringLiteral("versions");
  }
  if (key == QLatin1String("nodes")) {
    return QStringLiteral("nodes");
  }
  // LUT browser page (LUT library plan L6A): a left-rail page like History and Versions.
  if (key == QLatin1String("luts")) {
    return QStringLiteral("luts");
  }
  if (key == QLatin1String("maskgroups") || key == QLatin1String("groups") ||
      key == QLatin1String("mask_groups") || key == QLatin1String("mask-groups")) {
    return QStringLiteral("maskgroups");
  }
  return {};
}

auto EditorSessionController::session_generation() const -> qulonglong { return SessionEpoch(); }

auto EditorSessionController::history_revision() const -> qulonglong {
  return session_backend_ ? session_backend_->history_revision() : 0;
}

auto EditorSessionController::active_version_id() const -> QString {
  return session_backend_ ? QString::fromStdString(session_backend_->active_version_id().ToString())
                          : QString{};
}

auto EditorSessionController::pipeline_document() const
    -> std::shared_ptr<const alcedo::PipelineDocument> {
  return session_backend_ ? session_backend_->pipeline_document() : nullptr;
}

void EditorSessionController::set_active_adjustment_panel(const QString& panel) {
  const QString normalized = NormalizeAdjustmentPanel(panel);
  if (normalized == QLatin1String("masks") &&
      (!mask_creation_ || !mask_creation_->mask_controls_active())) {
    return;
  }
  if (normalized == QLatin1String("compare") && !comparison_was_active_) {
    return;
  }
  if (normalized != QLatin1String("masks") && mask_creation_ &&
      mask_creation_->mask_controls_active()) {
    mask_panel_transition_ = true;
    mask_creation_->finishBody();
    mask_panel_transition_ = false;
  }
  // Publish Geometry exit while Develop still owns any pending crop submission.
  SetActiveAdjustmentPanel(normalized, true);
  if (node_controller_) {
    node_controller_->SelectNodeForAdjustmentPanel(active_adjustment_panel_);
  }
}

void EditorSessionController::SyncMaskAdjustmentPanel() {
  const bool mask_active = mask_creation_ && mask_creation_->mask_controls_active();
  if (mask_active == mask_edit_was_active_) {
    return;
  }
  mask_edit_was_active_ = mask_active;
  if (mask_active) {
    if (active_adjustment_panel_ != QLatin1String("masks")) {
      panel_before_mask_edit_ = active_adjustment_panel_;
      SetActiveAdjustmentPanel(QStringLiteral("masks"), true);
    }
    return;
  }
  if (!mask_panel_transition_ && active_adjustment_panel_ == QLatin1String("masks")) {
    SetActiveAdjustmentPanel(panel_before_mask_edit_, true);
    if (node_controller_) {
      node_controller_->SelectNodeForAdjustmentPanel(active_adjustment_panel_);
    }
  }
}

void EditorSessionController::SyncComparisonAdjustmentPanel() {
  const bool active = session_backend_ != nullptr && session_backend_->comparison_state().active();
  if (active == comparison_was_active_) {
    return;
  }
  comparison_was_active_ = active;
  const QString compare  = QStringLiteral("compare");
  if (active) {
    if (active_adjustment_panel_ != compare) {
      panel_before_comparison_ = active_adjustment_panel_;
      // No view request: the comparison blocks view changes until it closes.
      SetActiveAdjustmentPanel(compare, false);
    }
    return;
  }
  if (active_adjustment_panel_ != compare) {
    return;
  }
  QString restored = panel_before_comparison_;
  if (restored == QLatin1String("masks") &&
      (!mask_creation_ || !mask_creation_->mask_controls_active())) {
    restored = QStringLiteral("tone");
  }
  SetActiveAdjustmentPanel(restored, true);
  if (node_controller_) {
    node_controller_->SelectNodeForAdjustmentPanel(active_adjustment_panel_);
  }
}

void EditorSessionController::CloseComparison(bool refresh_current_view) {
  if (!session_backend_) {
    return;
  }
  std::optional<alcedo::ViewportRenderRegion> region;
  if (refresh_current_view) {
    region = presentation_view_region();
    // Slot 0 still shows side A until the refresh arrives; a zoomed view then renders the detail
    // region of the editor document (OnPhotoSlotGeometryChanged).
    detail_after_comparison_ = session_backend_->comparison_state().active();
  }
  (void)session_backend_->CloseComparison(refresh_current_view, std::move(region));
}

void EditorSessionController::SetActiveAdjustmentPanel(const QString& panel, bool request_view) {
  const QString normalized = NormalizeAdjustmentPanel(panel);
  if (active_adjustment_panel_ == normalized) {
    return;
  }
  const bool geometry_changed = active_adjustment_panel_ == QLatin1String("geometry") ||
                                normalized == QLatin1String("geometry");
  active_adjustment_panel_ = normalized;
  SaveDesktopUiPrefs();
  if (session_backend_) {
    session_backend_->SetGeometryOverlayActive(normalized == QLatin1String("geometry"));
    if (request_view && geometry_changed && session_backend_->has_image() &&
        session_backend_->state() == alcedo::EditorSessionState::Interactive) {
      session_backend_->RequestViewChange(alcedo::EditorRenderReason::CropRotate, std::nullopt);
    }
  }
  emit DesktopUiChanged();
}

void EditorSessionController::set_editor_tool_panel_page(const QString& page) {
  const QString normalized = NormalizeToolPanelPage(page);
  if (editor_tool_panel_page_ == normalized) {
    return;
  }
  editor_tool_panel_page_ = normalized;
  emit DesktopUiChanged();
}

void EditorSessionController::LoadDesktopUiPrefs() {
  QSettings settings;
  active_adjustment_panel_ = NormalizeAdjustmentPanel(
      settings.value(QLatin1String(kActiveAdjustmentPanelKey), QStringLiteral("tone")).toString());
  if (active_adjustment_panel_ == QLatin1String("masks") ||
      active_adjustment_panel_ == QLatin1String("compare")) {
    active_adjustment_panel_ = QStringLiteral("tone");
  }
  // editorToolPanelPage is intentionally not restored from disk: collapsed on
  // cold start, but kept in memory across library/editor workspace switches.
}

void EditorSessionController::SaveDesktopUiPrefs() const {
  // Mask and Compare pages exist only while their mode is active; never restore them at startup.
  if (active_adjustment_panel_ == QLatin1String("masks") ||
      active_adjustment_panel_ == QLatin1String("compare")) {
    return;
  }
  QSettings settings;
  settings.setValue(QLatin1String(kActiveAdjustmentPanelKey), active_adjustment_panel_);
  settings.sync();
}

auto EditorSessionController::adjustment_snapshot() const -> QVariantMap {
  return adjustment_snapshot_;
}

auto EditorSessionController::history_snapshot() const -> alcedo::EditorHistorySnapshot {
  return session_backend_ ? session_backend_->history_snapshot() : alcedo::EditorHistorySnapshot{};
}

auto EditorSessionController::PasteAdjustmentPackage(
    const alcedo::AdjustmentTransferPackage& package, const QString& versionDisplayName)
    -> alcedo::EditorSessionResult {
  if (!session_backend_) return {};
  if (const QString refusal = UserStateChangeRefusalText(); !refusal.isEmpty()) {
    return RejectedResult(refusal);
  }
  return session_backend_->PasteAdjustments(package, versionDisplayName.toStdString());
}

auto EditorSessionController::RequestPasteAdjustmentPackage(
    const alcedo::AdjustmentTransferPackage& package, const QString& versionDisplayName,
    std::optional<alcedo::EditCommitAttribution> attribution) -> alcedo::EditorSessionResult {
  if (!session_backend_)
    return RejectedResult(QStringLiteral("The editor session is not available."));
  return session_backend_->PasteAdjustments(package, versionDisplayName.toStdString(),
                                            std::move(attribution));
}

auto EditorSessionController::SnapshotHistorySource(
    std::shared_ptr<const alcedo::CommitGraph>*      graph,
    std::shared_ptr<const alcedo::PipelineDocument>* root_document, std::string* error) -> bool {
  if (!session_backend_) {
    if (error != nullptr) *error = "Editor session is unavailable";
    return false;
  }
  return session_backend_->SnapshotHistorySource(graph, root_document, error);
}

}  // namespace alcedo::ui
