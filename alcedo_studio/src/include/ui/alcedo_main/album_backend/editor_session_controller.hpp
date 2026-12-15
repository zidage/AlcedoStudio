//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QVariantMap>
#include <QtGlobal>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "app/adjustment_transfer_types.hpp"
#include "app/editor_adjustment_context.hpp"
#include "app/editor_adjustment_types.hpp"
#include "app/editor_history_types.hpp"
#include "app/editor_mask_coverage_preview.hpp"
#include "app/editor_node_graph_projection.hpp"
#include "app/editor_panel_projection.hpp"
#include "app/editor_pending_input.hpp"
#include "app/editor_session_types.hpp"
#include "app/mask_thumbnail_service.hpp"
#include "edit/graph/graph_ids.hpp"
#include "edit/mask/mask_id.hpp"
#include "edit/mask/mask_model.hpp"
#include "ui/alcedo_main/album_backend/editor_action_availability_model.hpp"
#include "ui/alcedo_main/album_backend/editor_adjustment_submitter.hpp"
#include "ui/alcedo_main/album_backend/editor_color_probe_model.hpp"
#include "ui/alcedo_main/album_backend/editor_curve_histogram_controller.hpp"
#include "ui/alcedo_main/album_backend/editor_eyedropper_controller.hpp"
#include "ui/alcedo_main/album_backend/editor_history_operation_publisher.hpp"
#include "ui/alcedo_main/album_backend/editor_detail_inspector.hpp"
#include "ui/alcedo_main/album_backend/editor_inspect_cards_model.hpp"
#include "ui/alcedo_main/album_backend/editor_mask_creation_adapter.hpp"
#include "ui/alcedo_main/album_backend/editor_node_controller.hpp"
#include "ui/alcedo_main/album_backend/editor_scope_controller.hpp"
#include "ui/alcedo_main/album_backend/error_record_service.hpp"
#include "ui/alcedo_main/album_backend/presentation_registry.hpp"
#include "ui/edit_viewer/mask_coverage_sink.hpp"
#include "ui/editor_rhi/editor_viewport_item.hpp"
#include "ui/editor_rhi/viewport_photo_slots.hpp"

namespace alcedo {
class CommitGraph;
class IFrameSink;
class IEditorSessionBackend;
class PipelineDocument;
struct NodeGraphTopologyChange;
}  // namespace alcedo

namespace alcedo::ui {
class IAlbumCatalog;
class InteractionPolicyController;
}  // namespace alcedo::ui

namespace alcedo::ui {

/// QML-facing editor session facade used by workspace routing.
///
/// Phase 1B owns route/session identity and filmstrip shell preferences for the
/// unified QML editor workspace.
///
/// Phase 3-Fix / 5C holds the production presentation viewport and resolves its
/// `DirectFrameSink` so pipeline code can attach without QML calling storage or
/// pipeline infrastructure. The viewport pointer is typed as QObject in the
/// public API; resolution to `IFrameSink` lives in the implementation.
///
/// Phase 5A routes open/close/finalize through an injected `IEditorSessionBackend`
/// (production: EditorSessionService). The controller never owns pipeline guards,
/// the scheduler, or journal storage. UI shell state (filmstrip, panels) remains
/// controller-local.
///
/// Phase 6A implements `IEditorAdjustmentSubmitter` so the typed adjustment
/// models can submit one patch at a time without touching the pipeline scheduler.
/// `canEdit` exposes whether the session is Interactive with an image so panels
/// use to enable their controls.
class EditorSessionController final : public QObject, public IEditorAdjustmentSubmitter {
  Q_OBJECT
  Q_PROPERTY(bool active READ active NOTIFY StateChanged)
  Q_PROPERTY(bool hasImage READ has_image NOTIFY StateChanged)
  Q_PROPERTY(bool hasPendingRecovery READ has_pending_recovery NOTIFY StateChanged)
  // Phase 6A: true when an image is open and the session is Interactive, i.e.
  // adjustment controls are enabled and submitPatch will be accepted.
  Q_PROPERTY(bool canEdit READ can_edit NOTIFY StateChanged)
  // True only while the current image has an unmaterialized working head.
  Q_PROPERTY(bool canDiscardCurrentCommit READ can_discard_current_commit NOTIFY StateChanged)
  Q_PROPERTY(uint elementId READ element_id NOTIFY StateChanged)
  Q_PROPERTY(uint imageId READ image_id NOTIFY StateChanged)
  // Last image opened with a non-zero id. Survives Close/Finalize so re-entering
  // the editor from the library can restore the same image (Phase 4A-Fix). Cleared
  // by clearLastEditedImage() when the image is deleted or the project switches. When a
  // project opens, restoreLastEditedImage() sets the project's last edited photo.
  Q_PROPERTY(uint lastElementId READ last_element_id NOTIFY LastEditedImageChanged)
  Q_PROPERTY(uint lastImageId READ last_image_id NOTIFY LastEditedImageChanged)
  // Composite key for QML viewport session resets (includes load-request generation).
  Q_PROPERTY(QString viewportIdentityKey READ viewport_identity_key NOTIFY StateChanged)
  Q_PROPERTY(QString sessionState READ session_state_name NOTIFY StateChanged)
  /// True after Close/Finalize has been admitted and before the backend reaches
  /// NoImage, Failed, or RetainedImageFailure. Quit/save waits on this because
  /// a queued owner-thread Close still reports Interactive.
  Q_PROPERTY(bool closeInFlight READ close_in_flight NOTIFY StateChanged)
  /// True after PersistCurrentImage is admitted and before the backend publishes
  /// the persist operation's terminal result. Library routing and quit wait on
  /// this because a queued owner-thread persist still reports Interactive.
  Q_PROPERTY(bool persistInFlight READ persist_in_flight NOTIFY StateChanged)
  Q_PROPERTY(EditorActionAvailabilityModel* actions READ actions CONSTANT)
  Q_PROPERTY(bool filmstripCollapsed READ filmstrip_collapsed WRITE set_filmstrip_collapsed NOTIFY
                 FilmstripUiChanged)
  Q_PROPERTY(double filmstripExpandedHeight READ filmstrip_expanded_height WRITE
                 set_filmstrip_expanded_height NOTIFY FilmstripUiChanged)
  Q_PROPERTY(double filmstripScrollPosition READ filmstrip_scroll_position WRITE
                 set_filmstrip_scroll_position NOTIFY FilmstripUiChanged)
  // Active right-side adjustment panel. One of: tone, look, lut, display, post, geometry, raw,
  // masks (only while Mask editing), or compare (only while a comparison is open). Survives
  // workspace Loader teardown; application restart restores it except masks and compare.
  Q_PROPERTY(QString activeAdjustmentPanel READ active_adjustment_panel WRITE
                 set_active_adjustment_panel NOTIFY DesktopUiChanged)
  /// Image-owned EXIF readout for the photo strip of the Inspect area. Updated when the open
  /// image identity changes, not when the selected NodeId changes.
  Q_PROPERTY(QString exifLineText READ exif_line_text NOTIFY ImageExifChanged)
  Q_PROPERTY(QString exifShutterText READ exif_shutter_text NOTIFY ImageExifChanged)
  Q_PROPERTY(QString exifIsoText READ exif_iso_text NOTIFY ImageExifChanged)
  Q_PROPERTY(QString exifApertureText READ exif_aperture_text NOTIFY ImageExifChanged)
  Q_PROPERTY(QString exifFocalText READ exif_focal_text NOTIFY ImageExifChanged)
  /// Lensfun profile that Lens Calibration Auto uses for the image, for the auto-detect control.
  /// Empty when no profile matches the image lens. Same lifetime as exifLineText.
  Q_PROPERTY(QString autoLensMake READ auto_lens_make NOTIFY ImageExifChanged)
  Q_PROPERTY(QString autoLensModel READ auto_lens_model NOTIFY ImageExifChanged)
  /// Camera identity of the image RAW color context, for the DCP match of the Camera Profile
  /// section. Empty for an image without one (a raster image). Same lifetime as exifLineText.
  Q_PROPERTY(QString cameraMake READ camera_make NOTIFY ImageExifChanged)
  Q_PROPERTY(QString cameraModel READ camera_model NOTIFY ImageExifChanged)
  /// File name of the open image, the name that the Library rows show. Empty without an image.
  /// Same lifetime as exifLineText.
  Q_PROPERTY(QString imageFileName READ image_file_name NOTIFY ImageExifChanged)
  /// Lens model of the image EXIF, for the photo strip. Empty when the EXIF has no lens.
  /// Same lifetime as exifLineText.
  Q_PROPERTY(QString exifLensText READ exif_lens_text NOTIFY ImageExifChanged)
  // Left tool rail page: empty string = collapsed; "history", "versions", "nodes",
  // "maskgroups", or "luts" (LUT browser) = expanded. Survives workspace round-trips within the
  // process (not persisted across application restart).
  Q_PROPERTY(QString editorToolPanelPage READ editor_tool_panel_page WRITE
                 set_editor_tool_panel_page NOTIFY DesktopUiChanged)
  Q_PROPERTY(bool presentationViewportBound READ presentation_viewport_bound NOTIFY
                 PresentationBindingChanged)
  Q_PROPERTY(EditorScopeController* scopeController READ scope_controller CONSTANT)
  // Layout of the Inspect cards of the left panel (#1379); it sets the scope mask.
  Q_PROPERTY(EditorInspectCardsModel* inspectCards READ inspect_cards CONSTANT)
  // The region of the Detail page (#1490).
  Q_PROPERTY(EditorDetailInspector* detailInspector READ detail_inspector CONSTANT)
  // The live sample and the pins of the color probe (#1388).
  Q_PROPERTY(EditorColorProbeModel* colorProbe READ color_probe CONSTANT)
  // Histogram of the Curve input of a Color Grade (issue #888); the Tone Curve section binds it.
  Q_PROPERTY(
      EditorCurveHistogramController* curveHistogram READ curve_histogram_controller CONSTANT)
  // The eyedropper tools (#1323, EY2 #1458): the armed tool owns the left button of the viewport.
  Q_PROPERTY(EditorEyedropperController* eyedropper READ eyedropper CONSTANT)
  Q_PROPERTY(EditorMaskCreationAdapter* maskCreation READ mask_creation CONSTANT)
  // Phase 5D: the render coordinator has in-flight or pending work for this
  // session. QML binds a busy indicator to it. Reflects backend render_busy()
  // (coordinator diagnostics). Busy and inflight-reason changes use dedicated
  // signals so Interactive frames do not broadcast every session property.
  Q_PROPERTY(bool renderBusy READ render_busy NOTIFY RenderBusyChanged)
  // Phase 5E: last session/backend error and first-frame latency. QML status
  // chrome and tests may observe these without touching pipeline task objects.
  Q_PROPERTY(QString lastError READ last_error NOTIFY StateChanged)
  Q_PROPERTY(double firstFrameTimeMs READ first_frame_time_ms NOTIFY StateChanged)
  // Aggregate coordinator diagnostics (reason, replace/cancel counts, last
  // rejection, last submitted role). Never includes pipeline task pointers.
  Q_PROPERTY(QVariantMap renderDiagnostics READ render_diagnostics NOTIFY RenderDiagnosticsChanged)
  // #1299: the error record of the last frame of the open photo (ErrorRecordVariant); empty
  // after a ready frame. The viewport alert shows a record of the photo scope; the AI Denoise card
  // shows the ai_denoise_* records (DN7, #1304).
  Q_PROPERTY(QVariantMap renderError READ render_error NOTIFY RenderErrorChanged)
  // AI Denoise integration plan, DN14: the step of the render of the open photo that reads the
  // RAW file or runs the model (RenderProgressToVariant); empty when no such render runs. The
  // viewport pill and bar read it.
  Q_PROPERTY(QVariantMap renderProgress READ render_progress NOTIFY RenderProgressChanged)
  /// Phase 6C-7: read-only field-value snapshot for panel loading. Keys are
  /// stable field identifiers (e.g. "exposure", "contrast"); values are the
  /// parsed JSON params. Published after open, checkout, undo, redo, recovery,
  /// Paste, and Merge. Panels load from this snapshot via loadFromSnapshot().
  Q_PROPERTY(
      QVariantMap adjustmentSnapshot READ adjustment_snapshot NOTIFY AdjustmentSnapshotChanged)
  /// Phase 7A P1: typed result of the last history/Version operation, published
  /// at the QML boundary so the owning panel can show pending/success/error
  /// state instead of discarding the backend EditorSessionResult.
  Q_PROPERTY(QString lastHistoryMessage READ last_history_message NOTIFY HistoryOperationFinished)
  Q_PROPERTY(bool lastHistoryFailed READ last_history_failed NOTIFY HistoryOperationFinished)
  Q_PROPERTY(QVariantMap lastHistoryResult READ last_history_result NOTIFY HistoryOperationFinished)

 public:
  explicit EditorSessionController(QObject* parent = nullptr);
  EditorSessionController(alcedo::IEditorSessionBackend* session_backend,
                          QObject*                       parent = nullptr);
  ~EditorSessionController() override;

  void                     SetSessionBackend(alcedo::IEditorSessionBackend* session_backend);
  void                     SetInteractionPolicy(InteractionPolicyController* interaction_policy);
  void                     SetCopiedPackageAvailable(bool available);
  /// Album catalog used to mirror ODT HDR EOTF into the library HDR badge.
  void                     SetAlbumCatalog(IAlbumCatalog* album_catalog);
  /// The receiver of the error records of the editor renders (#1299); null in tests.
  void                     SetErrorRecordService(ErrorRecordService* records);
  /// The receiver of the error records of the editor and its comparison view; null in tests.
  [[nodiscard]] auto       error_records() const -> ErrorRecordService* { return error_records_; }
  void SetMaskThumbnailService(std::shared_ptr<alcedo::MaskThumbnailService> service);
  /// A LUT resource the open document may reference changed: the LUT library published a new
  /// inventory or root. Requests one Quality render of the current document without an edit;
  /// result validity resolves every LMT reference again, so a returned file restores its
  /// effect at the configured strength and a removed one is skipped. No history change.
  /// No-op without an interactive image.
  void               NotifyLutResourcesChanged();
  /// Reload an affected open source through the editor save boundary. If loading or saving is
  /// in progress, wait until Interactive. Navigating to another image clears this request.
  void               NotifySourceChanged(uint element_id);
  [[nodiscard]] auto mask_thumbnail_service() const
      -> std::shared_ptr<alcedo::MaskThumbnailService>;

  /// Called when the injected backend reports an async state/identity change
  /// (render presented, save finished, etc.). Mirrors backend into QML properties.
  void                     OnBackendChanged();
  /// Called when only coordinator busy / inflight reason changed.
  void                     OnRenderProgressChanged();

  [[nodiscard]] bool       active() const;
  [[nodiscard]] bool       has_image() const;
  [[nodiscard]] bool       has_pending_recovery() const;
  [[nodiscard]] bool       close_in_flight() const;
  [[nodiscard]] bool       persist_in_flight() const;
  [[nodiscard]] uint       element_id() const;
  [[nodiscard]] uint       image_id() const;
  [[nodiscard]] uint       last_element_id() const { return last_element_id_; }
  [[nodiscard]] uint       last_image_id() const { return last_image_id_; }
  [[nodiscard]] QString    viewport_identity_key() const;
  [[nodiscard]] auto       session_state() const -> alcedo::EditorSessionState;
  [[nodiscard]] QString    session_state_name() const;
  [[nodiscard]] bool       filmstrip_collapsed() const { return filmstrip_collapsed_; }
  [[nodiscard]] double     filmstrip_expanded_height() const { return filmstrip_expanded_height_; }
  [[nodiscard]] double     filmstrip_scroll_position() const { return filmstrip_scroll_position_; }
  [[nodiscard]] QString    active_adjustment_panel() const { return active_adjustment_panel_; }
  [[nodiscard]] QString    exif_line_text() const { return exif_line_text_; }
  [[nodiscard]] QString    exif_shutter_text() const { return exif_shutter_text_; }
  [[nodiscard]] QString    exif_iso_text() const { return exif_iso_text_; }
  [[nodiscard]] QString    exif_aperture_text() const { return exif_aperture_text_; }
  [[nodiscard]] QString    exif_focal_text() const { return exif_focal_text_; }
  [[nodiscard]] QString    auto_lens_make() const { return auto_lens_make_; }
  [[nodiscard]] QString    auto_lens_model() const { return auto_lens_model_; }
  [[nodiscard]] QString    camera_make() const { return camera_make_; }
  [[nodiscard]] QString    camera_model() const { return camera_model_; }
  [[nodiscard]] QString    image_file_name() const { return image_file_name_; }
  [[nodiscard]] QString    exif_lens_text() const { return exif_lens_text_; }
  [[nodiscard]] QString    editor_tool_panel_page() const { return editor_tool_panel_page_; }
  [[nodiscard]] qulonglong session_generation() const;
  [[nodiscard]] qulonglong history_revision() const;
  [[nodiscard]] QString    active_version_id() const;
  /// Immutable document snapshot published by the backend before each change
  /// notification. Safe for GUI readers; null when no image is loaded.
  [[nodiscard]] auto       pipeline_document() const
      -> std::shared_ptr<const alcedo::PipelineDocument>;
  // Phase 6C-7: load panel state from the backend adjustment snapshot.
  [[nodiscard]] auto       adjustment_snapshot() const -> QVariantMap;
  [[nodiscard]] auto       history_snapshot() const -> alcedo::EditorHistorySnapshot;
  [[nodiscard]] auto       actions() -> EditorActionAvailabilityModel* { return &actions_; }

  [[nodiscard]] bool       presentation_viewport_bound() const {
    return presentation_viewport_ != nullptr;
  }
  // Phase 5D: true when the coordinator has in-flight/pending render work.
  [[nodiscard]] bool        render_busy() const;
  // Phase 5E diagnostics surface for QML and integration tests.
  [[nodiscard]] QString     last_error() const;
  [[nodiscard]] double      first_frame_time_ms() const;
  [[nodiscard]] QVariantMap render_diagnostics() const;
  [[nodiscard]] QVariantMap render_error() const { return render_error_; }
  [[nodiscard]] QVariantMap render_progress() const { return render_progress_; }
  // Phase 7A R4: typed result of the last history/Version operation, owned by
  // EditorHistoryOperationPublisher (not ad-hoc controller fields).
  [[nodiscard]] QString     last_history_message() const {
    return history_ops_.last_published().message;
  }
  [[nodiscard]] bool last_history_failed() const { return history_ops_.last_published().failed; }
  [[nodiscard]] QVariantMap last_history_result() const {
    return history_ops_.last_published().map;
  }
  // Phase 6A: true when an image is open and the session is Interactive.
  [[nodiscard]] bool can_edit() const;
  [[nodiscard]] bool can_discard_current_commit() const;

  // IEditorAdjustmentSubmitter. Typed adjustment models call submitPatch to
  // enqueue one field write (and a Release seal when settled=true). True means
  // the session accepted the write for later owner processing, not that live
  // parameters or history were updated. These are user writes: they are refused while an
  // automation agent holds control (InteractionPolicyController::canChangeStateAsUser).
  Q_INVOKABLE bool   submitPatch(QString fieldKey, QString paramsJson, bool settled) override;
  auto               submitWrite(QString fieldKey, alcedo::EditorParameterWrite write, bool settled)
      -> bool override;
  /**
   * @brief submitWrite that returns the session result of the enqueue.
   *
   * A settled write is a Release boundary: the result carries the operation_id that the commit
   * and frame results of the later consume carry. @p attribution names the author of the
   * commit of a settled write; nullopt is the user. A write the controller refuses before the
   * session sees it returns Rejected with the reason. This is the shared operation of the user
   * write (submitWrite) and the automation write: it does not read agent control.
   */
  auto EnqueueFieldWrite(QString fieldKey, alcedo::EditorParameterWrite write, bool settled,
                         std::optional<alcedo::EditCommitAttribution> attribution = std::nullopt)
      -> alcedo::EditorSessionResult;
  /**
   * @brief Enqueue one write for @p target, like EnqueueFieldWrite without the node selection.
   *
   * The automation write resolves the owner of each field itself
   * (FieldOwnerParameterTarget), so a field of another node stays reachable while a node is
   * selected. An incomplete target returns Rejected with the reason.
   */
  auto EnqueueTargetedFieldWrite(alcedo::EditorParameterTarget target,
                                 alcedo::EditorParameterWrite write, bool settled,
                                 std::optional<alcedo::EditCommitAttribution> attribution)
      -> alcedo::EditorSessionResult;
  /// Queue a node-switch seal so later writes start a new sequence. Old
  /// sequence ids keep their captured target. No live mutation.
  Q_INVOKABLE bool enqueueNodeSwitchBoundary();
  /**
   * @brief Enqueue one write for a target the caller captured from the current document.
   *
   * Unlike submitWrite, the target is not derived from the node selection at submit time.
   * The session owner validates it again when it applies the write: a deleted node or
   * adjustment instance rejects the write and leaves the document unchanged.
   * @return false for an incomplete target, a session that cannot edit, or a rejected enqueue.
   */
  auto             SubmitTargetedWrite(const alcedo::EditorParameterTarget& target,
                                       alcedo::EditorParameterWrite write, bool settled) -> bool;
  /// Primary selected node of the bound Nodes-page selection; empty when none is bound.
  [[nodiscard]] auto selected_node_id() const -> alcedo::NodeId;
  /// Color Grade the LUT adjustment panel edits when it becomes active: the last live Color
  /// Grade, else the first active one. Empty when no node selection is bound or none exists.
  [[nodiscard]] auto lut_panel_node_id() const -> alcedo::NodeId;
  /// Bind the Nodes-page selection owner used to stamp submit targets.
  /// Emits NodeSelectionChanged now and whenever its selection changes.
  void             BindNodeSelectionSource(EditorNodeController* nodes);
  /**
   * @brief Install the Image-owner EXIF reader used by the adjustment header.
   *
   * Called when the open image identity changes. Must not be invoked from node
   * selection. The reader copies Image::exif_display_ and must not parse EXIF
   * JSON. Throw or missing images yield an em-dash EXIF line.
   */
  void             SetImageExifReader(std::function<alcedo::EditorImageExifDisplay(uint)> reader);
  /// Reproject panels for the selected node without rendering or committing.
  void ApplySelectedAdjustmentNode(const alcedo::NodeId& node_id, alcedo::EditorNodeKind kind);
  [[nodiscard]] auto PeekPendingInput() const -> alcedo::EditorPendingInputView;
  [[nodiscard]] auto canEdit() const -> bool override { return can_edit(); }

  /// The QML-facing history and Version invokables below (Undo, Redo, the Version
  /// commands without the Request prefix, MoveHeadToCommit, Discard, DiscardAndContinue) are user
  /// actions: they publish a rejected history result while an automation agent holds control.
  /// The Request* functions are the shared operations that the automation commands call.
  Q_INVOKABLE void   Open(uint elementId = 0, uint imageId = 0);
  /// Check out a named Version by its hex version_id. Completes a save checkpoint
  /// first, then rebuilds the pipeline from root + first-parent commits.
  Q_INVOKABLE void   CheckoutVersion(const QString& versionId);
  Q_INVOKABLE void   CreateRootVersion(const QString& displayName);
  Q_INVOKABLE void   BranchFromCommit(const QString& commitId, const QString& displayName);
  Q_INVOKABLE void   RetrySave();
  Q_INVOKABLE void   DiscardAndContinue();
  Q_INVOKABLE void   Discard();
  Q_INVOKABLE void   CancelPendingNavigation();
  Q_INVOKABLE void   RenameVersion(const QString& versionId, const QString& displayName);
  Q_INVOKABLE void   RemoveVersion(const QString& versionId);
  Q_INVOKABLE void   Undo();
  Q_INVOKABLE void   Redo();
  /// Undo and Redo that return the session result; its operation_id identifies the command.
  auto               RequestUndo() -> alcedo::EditorSessionResult;
  auto               RequestRedo() -> alcedo::EditorSessionResult;
  /// The Version commands that return the session result; its operation_id identifies the
  /// command. A request that the controller refuses returns Rejected with the reason.
  auto RequestCheckoutVersion(const QString& versionId) -> alcedo::EditorSessionResult;
  auto RequestCreateRootVersion(const QString& displayName) -> alcedo::EditorSessionResult;
  auto RequestBranchFromCommit(const QString& commitId, const QString& displayName)
      -> alcedo::EditorSessionResult;
  auto RequestRenameVersion(const QString& versionId, const QString& displayName)
      -> alcedo::EditorSessionResult;
  auto               RequestRemoveVersion(const QString& versionId) -> alcedo::EditorSessionResult;
  Q_INVOKABLE void   MoveHeadToCommit(const QString& commitId);
  Q_INVOKABLE void   Close();
  Q_INVOKABLE void   Shutdown();

  /** Route a metadata-only Color Grade rename through the active session backend. */
  auto               SubmitRenameColorGrade(const alcedo::NodeId& node_id, std::string display_name)
      -> alcedo::EditorSessionResult;
  /// Route deletion-only metadata through the backend; rejects when no session is available.
  auto SubmitSetColorGradeDeletionProtected(const alcedo::NodeId& node_id, bool deletion_protected)
      -> alcedo::EditorSessionResult;
  /// Route one show/hide change through the backend; a change renders. Rejects while an agent
  /// holds control.
  auto SubmitSetColorGradeEnabled(const alcedo::NodeId& node_id, bool enabled)
      -> alcedo::EditorSessionResult;
  /// The show/hide change of SubmitSetColorGradeEnabled for the agent commands: the same
  /// backend command, without the agent control refusal of the user adapters. Its operation_id
  /// identifies the command.
  auto RequestSetColorGradeEnabled(const alcedo::NodeId& node_id, bool enabled)
      -> alcedo::EditorSessionResult;
  /** Route one net topology delta through the active session backend. */
  auto SubmitNodeGraphTopologyEdit(const alcedo::NodeGraphTopologyChange& change)
      -> alcedo::EditorSessionResult;
  /**
   * @brief Mask Groups: insert one clean Color Grade at the top of the
   * scene-image backbone as one typed history commit.
   *
   * @p expected_predecessor_id is the committed node the caller observed
   * directly before DRT/Post; the owner re-checks it against the live backbone
   * so a stale request never inserts above a moved insertion point.
   */
  auto SubmitInsertColorGradeAtTop(const alcedo::NodeId& new_id,
                                   const alcedo::NodeId& expected_predecessor_id)
      -> alcedo::EditorSessionResult;
  /**
   * @brief Mask Groups: remove one Color Grade and bridge its scene-image
   * neighbors as one typed history commit. Endpoints are never removable.
   */
  auto SubmitRemoveColorGradeAndBridge(const alcedo::NodeId& node_id)
      -> alcedo::EditorSessionResult;
  /// Seal the active image via Close. persistChanges=true may leave
  /// sessionState at Saving, or closeInFlight while the owner thread still
  /// holds Interactive, until the checkpoint finishes; callers that must quit
  /// wait on StateChanged / sessionState / closeInFlight / persistInFlight
  /// like the filmstrip. persistChanges=false discards unflushed journal and
  /// closes.
  Q_INVOKABLE void   Finalize(bool persistChanges);
  /// Materialize the open image and refresh its album thumbnail without
  /// closing the session. Used when routing from Editor to Library.
  Q_INVOKABLE void   PersistCurrentImage();
  /**
   * @brief Close the editor comparison through the session backend.
   *
   * With @p refresh_current_view, the backend renders the current document once with the
   * viewport's current region afterwards. The backend accepts the request when no comparison is
   * open, so leaving the editor can always send it.
   */
  void               CloseComparison(bool refresh_current_view);
  /**
   * @brief Show the open comparison in the photo slots of the bound viewport (#1326 step 3).
   *
   * While @p active, each scope card follows the side its source names (#1379 step 5): the
   * scope tap of slot 0 observes the editor target (side A), and that of slot 1 the comparison
   * target (side B). The viewport draws its slots with @p layout. When it ends, every card
   * follows the editor target again and the viewport draws slot 0 alone. A layout change draws
   * again with the presented frames and renders nothing. Without a bound viewport only the
   * state is kept.
   */
  void               SetComparisonPresentation(bool                                    active,
                                               const editor_rhi::ViewportSlotLayout& layout);
  // Forget the last-edited image so re-entering the editor does not resurrect a
  // deleted image or one from a prior project (Phase 4A-Fix).
  Q_INVOKABLE void   clearLastEditedImage();
  // Set the last-edited image to the project's last edited photo (read from storage when the
  // project opens). An image opened in this session already is newer, so it stays.
  void               restoreLastEditedImage(uint elementId, uint imageId);

  // Bind/unbind the production EditorViewportItem for this workspace instance.
  // Bind on mount and after every image Open while the same viewport lives.
  // Unbind only when the workspace tears the viewport down (not on A→B switch).
  Q_INVOKABLE void   bindPresentationViewport(QObject* viewportItem);
  Q_INVOKABLE void   unbindPresentationViewport();
  Q_INVOKABLE void   updatePresentationTargetSize(int width, int height);
  /// Pause producer handshakes before the retained editor tree is hidden, or
  /// refresh availability after it becomes visible again.
  void               SetWorkspacePresentationActive(bool active);
  /// Bind the viewport interaction producer directly to the session route.
  /// This keeps DetailRefresh out of a QML Connections relay so a rebuilt
  /// workspace cannot lose the settled zoom notification.
  Q_INVOKABLE void   bindInteractionController(QObject* interactionController);
  // Phase 5D: route a user-driven view change (zoom/pan/resize/crop-rotation/
  // ROI) through the session backend as a typed ViewChange intent. `kind` is an
  // EditorInteractionController::ViewChangeKind (int for QML). The controller
  // only reports the new view and resolves the visible ROI region from the
  // production frame sink; the backend + coordinator decide reuse vs.
  // InteractivePrimary vs. DetailPatch (D2). No-op without a backend/image.
  Q_INVOKABLE void   submitViewChange(int kind);

  /// A user Paste into the open image: refused while an automation agent holds control.
  auto               PasteAdjustmentPackage(const alcedo::AdjustmentTransferPackage& package,
                                            const QString& versionDisplayName) -> alcedo::EditorSessionResult;
  /// The Paste of PasteAdjustmentPackage without the agent control check, for automation.
  /// @p attribution names the author of the Paste commit.
  auto RequestPasteAdjustmentPackage(const alcedo::AdjustmentTransferPackage& package,
                                     const QString&                           versionDisplayName,
                                     std::optional<alcedo::EditCommitAttribution> attribution)
      -> alcedo::EditorSessionResult;
  /// Detached copy of the open image's history for Copy Adjustments (see
  /// IEditorSessionBackend::SnapshotHistorySource). False when no image is open.
  auto SnapshotHistorySource(std::shared_ptr<const alcedo::CommitGraph>*      graph,
                             std::shared_ptr<const alcedo::PipelineDocument>* root_document,
                             std::string*                                     error) -> bool;

  // Bound QQuickRhiItem (EditorViewportItem). QPointer may clear after destroy.
  [[nodiscard]] auto presentation_viewport() const -> QObject*;

  [[nodiscard]] auto scope_controller() const -> EditorScopeController* {
    return scope_controller_.get();
  }
  [[nodiscard]] auto inspect_cards() const -> EditorInspectCardsModel* {
    return inspect_cards_.get();
  }
  [[nodiscard]] auto color_probe() const -> EditorColorProbeModel* { return color_probe_.get(); }
  [[nodiscard]] auto detail_inspector() const -> EditorDetailInspector* {
    return detail_inspector_.get();
  }
  [[nodiscard]] auto curve_histogram_controller() const -> EditorCurveHistogramController* {
    return curve_histogram_controller_.get();
  }
  [[nodiscard]] auto eyedropper() const -> EditorEyedropperController* { return eyedropper_.get(); }
  [[nodiscard]] auto mask_creation() const -> EditorMaskCreationAdapter* {
    return mask_creation_.get();
  }
  [[nodiscard]] auto node_selection_source() const -> EditorNodeController* {
    return node_controller_;
  }
  [[nodiscard]] auto session_backend() const -> alcedo::IEditorSessionBackend* {
    return session_backend_;
  }
  auto               EnqueueMaskCreation(alcedo::EditorMaskCreationCommand command) -> bool;
  [[nodiscard]] auto mask_creation_mask_id() const -> alcedo::MaskId;
  [[nodiscard]] auto mask_creation_node_id() const -> alcedo::NodeId;
  [[nodiscard]] auto mask_creation_state() const -> alcedo::EditorMaskCreationState;
  [[nodiscard]] auto mask_creation_source() const -> std::optional<alcedo::MaskSource>;
  [[nodiscard]] auto mask_creation_last_removed_mask_id() const -> alcedo::MaskId;
  [[nodiscard]] auto mask_creation_commands_pending() const -> bool;

  /// The route of the primary presentation target: a frame presented to it reaches the bound
  /// viewport or the headless sink, and the taps of the target observe it. Null when no target
  /// is bound. Callers must read it again after PresentationBindingChanged / StateChanged.
  [[nodiscard]] auto presentation_frame_sink() const -> alcedo::IFrameSink*;
  /// The frame sink that the primary presentation target registered (the frame sink of the bound
  /// viewport or the headless sink), for a caller that reads the state of that sink. Null when no
  /// target is bound.
  [[nodiscard]] auto presentation_target_frame_sink() const -> alcedo::IFrameSink*;
  /// The presentation targets of the editor (#1326). The controller registers the bound viewport
  /// or the headless sink as the primary target; the render port presents to the target that the
  /// intent of a frame names. Lives as long as this controller.
  /**
   * @brief Show @p region of the open image in the registered target @p target, which is not
   *        the editor target (#1489). The target gets a frame now and after each later edit.
   */
  void ShowDetailRegion(alcedo::PresentationSinkId target,
                        const alcedo::ViewportRenderRegion& region);
  /// Forget the region of @p target and cancel its renders. Call before the target leaves the
  /// presentation registry.
  void CloseDetailRegion(alcedo::PresentationSinkId target);
  [[nodiscard]] auto presentation_registry() const -> std::shared_ptr<PresentationRegistry> {
    return presentation_registry_;
  }
  /// Headless host: registers @p sink as the primary presentation target without a QML viewport
  /// and without the scope tap. The sink address becomes the presentation sink id and @p width x
  /// @p height the presentation size, so that an opened image can reach Interactive. Call on the
  /// GUI thread before the first image opens. @p sink must outlive the editor session. Returns
  /// false when no session backend is attached.
  [[nodiscard]] auto BindHeadlessPresentationSink(alcedo::IFrameSink* sink, int width, int height)
      -> bool;

  void               set_filmstrip_collapsed(bool collapsed);
  void               set_filmstrip_expanded_height(double height);
  void               set_filmstrip_scroll_position(double position);
  void               set_active_adjustment_panel(const QString& panel);
  void               set_editor_tool_panel_page(const QString& page);

 signals:
  void StateChanged();
  void HistoryChanged();
  void RenderBusyChanged();
  void RenderDiagnosticsChanged();
  void RenderErrorChanged();
  void RenderProgressChanged();
  // Phase 6C-7: emitted when the backend adjustment snapshot is published.
  void AdjustmentSnapshotChanged();
  void ActionAvailabilityChanged();

  void FilmstripUiChanged();
  void ImageExifChanged();
  void DesktopUiChanged();
  void PresentationBindingChanged();
  /// Result of presenting the coverage preview again after the bound viewport lost the displayed
  /// coverage with its QRhi resources (#514). Not emitted when nothing was presented again
  /// (outcome Rejected). GUI thread.
  void MaskCoveragePresentedAgain(alcedo::EditorMaskCoverageResult result);
  void LastEditedImageChanged();
  // Phase 7A P1: emitted with the typed result of a history/Version operation.
  void HistoryOperationFinished();
  /// The bound node selection source or its primary selection changed.
  void NodeSelectionChanged();
  /// Every result the session publishes, on the controller thread, before the change
  /// notification that the same publication queues.
  void SessionResultObserved(const alcedo::EditorSessionResult& result);

 private:
  void                     LoadFilmstripUiPrefs();
  void                     SaveFilmstripUiPrefs() const;
  void                     LoadDesktopUiPrefs();
  void                     SaveDesktopUiPrefs() const;
  void                     SyncIdentityFromBackend();
  void                     RefreshImageExifDisplay();
  void                     ApplyExifRowText(const alcedo::EditorExifRowText& text);
  void                     ApplyImageIdentity(const alcedo::EditorImageExifDisplay& display);
  /// Enqueue @p patch (std::nullopt means the write was rejected before enqueueing, for
  /// @p rejection) and keep the viewport's interactive present loop in step with @p settled.
  auto EnqueueAdjustmentPatch(std::optional<alcedo::EditorAdjustmentPatch> patch, bool settled,
                              std::string rejection) -> alcedo::EditorSessionResult;
  auto RequestUndoRedo(bool undo) -> alcedo::EditorSessionResult;
  void                     ApplyOpenLocal(uint elementId, uint imageId);
  void                     ApplyCloseLocal();
  void                     SyncViewportIdentity();
  void                     SetPresentationImageIdentity(qulonglong image_id, qulonglong epoch);
  /// Publish the render error record of the backend when it changed and report a new record to
  /// the error record service (#1299).
  void                     SyncRenderError();
  /// Publish renderProgress from the backend when it changed (DN14).
  void                     SyncRenderProgress();
  void                     SyncViewportDisplayConfig();
  /// Register @p target as the primary presentation target under @p id, after the target this
  /// controller registered before goes. @p observe_scope attaches the scope tap of slot 0 to it.
  void RegisterPresentationTarget(alcedo::PresentationSinkId id, PresentationTarget target,
                                  bool observe_scope);
  /// Unregister the targets this controller registered (the primary target and the comparison
  /// target); waits for the frames in flight to them.
  void                     UnregisterPresentationTarget();
  /// Register photo slot 1 of @p item as the comparison target: side B of a comparison presents
  /// there (#1326 step 3). The backend gets its id.
  void                     RegisterComparisonTarget(editor_rhi::EditorViewportItem* item);
  /// The render region of a detail frame of the primary target, or nullopt without a target.
  [[nodiscard]] auto       presentation_view_region() const
      -> std::optional<alcedo::ViewportRenderRegion>;
  /// A render-reference frame of photo slot @p slot of @p item was presented: map the view of
  /// slot 1 to the new geometry, and render the detail regions of a zoomed view when a new
  /// comparison pair or the editor document after a comparison arrived (#1326 step 3).
  void                     OnPhotoSlotGeometryChanged(editor_rhi::EditorViewportItem* item,
                                                      int                             slot);
  void                     SyncAlbumHdrFlagFromSnapshot();
  /// Show the open photo's edit state (head commit time and name of the active Version) on
  /// its Library card and filmstrip tile. Runs once per history revision, so a commit, an
  /// undo or redo, a head move, a Version switch, and a reset update the edit mark at once,
  /// before the journaled edits are written to storage.
  void                     SyncAlbumEditStateFromHistory();
  void                     InstallBackendNotifier();
  void                     ApplyActionAvailability();
  void                     PublishRenderProgressIfChanged();
  void                     SyncBackgroundActionRestrictions();
  /// The reason why a user state change is refused now (an automation agent holds control), or
  /// an empty string. Read only by the user-facing entry points.
  [[nodiscard]] auto       UserStateChangeRefusalText() const -> QString;
  /// A Rejected result with @p message, without a backend call.
  [[nodiscard]] auto RejectedResult(const QString& message) const -> alcedo::EditorSessionResult;
  void                     SetCloseInFlight(bool in_flight);
  void                     SetPersistInFlight(bool in_flight);
  [[nodiscard]] qulonglong SessionEpoch() const;
  /// Apply a publisher event to QML properties and emit HistoryOperationFinished.
  void ApplyPublishedHistory(const EditorHistoryOperationPublisher::Published& published);
  /// Reject at the controller boundary without calling the backend.
  void PublishHistoryRejected(const QString& action, const QString& message,
                              const QString& selected_id = {});
  /// PublishHistoryRejected, and the Rejected result that the Request* commands return.
  auto RejectHistoryAction(const QString& action, const QString& message,
                           const QString& selected_id = {}) -> alcedo::EditorSessionResult;
  /// Publish the invokable return value and track async pending when needed.
  void PublishHistoryInvokableReturn(const QString&                     action,
                                     const alcedo::EditorSessionResult& result,
                                     const QString&                     selected_id = {});
  /// Correlate an async backend result observer delivery to a pending action.
  void OnBackendSessionResult(const alcedo::EditorSessionResult& result);
  void SetActiveAdjustmentPanel(const QString& panel, bool request_view);
  void SyncMaskAdjustmentPanel();
  /// Show the request of the curve histogram owner on the backend, or hide it (issue #888).
  void ApplyCurveHistogramRequest();
  /// Grade of the curve input histogram: the node of the `curve` field of @p projection, or none.
  void SyncCurveHistogramGrade(const alcedo::EditorPanelProjection& projection);
  /// Node of the HSL eyedropper (#1461): the node of the `hls` field of @p projection, or none.
  void SyncEyedropperGrade(const alcedo::EditorPanelProjection& projection);
  /// Show the Compare page while the backend comparison is open, and restore the panel that was
  /// active before it when the comparison closes.
  void SyncComparisonAdjustmentPanel();
  [[nodiscard]] static auto       NormalizeAdjustmentPanel(const QString& panel) -> QString;
  [[nodiscard]] static auto       NormalizeToolPanelPage(const QString& page) -> QString;

  alcedo::IEditorSessionBackend*  session_backend_    = nullptr;
  InteractionPolicyController*    interaction_policy_ = nullptr;
  IAlbumCatalog*                  album_catalog_      = nullptr;
  QPointer<EditorNodeController>  node_controller_;
  EditorActionAvailabilityModel   actions_;
  /// Focused correlator for history/Version operation events (R4). Owns
  /// operation ids, pending-async state, and the last published map.
  EditorHistoryOperationPublisher history_ops_;
  // Local mirror when no backend is injected (legacy shell tests).
  bool                            active_                    = false;
  uint                            element_id_                = 0;
  /// A source change to apply when the same image becomes interactive.
  std::optional<std::pair<uint, uint>> source_reload_pending_;
  /// Keep the next presentation identity while the session owner processes the reload.
  std::uint64_t                        source_reload_operation_id_ = 0;
  uint                            image_id_                  = 0;
  uint                            last_element_id_           = 0;
  uint                            last_image_id_             = 0;
  qulonglong                      session_generation_        = 0;
  alcedo::EditorSessionState      session_state_             = alcedo::EditorSessionState::NoImage;
  bool                            filmstrip_collapsed_       = false;
  double                          filmstrip_expanded_height_ = 168.0;
  double                          filmstrip_scroll_position_ = 0.0;
  // Phase 6C-7: cached adjustment snapshot for QML panel loading.
  mutable QVariantMap             adjustment_snapshot_;
  /// When true, OnBackendChanged still refreshes the cached snapshot map but
  /// does not emit AdjustmentSnapshotChanged. Kept so a later owner completion
  /// can suppress panel reload while a pointer drag is still on the stack.
  bool                            suppress_snapshot_publish_     = false;
  // Phase 7A R2: last history revision observed from the backend. OnBackendChanged
  // emits HistoryChanged only when the backend's history_revision advances, so
  // render/preview/task notifications no longer trigger a history projection.
  std::uint64_t                   last_history_revision_         = 0;
  /// Last panel projection session_generation applied to adjustment_snapshot_.
  /// A matching generation merges changed fields; a new generation replaces.
  std::uint64_t                   last_applied_panel_generation_ = 0;
  bool                            last_published_render_busy_    = false;
  QString                         last_published_inflight_reason_;
  bool                            close_in_flight_               = false;
  bool                            persist_in_flight_             = false;
  bool                            persist_observed_saving_       = false;
  /// Operation id of the admitted PersistCurrentImage. Its terminal result
  /// clears persist_in_flight_ even when no Saving state was ever observed.
  std::uint64_t                   persist_operation_id_          = 0;
  QString                         close_error_;
  QString                         persist_error_;

  QString                         active_adjustment_panel_       = QStringLiteral("tone");
  QString                         panel_before_mask_edit_        = QStringLiteral("tone");
  bool                            mask_edit_was_active_          = false;
  QString                         panel_before_comparison_       = QStringLiteral("tone");
  bool                            comparison_was_active_         = false;
  bool                            mask_panel_transition_         = false;
  QString                         editor_tool_panel_page_;
  std::function<alcedo::EditorImageExifDisplay(uint)> image_exif_reader_;
  uint                                                exif_image_id_           = 0;
  qulonglong                                          exif_session_generation_ = 0;
  QString                 exif_line_text_     = QString::fromUtf8("\xE2\x80\x94");
  QString                 exif_shutter_text_  = QString::fromUtf8("\xE2\x80\x94");
  QString                 exif_iso_text_      = QString::fromUtf8("\xE2\x80\x94");
  QString                 exif_aperture_text_ = QString::fromUtf8("\xE2\x80\x94");
  QString                 exif_focal_text_    = QString::fromUtf8("\xE2\x80\x94");
  QString                      auto_lens_make_;
  /// The last published render error record, for the change signal of the property.
  QVariantMap                  render_error_;
  QPointer<ErrorRecordService> error_records_;
  QVariantMap             render_progress_;
  QString                 auto_lens_model_;
  QString                 camera_make_;
  QString                 camera_model_;
  QString                 image_file_name_;
  QString                 exif_lens_text_;
  QPointer<QObject>       presentation_viewport_;
  QPointer<QObject>       interaction_controller_;
  QMetaObject::Connection interaction_view_change_connection_;
  QMetaObject::Connection interaction_policy_connection_;
  QMetaObject::Connection presented_geometry_connection_;
  // Maps the view of photo slot 1 when a frame of either slot is presented (#1326 step 3).
  QMetaObject::Connection photo_slot_geometry_connection_;
  // Forwards viewport suspension (minimize/hide) so refused frames render again on resume.
  QMetaObject::Connection presentation_suspended_connection_;
  // Presents the coverage preview again when the viewport dropped it with its QRhi resources.
  QMetaObject::Connection mask_coverage_lost_connection_;
  // Unregisters the target of a viewport destroyed without unbindPresentationViewport.
  QMetaObject::Connection viewport_destroyed_connection_;
  mutable std::unique_ptr<EditorScopeController> scope_controller_;
  std::unique_ptr<EditorInspectCardsModel>       inspect_cards_;
  std::unique_ptr<EditorDetailInspector>         detail_inspector_;
  std::unique_ptr<EditorColorProbeModel>         color_probe_;
  /// Shared with the render port, which may hold it past this controller; the controller
  /// unregisters its targets and the scope taps in its destructor.
  std::shared_ptr<PresentationRegistry>          presentation_registry_ =
      std::make_shared<PresentationRegistry>();
  /// The target this controller registered (the bound viewport or headless sink), or 0.
  alcedo::PresentationSinkId            presentation_target_id_ = 0;
  /// Photo slot 1 of the bound viewport, registered as the target of side B of a comparison
  /// (#1326 step 3), or 0. The scope tap of slot 1 observes it.
  alcedo::PresentationSinkId                      comparison_target_id_    = 0;
  /// True while SetComparisonPresentation shows a comparison: the scope cards follow their
  /// source.
  bool                                            comparison_presented_    = false;
  /// Set when a comparison closes with a refresh: the next frame of slot 0 is the editor
  /// document again, and a zoomed view renders its detail region for it.
  bool                                  detail_after_comparison_ = false;
  std::unique_ptr<EditorCurveHistogramController> curve_histogram_controller_;
  std::unique_ptr<EditorEyedropperController>     eyedropper_;
  std::unique_ptr<EditorMaskCreationAdapter>     mask_creation_;
  std::shared_ptr<alcedo::MaskThumbnailService>  mask_thumbnail_service_;
};

}  // namespace alcedo::ui
