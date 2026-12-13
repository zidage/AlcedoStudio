import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Alcedo.Main 1.0

// Unified editor workspace shell. The viewport is a QQuickRhiItem-backed
// presentation surface; the surrounding shell remains QML-owned.
Item {
    id: root
    objectName: "editorWorkspace"

    property var theme: null
    property var host: null
    property var workspaceRouter: appModules.workspaceRouter
    property var editorSession: appModules.editorSession
    property var editorBehavior: appModules ? appModules.editorBehavior : null
    property var aiDenoise: appModules.editorAiDenoise
    // The image of the viewport before the first frame of a photo (AI Denoise plan, DN14).
    property var viewportPlaceholder: appModules.editorPlaceholder
    property var interactionPolicy: appModules.interactionPolicy
    property Item blurSource: null
    // True while the workspace width follows the collections sidebar fold (WorkspaceHost). The
    // viewport keeps its size and scales the presented frame, and renders once at the final size.
    property bool geometryAnimating: false

    readonly property color colPanel: theme ? theme.colGlassPanel : "#1C1C1D"
    readonly property color colStroke: theme ? theme.colGlassStroke : Qt.rgba(1, 1, 1, 0.08)
    readonly property color colText: theme ? theme.colText : "#F5F1EA"
    readonly property color colMuted: theme ? theme.colTextMuted : "#AAA59D"
    readonly property color colAccent: theme ? theme.colAccentPrimary : "#457B9D"
    readonly property color colBg: theme ? theme.colBgCanvas : "#111214"
    readonly property color colDeep: theme ? theme.colBgDeep : "#0C0D0F"
    readonly property color colHover: theme ? theme.colHover : Qt.rgba(1, 1, 1, 0.07)
    // Card surface family — shared with the Library grid (see DESIGN.md). The
    // viewport placeholder resolves here so it matches the editor card family.
    readonly property color colCardSurface: theme ? theme.colCardSurface : "#161719"
    readonly property color colCardBorder: theme ? theme.colCardBorder : Qt.rgba(1, 1, 1, 0.08)
    readonly property int panelRadius: theme ? theme.panelRadius : 12
    readonly property int controlRadius: theme ? theme.controlRadius : 10
    readonly property string headlineFont: theme ? theme.headlineFontFamily : appTheme.headlineFontFamily
    // The session backend may finish closing after the router has entered the
    // explicit empty-editor route; require both sources to agree before
    // exposing image-only controls or presentation state.
    readonly property bool hasImage: editorSession
                                     && editorSession.hasImage
                                     && focusedElementId > 0
                                     && focusedImageId > 0
    readonly property bool recoveryPending: !!(editorSession
                                               && editorSession.actions
                                               && (editorSession.actions.canRetrySave
                                                   || editorSession.actions.canDiscardAndContinue
                                                   || editorSession.actions.canCancelPendingNavigation))
    readonly property bool editorControlsEnabled: !!(root.hasImage
                                                     && editorSession
                                                     && editorSession.actions
                                                     && editorSession.actions.canEdit)
    // False while an automation agent holds control: the adjustment controls and the mask
    // commands are disabled, and the viewport keeps pan and zoom.
    readonly property bool userCanChangeState: !interactionPolicy
                                               || interactionPolicy.canChangeStateAsUser
    readonly property bool editorEditControlsEnabled: editorControlsEnabled && userCanChangeState
    // View navigation and the viewport pointer. The AI Mask edit lease blocks document edits
    // (canEdit is false), but its prompts and pan/zoom stay available (SM9 section 1).
    // A presented comparison pair keeps zoom and pan too (#1326 step 3).
    readonly property bool viewportInputEnabled: editorControlsEnabled
                                                 || !!(root.hasImage && aiMaskTool
                                                       && aiMaskTool.active)
                                                 || (root.hasImage && root.comparisonShown)
    readonly property var maskCreation: editorSession ? editorSession.maskCreation : null
    // The AI Mask tool takes the left button for its Point, Box, or Path prompt tool while its
    // edit is open; the middle button and the wheel keep pan and zoom.
    readonly property var aiMaskTool: appModules ? appModules.aiMaskTool : null
    readonly property bool aiMaskToolActive: !!(aiMaskTool && aiMaskTool.active)
    readonly property bool aiMaskOwnsLeftButton: !!(aiMaskTool && aiMaskTool.ownsLeftButton)
    readonly property bool maskOwnsLeftButton: !!(maskCreation && maskCreation.ownsLeftButton)
                                               || aiMaskOwnsLeftButton
    // An armed eyedropper (#1458) takes the left button: a click samples the photograph. The
    // middle button, the wheel, and the pinch keep pan and zoom.
    readonly property var eyedropper: editorSession ? editorSession.eyedropper : null
    readonly property bool eyedropperOwnsLeftButton: !!(eyedropper && eyedropper.ownsLeftButton)
    // A tool owns the left button: no left-button pan and no double-click zoom.
    readonly property bool toolOwnsLeftButton: maskOwnsLeftButton || eyedropperOwnsLeftButton

    // The crop tool and a mask tool take the left button from the eyedropper.
    onMaskOwnsLeftButtonChanged: {
        if (maskOwnsLeftButton && eyedropper)
            eyedropper.disarm()
    }
    property var comparison: appModules.editorComparison
    readonly property bool comparisonActive: !!(comparison && comparison.active)
    // The viewport draws the pair in its photo slots (#1326 step 3).
    readonly property bool comparisonShown: comparisonActive && comparison.status === "ready"
    // Side by side, each half of the viewport shows the same view of its side.
    readonly property bool comparisonSideBySide: comparisonShown
                                                 && comparison.displayMode === "complete"
    readonly property bool comparisonTopBottom: !!(comparison
                                                   && comparison.orientation === "vertical")
    // The color probe (#1388): the live sample under the pointer and the pins.
    readonly property var colorProbe: editorSession ? editorSession.colorProbe : null
    readonly property bool colorProbeShown: root.hasImage && root.colorProbe !== null
                                            && root.colorProbe.available

    function bindMaskOverlay() {
        if (maskCreation && editorOverlayItem)
            maskCreation.bindOverlayItem(editorOverlayItem)
    }

    onMaskCreationChanged: bindMaskOverlay()
    readonly property var renderDiagnostics: editorSession ? editorSession.renderDiagnostics : ({})
    readonly property string inflightRenderReason: renderDiagnostics.inflightReason || ""
    // Edits of the shown photo use the small corner indicator; Mask edits and the Mask range
    // coverage are edits of the shown photo too (#944).
    readonly property bool adjustmentRenderBusy: editorSession
                                                 && editorSession.renderBusy
                                                 && (inflightRenderReason === "InteractiveAdjustment"
                                                     || inflightRenderReason === "SettledAdjustment"
                                                     || inflightRenderReason === "SettledMaskEdit"
                                                     || inflightRenderReason === "MaskCoverageProbeChanged")
    readonly property int focusedElementId: workspaceRouter ? Number(workspaceRouter.elementId) : 0
    readonly property int focusedImageId: workspaceRouter ? Number(workspaceRouter.imageId) : 0

    // Focus order: viewport → side panels → filmstrip handle. Returning to the
    // library is owned by the shared main-window navigation, not by an
    // editor-local control.
    Component.onCompleted: {
        if (!hasImage) {
            emptyStatePrompt.forceActiveFocus()
        } else {
            viewportSlot.forceActiveFocus()
        }
    }

    // Explicit minimum center viewport width. Side panels never swap places
    // under a narrow window; the center column holds this floor instead.
    readonly property int minimumViewportWidth: 360

    ColumnLayout {
        anchors.fill: parent
        spacing: appTheme.spaceMd

        // ── Main editor body ────────────────────────────────────────────
        // Desktop order (non-negotiable): tool rail with the Inspect cards
        // (scopes) left, viewport center, adjustment stack right.
        RowLayout {
            id: editorDesktopRow
            objectName: "editorDesktopRow"
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: appTheme.spaceMd

            // Left: editor tool rail (+ expandable History / Versions / Nodes panel).
            // objectName is set inside the component (editorWorkspaceRail).
            EditorWorkspaceRail {
                id: historyVersionsRail
                Layout.fillHeight: true
                theme: root.theme
                host: root.host
                editorSession: root.editorSession
                interactionPolicy: root.interactionPolicy
                viewInteraction: editorInteraction
                comparison: root.comparison
                adjustmentTransfer: appModules.adjustmentTransfer
                recoveryPending: root.recoveryPending
                blurSource: root.blurSource
                // The panel never takes the viewport below its minimum. Uses the stack's
                // requested width, not its clamped or laid-out width, so the two side
                // columns cannot resize each other in a loop (#1401).
                maximumPanelWidth: editorDesktopRow.width - historyVersionsRail.railWidth
                                   - historyVersionsRail.panelGap - root.minimumViewportWidth
                                   - adjustmentStack.requestedPanelWidth
                                     * adjustmentStack.stackExpandProgress
                                   - editorDesktopRow.spacing * 2
            }

            // Center column: viewport + filmstrip
            ColumnLayout {
                id: centerColumn
                objectName: "editorCenterColumn"
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumWidth: root.minimumViewportWidth
                spacing: appTheme.spaceMd

                Rectangle {
                    id: viewportSlot
                    objectName: "editorViewportSlot"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    radius: root.panelRadius
                    color: root.colCardSurface
                    border.width: 1
                    border.color: root.colCardBorder
                    clip: true
                    activeFocusOnTab: true
                    focus: true
                    Accessible.role: Accessible.Canvas
                    Accessible.name: qsTr("Editor viewport")
                    Accessible.description: root.hasImage
                                            ? qsTr("Image viewport")
                                            : qsTr("Empty viewport")

                    // No-image empty state — centered localized prompt.
                    Column {
                        id: emptyStatePrompt
                        objectName: "editorEmptyState"
                        anchors.centerIn: parent
                        width: Math.min(parent.width - 48, 420)
                        spacing: appTheme.spaceMd
                        visible: !root.hasImage
                        activeFocusOnTab: true
                        Accessible.role: Accessible.StaticText
                        Accessible.name: qsTr("Select an image to edit")

                        Label {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: qsTr("Select an image to edit")
                            font.family: root.headlineFont
                            font.pixelSize: appTheme.fontSizeHeadline
                            font.weight: appTheme.fontWeightHeading
                            color: root.colText
                            horizontalAlignment: Text.AlignHCenter
                        }
                        Label {
                            width: parent.width
                            wrapMode: Text.WordWrap
                            horizontalAlignment: Text.AlignHCenter
                            text: qsTr("Open an image from the library, or keep this workspace ready for search results.")
                            color: root.colMuted
                            font.pixelSize: appTheme.fontSizeTitle
                        }
                    }

                    // Interaction owns zoom/pan/crop state. The RHI viewport only
                    // presents photograph layers; overlays are a separate QSG item.
                    EditorInteractionController {
                        id: editorInteraction
                        objectName: "editorInteractionController"
                        interactionEnabled: root.viewportInputEnabled
                        cropFitMargin: appTheme.spaceXl
                    }

                    EditorViewportItem {
                        id: editorViewportItem
                        objectName: "editorViewportItem"
                        anchors.centerIn: parent
                        width: viewportSlot.stageWidth
                        height: viewportSlot.stageHeight
                        scale: viewportSlot.stageScale
                        visible: root.hasImage
                        // imageIdentity is the durable DB id; sessionEpoch is stamped
                        // from EditorSessionController::SyncViewportIdentity on the GUI thread.
                        imageIdentity: root.focusedImageId
                        // Mask coverage composite style (presentation only, no photo render).
                        maskCoverageColor: appTheme.maskCoverageTintColor
                        maskCoverageOpacity: appTheme.maskCoverageTintOpacity
                        Accessible.role: Accessible.Canvas
                        Accessible.name: qsTr("Image viewport")

                        Component.onCompleted: {
                            viewportSlot.ensurePresentationBinding()
                            if (root.editorSession) {
                                root.editorSession.bindInteractionController(editorInteraction)
                            }
                            if (root.aiMaskTool) {
                                root.aiMaskTool.bindInteractionItem(editorInteraction)
                            }
                        }
                        Component.onDestruction: {
                            if (root.aiMaskTool) {
                                root.aiMaskTool.bindInteractionItem(null)
                            }
                            if (root.editorSession) {
                                root.editorSession.bindInteractionController(null)
                                root.editorSession.unbindPresentationViewport()
                            }
                        }

                        // Pipeline frame size → render reference for crop/zoom math.
                        // DirectFrameSink only emits this for render-reference frames
                        // (InteractivePrimary / QualityBase full frames). DetailPatch
                        // ROI sizes must not rewrite reference geometry or the high-res
                        // zoom patch fails SameRoi / viewport coverage.
                        // Use setRenderReferenceSize (not force): reconcile only when
                        // the size actually changes. Force-applying on every settled
                        // frame re-clamps pan/zoom and was causing FIT snaps after
                        // detail/quality handoff. Image switches clear ref via
                        // resetPresentationStateForNewImage before the first frame.
                        // The source size comes from the presented frame's geometry
                        // (EditorInteractionController::setDisplayedMaskGeometry), never
                        // from a frame size.
                        onTargetSizeRequested: function (w, h) {
                            if (w > 0 && h > 0)
                                editorInteraction.setRenderReferenceSize(w, h)
                        }
                    }

                    EditorOverlayItem {
                        id: editorOverlayItem
                        objectName: "editorOverlayItem"
                        anchors.centerIn: parent
                        width: viewportSlot.stageWidth
                        height: viewportSlot.stageHeight
                        scale: viewportSlot.stageScale
                        visible: root.hasImage
                        interaction: editorInteraction
                        cropGuideIndex: root.editorBehavior ? root.editorBehavior.cropGuideIndex : 0
                        cropGuideVisibility: root.editorBehavior
                                             ? root.editorBehavior.cropGuideVisibility : 0
                        cropGuideOrientation: root.editorBehavior
                                              ? Math.max(0, root.editorBehavior.cropGuideOrientation) : 0
                        cropPanelInputActive: adjustmentStack.cropPanelInputActive
                        maskOverlayControlColor: appTheme.maskOverlayControlColor
                        maskOverlayControlOutlineColor: appTheme.maskOverlayControlOutlineColor
                        maskOverlayInactiveColor: appTheme.maskOverlayInactiveColor
                        maskOverlayHandleRadius: appTheme.maskOverlayHandleRadius
                        maskOverlayHandleOutlineWidth: appTheme.maskOverlayHandleOutlineWidth
                        maskOverlayStrokeWidth: appTheme.maskOverlayStrokeWidth
                        maskOverlayAntialiasWidth: appTheme.maskOverlayAntialiasWidth
                        maskOverlayGuideOuterWidth: appTheme.maskOverlayGuideOuterWidth
                        maskOverlayGuideInnerWidth: appTheme.maskOverlayGuideInnerWidth
                        maskOverlayGripOuterWidth: appTheme.maskOverlayGripOuterWidth
                        maskOverlayGripInnerWidth: appTheme.maskOverlayGripInnerWidth
                        // Overlay must sit above the photograph and receive no
                        // exclusive mouse grab — handlers below own input.
                        z: 2
                        Component.onCompleted: root.bindMaskOverlay()
                    }

                    // Before the first frame: the library thumbnail of the photo, or its camera
                    // preview (DN14). It covers the viewport (an earlier photo or an empty
                    // target), fitted like the frame at the fit zoom, until the viewport has
                    // composed a frame after it showed. `presentationAvailable` only says that
                    // the viewport has a render target, which it has before any frame.
                    Image {
                        id: viewportPlaceholderImage
                        objectName: "editorViewportPlaceholder"
                        anchors.centerIn: parent
                        width: viewportSlot.stageWidth
                        height: viewportSlot.stageHeight
                        scale: viewportSlot.stageScale
                        visible: root.hasImage && source.toString().length > 0
                                 && status === Image.Ready
                        source: root.hasImage && root.viewportPlaceholder
                                ? root.viewportPlaceholder.source : ""
                        fillMode: Image.PreserveAspectFit
                        cache: false
                        smooth: true
                        mipmap: true
                        // Above the viewport item, under the overlays and the status chrome.
                        z: 2.5

                        // The composed frames of the viewport when this image showed.
                        property real composedAtShow: 0
                        readonly property bool frameComposedSinceShow:
                            visible && editorViewportItem.presentedFrameCount > composedAtShow
                        onSourceChanged: composedAtShow = editorViewportItem.presentedFrameCount
                        onFrameComposedSinceShowChanged: {
                            if (frameComposedSinceShow && root.viewportPlaceholder)
                                root.viewportPlaceholder.release()
                        }
                    }

                    // Spinner / status remain ordinary QML (not baked into the RHI pass).
                    Label {
                        objectName: "editorViewportStatus"
                        anchors.centerIn: parent
                        visible: root.hasImage && !editorViewportItem.presentationAvailable
                                 && !aiDenoiseErrorCard.visible
                                 && !viewportPlaceholderImage.visible
                        text: qsTr("Preparing image viewport")
                        color: root.colMuted
                        font.pixelSize: appTheme.fontSizeSection
                        z: 3
                    }

                    // Phase 5D: render-coordinator busy indicator. Visible only
                    // after the viewport is presenting and the coordinator has
                    // in-flight/pending work (interactive drag, settled quality
                    // pass, or detail patch). Bound to EditorSessionController.
                    // renderBusy, which reflects coordinator diagnostics — never
                    // a pipeline task object (D6).
                    // LoadingSpinner, not BusyIndicator: a render-thread animator halves the
                    // GUI frame rate while it runs (every slider drag shows these marks).
                    LoadingSpinner {
                        objectName: "editorRenderBusyIndicator"
                        anchors.centerIn: parent
                        visible: root.hasImage
                                && editorViewportItem.presentationAvailable
                                && root.editorSession
                                && root.editorSession.renderBusy
                                && !root.adjustmentRenderBusy
                                && !renderProgress.showing
                        running: visible
                        z: 3
                    }

                    // The steps of a render that reads the RAW file or runs the AI Denoise model
                    // (DN14): a pill and a bar at the bottom of the viewport.
                    EditorRenderProgress {
                        id: renderProgress
                        anchors.fill: parent
                        progress: root.hasImage && root.editorSession
                                  ? root.editorSession.renderProgress : ({})
                        z: 3
                    }

                    LoadingSpinner {
                        objectName: "editorAdjustmentRenderBusyIndicator"
                        anchors.top: parent.top
                        anchors.right: parent.right
                        anchors.margins: appTheme.spaceSm
                        width: 18
                        height: 18
                        visible: root.hasImage
                                 && editorViewportItem.presentationAvailable
                                 && root.adjustmentRenderBusy
                        running: visible
                        z: 3
                    }

                    // The AI Denoise error of the open photo (AI Denoise plan, DN7). It blurs the
                    // viewport and stays until a frame of the photo is ready.
                    EditorAiDenoiseErrorCard {
                        id: aiDenoiseErrorCard
                        anchors.fill: parent
                        blurSource: editorViewportItem
                        record: root.hasImage && root.editorSession
                                ? root.editorSession.renderError : ({})
                        controlsEnabled: root.editorEditControlsEnabled
                        z: 4
                        onManageRequested: {
                            if (root.host && root.host.openAiModelSettings)
                                root.host.openAiModelSettings()
                        }
                        onTurnOffRequested: {
                            if (root.aiDenoise)
                                root.aiDenoise.turnOff()
                        }
                    }

                    // A render error record of the photo scope (#1299): the frame of the open
                    // photo cannot be rendered. The AI Denoise card above shows the ai_denoise_*
                    // records; a record of the backend or the function scope shows in the backend
                    // error dialog or the notice. It stays until a frame of the photo is ready.
                    ViewportRenderAlert {
                        id: renderErrorAlert
                        objectName: "editorRenderErrorAlert"
                        readonly property var record: root.hasImage && root.editorSession
                                                      ? root.editorSession.renderError : ({})
                        readonly property bool shown: !aiDenoiseErrorCard.visible
                                                      && record.scope === "photo"
                        anchors.fill: parent
                        blurSource: editorViewportItem
                        title: shown && record.title !== undefined ? String(record.title) : ""
                        detail: shown && record.detail !== undefined ? String(record.detail) : ""
                        z: 4
                    }

                    // Crop rotation label (text overlay, not QSG).
                    Rectangle {
                        id: cropAngleBadge
                        objectName: "editorCropAngleBadge"
                        visible: root.hasImage
                                 && editorInteraction.cropOverlayVisible
                                 && editorInteraction.overlayGeometryValid
                        x: Math.min(Math.max(0, editorInteraction.angleBadgeItemPos.x + 10),
                                    Math.max(0, parent.width - width - 4))
                        y: Math.min(Math.max(0, editorInteraction.angleBadgeItemPos.y - height * 0.5),
                                    Math.max(0, parent.height - height - 4))
                        width: cropAngleLabel.implicitWidth + 14
                        height: cropAngleLabel.implicitHeight + 10
                        radius: appTheme.badgeRadius
                        color: Qt.rgba(18 / 255, 18 / 255, 18 / 255, 210 / 255)
                        z: 4

                        Label {
                            id: cropAngleLabel
                            anchors.centerIn: parent
                            text: qsTr("%1°").arg(editorInteraction.rotationLabelDegrees.toFixed(1))
                            color: Qt.rgba(1, 1, 1, 0.96)
                            font.pixelSize: appTheme.fontSizeBody
                            font.family: appTheme.dataFontFamily
                        }
                    }

                    // Zoom readout (status chrome). True zoom: 100% = 1:1 (one
                    // source-image pixel per screen pixel), derived from the full
                    // image and viewport — independent of the 2K preview cap. At
                    // fit (zoom field 1.0) the readout shows "FIT" instead of a %.
                    // AI Mask input (QSG): the markers of the open prompt group, the stroke or
                    // box that the left button draws, the outline of the selected people, and
                    // the cursor of the selected prompt tool. Released input runs the model.
                    AiMaskInputOverlayItem {
                        id: aiMaskInputOverlay
                        objectName: "editorAiMaskInputOverlay"
                        anchors.centerIn: parent
                        width: viewportSlot.stageWidth
                        height: viewportSlot.stageHeight
                        scale: viewportSlot.stageScale
                        visible: root.hasImage && root.aiMaskToolActive
                        interaction: editorInteraction
                        promptSteps: root.aiMaskTool ? root.aiMaskTool.promptSteps : []
                        liveInput: root.aiMaskTool ? root.aiMaskTool.liveInput : ({})
                        personBoxes: root.aiMaskTool ? root.aiMaskTool.selectedPersonBoxes : []
                        highlightedPersonBox: root.aiMaskTool
                                              ? root.aiMaskTool.highlightedPersonBox
                                              : Qt.rect(0, 0, 0, 0)
                        cursorVisible: root.aiMaskOwnsLeftButton && viewportHover.hovered
                        cursorKind: root.aiMaskTool ? root.aiMaskTool.promptTool : ""
                        cursorPosition: viewportHover.point.position
                        cursorAdd: !(root.aiMaskTool && root.aiMaskTool.subtract)
                        cursorBusy: !!(root.aiMaskTool && root.aiMaskTool.busy)
                        addColor: appTheme.aiMaskInputAddColor
                        subtractColor: appTheme.aiMaskInputSubtractColor
                        lineColor: appTheme.maskOverlayControlColor
                        outlineColor: appTheme.maskOverlayControlOutlineColor
                        inactiveColor: appTheme.maskOverlayInactiveColor
                        z: 4
                    }

                    // The color probe markers (#1388), in the interaction space: the stage, or
                    // its first half while a comparison shows its sides side by side. The second
                    // half has its own layer. During a comparison each layer shows the values of
                    // the side under it (step 4).
                    Item {
                        anchors.centerIn: parent
                        width: viewportSlot.stageWidth
                        height: viewportSlot.stageHeight
                        scale: viewportSlot.stageScale
                        visible: root.colorProbeShown
                        z: 4

                        // The photo slot of the first side: B when the sides are swapped.
                        readonly property int firstSlot: root.comparisonActive
                                                         && root.comparison.swapped ? 1 : 0

                        EditorColorProbeMarkers {
                            id: colorProbeMarkers
                            objectName: "editorColorProbeMarkers"
                            width: viewportSlot.interactionWidth
                            height: viewportSlot.interactionHeight
                            probe: root.colorProbe
                            interaction: editorInteraction
                            slot: parent.firstSlot
                            divided: root.comparisonShown && !root.comparisonSideBySide
                            dividerVertical: root.comparisonTopBottom
                            dividerPosition: root.comparison ? root.comparison.dividerPosition : 0.5
                            dividerSlot: 1 - parent.firstSlot
                        }

                        EditorColorProbeMarkers {
                            objectName: "editorColorProbeSecondMarkers"
                            x: root.comparisonTopBottom ? 0 : viewportSlot.interactionWidth
                            y: root.comparisonTopBottom ? viewportSlot.interactionHeight : 0
                            width: viewportSlot.interactionWidth
                            height: viewportSlot.interactionHeight
                            visible: root.comparisonSideBySide
                            probe: visible ? root.colorProbe : null
                            interaction: editorInteraction
                            slot: 1 - parent.firstSlot
                        }
                    }

                    Label {
                        objectName: "editorZoomReadout"
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        anchors.margins: 10
                        visible: root.hasImage
                        text: editorInteraction.zoom > 1.0001
                              ? qsTr("%1%").arg(Math.round(editorInteraction.trueZoom * 100))
                              : qsTr("FIT")
                        color: root.colMuted
                        font.pixelSize: appTheme.fontSizeBody
                        font.weight: appTheme.fontWeightStrong
                        z: 4
                    }

                    // Pointer handlers call the typed interaction surface. They do
                    // not own crop math or view transform state.
                    HoverHandler {
                        id: viewportHover
                        enabled: root.viewportInputEnabled
                        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
                        // HoverHandler owns the platform cursor (Item has no cursorShape).
                        // BitmapCursor marks the Crop rotate zones: EditorOverlayItem
                        // shows that bitmap cursor, so it is not applied here.
                        // The AI Mask tool draws its own cursor in aiMaskInputOverlay.
                        // An armed eyedropper shows a cross.
                        cursorShape: root.aiMaskOwnsLeftButton
                                     ? Qt.BlankCursor
                                     : root.eyedropperOwnsLeftButton
                                     ? Qt.CrossCursor
                                     : (editorInteraction.hasCustomCursor
                                        && editorInteraction.cursorShape !== Qt.BitmapCursor
                                        ? editorInteraction.cursorShape
                                        : Qt.ArrowCursor)
                        onPointChanged: {
                            if (viewportHover.hovered) {
                                const hoverOffset = viewportSlot.interactionOffset(
                                            point.position.x, point.position.y)
                                editorInteraction.handleHoverMove(point.position.x - hoverOffset.x,
                                                                  point.position.y - hoverOffset.y)
                                if (root.maskCreation)
                                    root.maskCreation.handleHover(point.position.x, point.position.y)
                                viewportSlot.colorProbeHoverPoint =
                                        Qt.point(point.position.x - hoverOffset.x,
                                                 point.position.y - hoverOffset.y)
                                viewportSlot.updateLiveColorSample()
                            }
                        }
                        onHoveredChanged: viewportSlot.updateLiveColorSample()
                    }

                    // PointHandler records the true press position (no drag-distance
                    // threshold). DragHandler would only activate after the system
                    // drag distance, which lost crop-corner hit tests and click-zoom.
                    // Mask left-button drawing stays on this handler: a second
                    // DragHandler must not also write samples. Double-tap is
                    // disabled while Mask owns the left button so its grab cannot
                    // end the stream on the first press.
                    PointHandler {
                        id: viewportPointer
                        objectName: "editorViewportPointer"
                        enabled: root.viewportInputEnabled
                        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.TouchScreen | PointerDevice.Stylus
                        acceptedButtons: Qt.LeftButton | Qt.MiddleButton
                        property int _activeButton: Qt.LeftButton
                        property bool _pressed: false
                        property bool _maskStream: false
                        property bool _aiMaskStream: false
                        // Left press of an armed eyedropper: the release samples the press point.
                        property bool _eyedropperPress: false
                        property point _eyedropperPoint: Qt.point(0, 0)
                        property bool _canceled: false
                        property real _lastX: 0
                        property real _lastY: 0
                        property bool _haveLastItemPos: false
                        // Side-by-side comparison: the half of the press, kept for the whole
                        // input so a drag across the split does not jump.
                        property point _offset: Qt.point(0, 0)

                        function rememberItemPos(x, y) {
                            _lastX = x
                            _lastY = y
                            _haveLastItemPos = true
                        }

                        function finishX() {
                            if (_haveLastItemPos && Math.abs(point.position.x) < 1e-6
                                    && Math.abs(point.position.y) < 1e-6)
                                return _lastX
                            return point.position.x
                        }

                        function finishY() {
                            if (_haveLastItemPos && Math.abs(point.position.x) < 1e-6
                                    && Math.abs(point.position.y) < 1e-6)
                                return _lastY
                            return point.position.y
                        }

                        function beginMaskOrPan() {
                            _activeButton = (point.pressedButtons & Qt.MiddleButton)
                                    ? Qt.MiddleButton : Qt.LeftButton
                            rememberItemPos(point.position.x, point.position.y)
                            _offset = viewportSlot.interactionOffset(point.position.x,
                                                                     point.position.y)
                            _aiMaskStream = false
                            _eyedropperPress = false
                            if (_activeButton === Qt.LeftButton && root.eyedropperOwnsLeftButton) {
                                _eyedropperPress = true
                                _maskStream = false
                                _eyedropperPoint = Qt.point(point.position.x - _offset.x,
                                                            point.position.y - _offset.y)
                            } else if (_activeButton === Qt.LeftButton
                                    && root.aiMaskOwnsLeftButton
                                    && root.aiMaskTool.handlePress(
                                           point.position.x, point.position.y, _activeButton)) {
                                _aiMaskStream = true
                                _maskStream = false
                            } else if (_activeButton === Qt.LeftButton
                                    && root.maskOwnsLeftButton
                                    && root.maskCreation
                                    && root.maskCreation.handlePress(
                                           point.position.x, point.position.y, _activeButton)) {
                                _maskStream = true
                            } else {
                                _maskStream = false
                                editorInteraction.handlePress(
                                            point.position.x - _offset.x,
                                            point.position.y - _offset.y, _activeButton)
                            }
                        }

                        function finishMaskOrPan() {
                            var x = finishX()
                            var y = finishY()
                            if (_eyedropperPress) {
                                // A point outside the photograph requests nothing.
                                const p = _eyedropperPoint
                                if (!_canceled && root.eyedropper
                                        && editorInteraction.isItemPointInsideImage(p.x, p.y)) {
                                    const uv = editorInteraction.itemPointToImageUv(p.x, p.y)
                                    root.eyedropper.sampleAt(uv.x, uv.y)
                                }
                            } else if (_aiMaskStream && root.aiMaskTool) {
                                if (_canceled)
                                    root.aiMaskTool.cancelPointer()
                                else
                                    root.aiMaskTool.handleRelease(x, y, _activeButton)
                            } else if (_canceled && _maskStream && root.maskCreation
                                    && typeof root.maskCreation.cancelOpenPointerInput === "function") {
                                root.maskCreation.cancelOpenPointerInput()
                            } else if (_maskStream && root.maskCreation) {
                                root.maskCreation.handleRelease(x, y, _activeButton)
                            } else {
                                editorInteraction.handleRelease(x - _offset.x, y - _offset.y,
                                                                _activeButton)
                            }
                            _pressed = false
                            _maskStream = false
                            _aiMaskStream = false
                            _eyedropperPress = false
                            _canceled = false
                            _haveLastItemPos = false
                        }

                        onCanceled: {
                            _canceled = true
                        }
                        onActiveChanged: {
                            if (active) {
                                _pressed = true
                                _canceled = false
                                beginMaskOrPan()
                            } else if (_pressed) {
                                finishMaskOrPan()
                            }
                        }
                        onPointChanged: {
                            if (!active) {
                                return
                            }
                            // pointChanged can run before activeChanged; start the
                            // Mask stream here so the first move is not sent to pan.
                            if (!_pressed) {
                                _pressed = true
                                _canceled = false
                                beginMaskOrPan()
                            }
                            if (point.pressedButtons !== 0) {
                                rememberItemPos(point.position.x, point.position.y)
                            }
                            if (_eyedropperPress) {
                                // The tool owns the left button: a drag does not pan.
                                return
                            }
                            if (_aiMaskStream && root.aiMaskTool) {
                                root.aiMaskTool.handleMove(
                                            _haveLastItemPos ? _lastX : point.position.x,
                                            _haveLastItemPos ? _lastY : point.position.y,
                                            point.pressedButtons)
                            } else if (_maskStream && root.maskCreation) {
                                root.maskCreation.handleMove(
                                            _haveLastItemPos ? _lastX : point.position.x,
                                            _haveLastItemPos ? _lastY : point.position.y,
                                            point.pressedButtons)
                            } else {
                                editorInteraction.handleMove(
                                            point.position.x - _offset.x,
                                            point.position.y - _offset.y,
                                            point.pressedButtons)
                            }
                        }
                    }

                    // Phase 5D: a dedicated DragHandler is the reliable move
                    // source for pan (and crop-drag) while zoomed. The double-
                    // tap TapHandler below holds the left-button exclusive grab
                    // from press until release, which starves the PointHandler's
                    // passive grab of drag move events — so a left-button drag
                    // never pans (it falls through to the single-click zoom
                    // toggle on release). Middle button has no competing
                    // TapHandler so it already panned; the DragHandler is a
                    // harmless no-op there (handleMove is idempotent for a
                    // repeated position). The DragHandler takes the grab at the
                    // drag threshold and reports centroid moves to the same
                    // handleMove entry point; target:null so it never moves an
                    // item (the interaction controller owns the view transform).
                    // Enabled with an image in both crop-off (pan) and crop-on
                    // (crop-drag) modes: the controller's handleMove routes to
                    // crop first, so a crop-handle drag still moves the crop and
                    // a plain drag still pans.
                    DragHandler {
                        id: viewportPanDrag
                        enabled: root.viewportInputEnabled
                        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.TouchScreen | PointerDevice.Stylus
                        acceptedButtons: root.toolOwnsLeftButton
                                         ? Qt.MiddleButton
                                         : (Qt.LeftButton | Qt.MiddleButton)
                        target: null
                        property bool _forwardingDrag: false
                        property int _activeButton: Qt.LeftButton
                        // Side-by-side comparison: the half of the press.
                        property point _offset: Qt.point(0, 0)
                        onActiveChanged: {
                            if (active) {
                                _forwardingDrag = true
                                _activeButton = (centroid.pressedButtons & Qt.MiddleButton)
                                        ? Qt.MiddleButton : Qt.LeftButton
                                // DragHandler can take the exclusive grab before PointHandler
                                // forwards its press. Start a complete controller sequence from
                                // the original press position so pan never depends on handler
                                // activation order.
                                _offset = viewportSlot.interactionOffset(
                                            centroid.pressPosition.x,
                                            centroid.pressPosition.y)
                                editorInteraction.handlePress(
                                            centroid.pressPosition.x - _offset.x,
                                            centroid.pressPosition.y - _offset.y,
                                            _activeButton)
                                editorInteraction.handleMove(
                                            centroid.position.x - _offset.x,
                                            centroid.position.y - _offset.y,
                                            centroid.pressedButtons)
                            } else if (_forwardingDrag) {
                                editorInteraction.handleRelease(
                                            centroid.position.x - _offset.x,
                                            centroid.position.y - _offset.y,
                                            _activeButton)
                                _forwardingDrag = false
                            }
                        }
                        onTranslationChanged: {
                            if (active) {
                                editorInteraction.handleMove(
                                            centroid.position.x - _offset.x,
                                            centroid.position.y - _offset.y,
                                            centroid.pressedButtons)
                            }
                        }
                    }

                    WheelHandler {
                        id: viewportWheel
                        enabled: root.viewportInputEnabled
                        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                        onActiveChanged: {
                            if (active) {
                                editorInteraction.beginViewInputSequence()
                            } else {
                                editorInteraction.finishViewInputSequence()
                            }
                        }
                        onWheel: function (event) {
                            var synthesized = event.pixelDelta.x !== 0 || event.pixelDelta.y !== 0
                            var wheelOffset = viewportSlot.interactionOffset(event.x, event.y)
                            editorInteraction.handleWheel(
                                        event.x - wheelOffset.x, event.y - wheelOffset.y,
                                        event.angleDelta.y,
                                        event.pixelDelta.x, event.pixelDelta.y,
                                        event.modifiers,
                                        synthesized)
                            event.accepted = true
                        }
                    }

                    PinchHandler {
                        id: viewportPinch
                        enabled: root.viewportInputEnabled
                        target: null
                        // Absolute mapping from pinch start. PinchHandler.scale is
                        // cumulative for the active pinch and resets to 1.0 when a
                        // new pinch begins. Incremental lastScale ratios mis-handle
                        // that reset (scale→1 with lastScale still at the previous
                        // prior pinch's end value) and apply a large negative step that
                        // snaps zoom to FIT. Cmd+scroll does not use this path.
                        property real _baseZoom: 1.0
                        property real _baseScale: 1.0
                        property bool _pinchLive: false
                        onActiveChanged: {
                            if (active) {
                                editorInteraction.beginViewInputSequence()
                                _baseZoom = editorInteraction.zoom
                                // Sync to whatever scale is now (usually 1.0 at start;
                                // never assume without reading the property).
                                _baseScale = Math.max(scale, 1e-6)
                                _pinchLive = true
                            } else {
                                _pinchLive = false
                                editorInteraction.finishViewInputSequence()
                            }
                        }
                        onScaleChanged: {
                            if (!active || !_pinchLive) {
                                return
                            }
                            var safeBase = Math.max(_baseScale, 1e-6)
                            var factor = scale / safeBase
                            // Scale re-baselined during the pinch (Qt reset to ~1.0 while we
                            // still held a larger base): re-anchor instead of applying
                            // a catastrophic zoom-out (factor ≈ 1/previousEndScale).
                            if (factor < 0.55 && Math.abs(scale - 1.0) < 0.08 && safeBase > 1.05) {
                                _baseZoom = editorInteraction.zoom
                                _baseScale = Math.max(scale, 1e-6)
                                return
                            }
                            var targetZoom = _baseZoom * factor
                            var pinchOffset = viewportSlot.interactionOffset(
                                        centroid.position.x, centroid.position.y)
                            editorInteraction.handlePinchTo(
                                        centroid.position.x - pinchOffset.x,
                                        centroid.position.y - pinchOffset.y, targetZoom)
                        }
                    }

                    // The tap handler uses a drag threshold so a left-button drag
                    // (now owned by viewportPanDrag above) cancels the tap instead
                    // of being held as a would-be double-tap. A clean double-click
                    // (two clicks without a drag) still fires onDoubleTapped and
                    // toggles the zoom; only drags are excluded, which is what
                    // separates pan from double-click-zoom. Mask left-button
                    // drawing disables this handler so it cannot take the grab
                    // on the first press of a stroke.
                    TapHandler {
                        id: viewportDoubleTap
                        objectName: "editorViewportDoubleTap"
                        enabled: root.viewportInputEnabled && !root.toolOwnsLeftButton
                        acceptedButtons: Qt.LeftButton
                        gesturePolicy: TapHandler.DragThreshold
                        onPressedChanged: {
                            if (pressed && editorInteraction.cropToolEnabled)
                                viewportInteractionLayer.forceActiveFocus(Qt.MouseFocusReason)
                        }
                        onDoubleTapped: function (eventPoint) {
                            const tapOffset = viewportSlot.interactionOffset(
                                        eventPoint.position.x, eventPoint.position.y)
                            editorInteraction.handleDoubleTap(
                                        eventPoint.position.x - tapOffset.x,
                                        eventPoint.position.y - tapOffset.y)
                        }
                    }

                    // Viewport action row: opens unadjusted vs. current. Hidden while comparing; the
                    // Compare panel then owns the comparison controls.
                    Item {
                        id: viewportCompareAction
                        objectName: "editorViewportCompareAction"
                        anchors.left: parent.left
                        anchors.top: parent.top
                        anchors.margins: appTheme.spaceSm
                        width: viewportCompareButton.implicitWidth
                        height: viewportCompareButton.implicitHeight
                        visible: root.hasImage && !root.comparisonActive
                        z: 6

                        DialogActionButton {
                            id: viewportCompareButton
                            objectName: "editorViewportCompareButton"
                            anchors.fill: parent
                            buttonHeight: appTheme.iconButtonHitSizeCompact
                            buttonWidth: contentItem.implicitWidth + 2 * appTheme.spaceMd
                            font.pixelSize: appTheme.fontSizeBody
                            text: qsTr("Compare")
                            enabled: !!(root.comparison && root.comparison.canOpen)
                            Accessible.name: qsTr("Compare before and after")
                            Accessible.description: compareReason.reason
                            onClicked: root.comparison.openBeforeAfter()
                        }

                        // A disabled button gets no hover; the wrapper shows why entry is off.
                        HoverHandler {
                            id: compareReason
                            readonly property string reason: root.comparison
                                                             ? String(root.comparison.openUnavailableReason || "")
                                                             : ""
                        }
                        ToolTip.visible: compareReason.hovered && !viewportCompareButton.enabled
                                         && compareReason.reason.length > 0
                        ToolTip.text: compareReason.reason
                    }

                    // Comparison captions and divider over the photo slots of the viewport, with
                    // the size and scale of the viewport item. Until the pair is presented it
                    // covers the viewport with the status text.
                    EditorComparisonView {
                        id: comparisonView
                        objectName: "editorComparisonOverlay"
                        anchors.centerIn: parent
                        width: viewportSlot.stageWidth
                        height: viewportSlot.stageHeight
                        scale: viewportSlot.stageScale
                        visible: root.comparisonActive
                        z: 20
                        status: root.comparison ? root.comparison.status : "idle"
                        errorText: root.comparison ? root.comparison.errorText : ""
                        displayMode: root.comparison ? root.comparison.displayMode : "divider"
                        orientation: root.comparison ? root.comparison.orientation : "horizontal"
                        dividerPosition: root.comparison ? root.comparison.dividerPosition : 0.5
                        swapped: root.comparison ? root.comparison.swapped : false
                        aLabel: root.comparison ? root.comparison.aLabel : ""
                        bLabel: root.comparison ? root.comparison.bLabel : ""
                        onDividerPositionRequested: position => root.comparison.setDividerPosition(position)
                    }

                    // Invisible focus/input owner for keyboard shortcuts (Phase 6G).
                    Item {
                        id: viewportInteractionLayer
                        objectName: "editorViewportInteractionLayer"
                        anchors.fill: parent
                        visible: root.hasImage
                        focus: root.hasImage
                        activeFocusOnTab: true
                        z: 5

                        Keys.onPressed: function (event) {
                            if (!root.viewportInputEnabled) {
                                return
                            }
                            // The bare digits rate the open photo (editor.rate1 and the others
                            // in Main), so the zoom keys are Home and Ctrl+1.
                            if (event.key === Qt.Key_Home) {
                                editorInteraction.resetView()
                                event.accepted = true
                            } else if (event.key === Qt.Key_1
                                       && (event.modifiers & Qt.ControlModifier)) {
                                // 1:1 (actual pixels).
                                editorInteraction.zoomToActualPixels()
                                event.accepted = true
                            } else if (root.cropEditShortcutScope.length > 0
                                       && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
                                // Geometry: Enter leaves the panel for Tone.
                                if (typeof adjustmentStack.returnFromGeometryToTone === "function"
                                        && adjustmentStack.returnFromGeometryToTone()) {
                                    event.accepted = true
                                }
                            }
                        }

                        onVisibleChanged: {
                            if (!visible) {
                                editorInteraction.handleLeave()
                            }
                        }
                    }

                    // The color probe (#1388): the last pointer position over the viewport, in the
                    // interaction space. The live sample pauses while the probe is off (#1404),
                    // while a tool takes the pointer
                    // (crop, Mask, AI Mask) and while a press or a pan drag is in progress.
                    property point colorProbeHoverPoint: Qt.point(-1, -1)
                    readonly property bool colorProbePaused: !root.colorProbeShown
                                                             || !root.colorProbe.enabled
                                                             || editorInteraction.cropToolEnabled
                                                             || root.maskOwnsLeftButton
                                                             || root.aiMaskToolActive
                                                             || viewportPanDrag.active
                                                             || viewportPointer.active
                    onColorProbePausedChanged: updateLiveColorSample()

                    function updateLiveColorSample() {
                        const probe = root.colorProbe
                        if (!probe)
                            return
                        const x = colorProbeHoverPoint.x
                        const y = colorProbeHoverPoint.y
                        if (colorProbePaused || !viewportHover.hovered || x < 0 || y < 0
                                || !editorInteraction.isItemPointInsideImage(x, y)) {
                            probe.clearLivePoint()
                            return
                        }
                        const uv = editorInteraction.itemPointToImageUv(x, y)
                        probe.setLivePoint(uv.x, uv.y)
                    }

                    function currentDevicePixelRatio() {
                        var win = viewportSlot.Window.window
                        if (!win) {
                            return 1.0
                        }
                        // QWindow has no devicePixelRatioChanged in Qt 6.9.3.
                        // Prefer the window's current screen; fall back to the property.
                        if (win.screen) {
                            return win.screen.devicePixelRatio
                        }
                        return win.devicePixelRatio
                    }

                    function ensurePresentationBinding() {
                        // Rebind on every open while the same viewport lives so
                        // Finalize→Open image switches keep presentationViewportBound.
                        if (root.editorSession && editorViewportItem) {
                            root.editorSession.bindPresentationViewport(editorViewportItem)
                        }
                    }

                    // The size of the viewport, its overlays, and the interaction metrics. While
                    // the collections sidebar folds, it keeps the size from the start of the fold
                    // (issue 751): the viewport keeps its presented frame and render size, and
                    // nothing re-samples or renders on each frame. stageScale fits the presented
                    // photo to the moving slot. When the fold ends, the stage takes the slot size
                    // once, and the viewport renders once at that size.
                    property size heldStageSize: Qt.size(0, 0)
                    readonly property bool stageHeld: root.geometryAnimating
                                                      && heldStageSize.width > 0
                    readonly property real stageWidth: stageHeld ? heldStageSize.width : width
                    readonly property real stageHeight: stageHeld ? heldStageSize.height : height
                    readonly property real stageScale: stageHeld
                                                       ? fittedPhotoWidth(width, height)
                                                         / fittedPhotoWidth(stageWidth, stageHeight)
                                                       : 1

                    // Width of the photo fitted in a box of @p boxWidth x @p boxHeight.
                    function fittedPhotoWidth(boxWidth, boxHeight) {
                        const referenceWidth = editorInteraction.renderReferenceWidth
                        const referenceHeight = editorInteraction.renderReferenceHeight
                        const aspect = referenceWidth > 0 && referenceHeight > 0
                                ? referenceWidth / referenceHeight
                                : boxWidth / Math.max(1, boxHeight)
                        return Math.max(1, Math.min(boxWidth, boxHeight * aspect))
                    }

                    Connections {
                        target: root
                        function onGeometryAnimatingChanged() {
                            viewportSlot.heldStageSize = root.geometryAnimating
                                    ? Qt.size(viewportSlot.width, viewportSlot.height)
                                    : Qt.size(0, 0)
                        }
                    }

                    // Calls of EditorSessionController::updatePresentationTargetSize; read by
                    // tests.
                    property int presentationSizeUpdateCount: 0
                    // The stage size and pixel ratio of the last sync. A hold that starts or ends
                    // notifies the stage size without a new value.
                    property var syncedMetrics: null

                    // The interaction metrics: the whole stage, or one half of it while a
                    // comparison shows its sides side by side (#1326 step 3). Both halves show
                    // the same view, so the interaction controller works on one half. The first
                    // half has floor(extent / 2) pixels, as in the viewport composite.
                    function interactionHalf(extent) {
                        const dpr = currentDevicePixelRatio()
                        return Math.floor(Math.round(extent * dpr) / 2) / dpr
                    }
                    readonly property real interactionWidth: root.comparisonSideBySide
                                                             && !root.comparisonTopBottom
                                                             ? interactionHalf(stageWidth)
                                                             : stageWidth
                    readonly property real interactionHeight: root.comparisonSideBySide
                                                              && root.comparisonTopBottom
                                                              ? interactionHalf(stageHeight)
                                                              : stageHeight
                    onInteractionWidthChanged: syncViewportMetrics()
                    onInteractionHeightChanged: syncViewportMetrics()

                    // The offset of the half that contains the item point (x, y): subtracted from
                    // a pointer position before it reaches the interaction controller, so a
                    // pointer in the second half acts at the same point of the view.
                    function interactionOffset(x, y) {
                        if (!root.comparisonSideBySide)
                            return Qt.point(0, 0)
                        if (!root.comparisonTopBottom)
                            return Qt.point(x >= interactionWidth ? interactionWidth : 0, 0)
                        return Qt.point(0, y >= interactionHeight ? interactionHeight : 0)
                    }

                    function syncViewportMetrics() {
                        const dpr = currentDevicePixelRatio()
                        if (syncedMetrics && syncedMetrics.width === stageWidth
                                && syncedMetrics.height === stageHeight
                                && syncedMetrics.interactionWidth === interactionWidth
                                && syncedMetrics.interactionHeight === interactionHeight
                                && syncedMetrics.dpr === dpr) {
                            return
                        }
                        syncedMetrics = { width: stageWidth, height: stageHeight,
                                          interactionWidth: interactionWidth,
                                          interactionHeight: interactionHeight, dpr: dpr }
                        // The render size first: setViewportMetrics reports a Resize that
                        // starts a render, and that render reads the render size.
                        if (root.editorSession) {
                            presentationSizeUpdateCount += 1
                            root.editorSession.updatePresentationTargetSize(
                                        Math.max(1, Math.round(stageWidth * dpr)),
                                        Math.max(1, Math.round(stageHeight * dpr)))
                        }
                        // setViewportMetrics emits viewStateChanged → single push.
                        editorInteraction.setViewportMetrics(interactionWidth, interactionHeight, dpr)
                    }

                    function resetAndSyncForImageSession() {
                        ensurePresentationBinding()
                        if (!root.hasImage) {
                            editorInteraction.resetPresentationStateForNewImage()
                            editorInteraction.setRenderReferenceSize(0, 0)
                            return
                        }
                        // Drop previous image crop/ROI/mode before applying new geometry.
                        editorInteraction.resetPresentationStateForNewImage()
                    }

                    function pushViewToViewport() {
                        // Full ViewerViewState (zoom/pan, region cache, interactive /
                        // detail flags) — not just three floats — so DirectFrameSink
                        // ROI requests track the controller after zoom and pan.
                        editorInteraction.applyViewStateToViewport(editorViewportItem)
                    }

                    Connections {
                        target: editorInteraction
                        // Single full-state notification; do not also listen to
                        // viewChanged (emitViewAndOverlay fires both).
                        function onViewStateChanged() {
                            viewportSlot.pushViewToViewport()
                            // Zoom and pan move the photograph under a still pointer.
                            viewportSlot.updateLiveColorSample()
                        }
                    }

                    // EditorSessionController signals are PascalCase (StateChanged).
                    // Connections function handlers only match camelCase signal names, so
                    // watch NOTIFY-backed properties instead of onStateChanged handlers.
                    property string sessionIdentityKey: {
                        if (!root.editorSession) {
                            return ""
                        }
                        return root.editorSession.viewportIdentityKey
                    }

                    // Binding the viewport can notify the session immediately;
                    // defer the reset until the current property evaluation ends.
                    Timer {
                        id: sessionResetTimer
                        interval: 0
                        repeat: false
                        onTriggered: {
                            if (viewportSlot.sessionIdentityKey.length > 0) {
                                viewportSlot.resetAndSyncForImageSession()
                            }
                        }
                    }

                    onSessionIdentityKeyChanged: {
                        if (sessionIdentityKey.length > 0) {
                            sessionResetTimer.restart()
                        }
                    }

                    property bool presentationBound: root.editorSession
                                                    ? root.editorSession.presentationViewportBound
                                                    : false
                    onPresentationBoundChanged: {
                        if (presentationBound) {
                            pushViewToViewport()
                        }
                    }

                    // Qt 6.9.3: QQuickWindow has no devicePixelRatioChanged.
                    // QScreen.devicePixelRatio uses physicalDotsPerInchChanged as NOTIFY.
                    property var trackedScreen: null
                    property real trackedScreenDpr: trackedScreen ? trackedScreen.devicePixelRatio : 1.0
                    onTrackedScreenDprChanged: syncViewportMetrics()

                    function refreshTrackedScreen() {
                        var win = viewportSlot.Window.window
                        trackedScreen = (win && win.screen) ? win.screen : null
                    }

                    Connections {
                        target: viewportSlot.Window.window
                        ignoreUnknownSignals: true
                        function onScreenChanged() {
                            viewportSlot.refreshTrackedScreen()
                            viewportSlot.syncViewportMetrics()
                        }
                    }

                    Component.onCompleted: {
                        refreshTrackedScreen()
                        syncViewportMetrics()
                        ensurePresentationBinding()
                    }
                    onStageWidthChanged: syncViewportMetrics()
                    onStageHeightChanged: syncViewportMetrics()
                }

                // The color probe readout row (#1388), at the top of the filmstrip dock. Its
                // height does not change with the samples, so the viewport keeps its size.
                EditorColorProbeReadout {
                    id: colorProbeReadout
                    Layout.fillWidth: true
                    Layout.preferredHeight: implicitHeight
                    visible: root.colorProbeShown
                    probe: root.colorProbe
                }

                EditorFilmstrip {
                    id: editorFilmstrip
                    Layout.fillWidth: true
                    Layout.preferredHeight: editorFilmstrip.dockHeight
                    theme: root.theme
                    host: root.host
                    editorSession: root.editorSession
                    interactionPolicy: root.interactionPolicy
                    onImageSelectionChanged: function(elementId, imageId, fileName, isHdr, selected) {
                        if (root.host && root.host.selectionState) {
                            root.host.selectionState.setImageSelected(
                                elementId, imageId, fileName, isHdr, selected)
                        }
                    }
                    onReplaceSelection: function(items) {
                        if (root.host && root.host.selectionState) {
                            root.host.selectionState.replaceSelectedImages(items)
                        }
                    }
                    onContextMenuRequested: function(item, sceneX, sceneY) {
                        if (root.host && root.host.openEditorFilmstripContextMenu) {
                            root.host.openEditorFilmstripContextMenu(item, sceneX, sceneY)
                        }
                    }
                }
            }

            // Right: histogram/waveform + adjustment navbar + panel stack.
            EditorAdjustmentStack {
                id: adjustmentStack
                Layout.fillHeight: true
                theme: root.theme
                editorSession: root.editorSession
                editorBehavior: root.editorBehavior
                interaction: editorInteraction
                nodeController: historyVersionsRail.nodeController
                comparison: root.comparison
                host: root.host
                aiDenoise: root.aiDenoise
                controlsEnabled: root.editorEditControlsEnabled
                expanded: !root.host || root.host.editorAdjustmentStackExpanded !== false
                // Mirror of the rail's cap, with the rail's requested width (#1401).
                maximumPanelWidth: editorDesktopRow.width - historyVersionsRail.railWidth
                                   - historyVersionsRail.requestedRevealWidth
                                   - root.minimumViewportWidth - editorDesktopRow.spacing * 2
            }
        }

        EditorSaveRecoveryBar {
            id: editorSaveRecoveryBar
            objectName: "editorSaveRecoveryBar"
            editorSession: root.editorSession
        }
    }

    // Width edge of the adjustment stack, in the gap before it (#1401). It lies outside
    // the stack, which is disabled while folded, so a fold does not end the drag. A drag
    // past the minimum folds the stack as the title-bar button does.
    EditorPanelResizeHandle {
        id: adjustmentStackResizeHandle
        objectName: "editorAdjustmentStackResizeHandle"
        shown: adjustmentStack.foldAtRestExpanded
        x: editorDesktopRow.x + adjustmentStack.x - editorDesktopRow.spacing / 2 - width / 2
        y: editorDesktopRow.y
        height: editorDesktopRow.height
        growDirection: -1
        panelWidth: adjustmentStack.preferredPanelWidth
        minimumWidth: adjustmentStack.minimumPanelWidth
        maximumWidth: adjustmentStack.maximumPanelWidth
        defaultWidth: appTheme.editorSidePanelWidth
        foldEnabled: !!root.host && root.host.editorAdjustmentStackExpanded !== undefined
        lineColor: root.theme ? root.theme.colTextMuted : appTheme.textMutedColor
        lineInset: root.panelRadius
        onWidthRequested: function(width) { adjustmentStack.setPanelWidth(width) }
        onFoldRequested: root.host.editorAdjustmentStackExpanded = false
        onOpenRequested: root.host.editorAdjustmentStackExpanded = true
    }

    // Mask editing commands live at workspace scope so the viewport, Nodes
    // graph, and right-side controls all produce the same outcome. The
    // editor.maskEdit scope is active only while maskControlsActive holds, so
    // these stay inert (and never shadow Nodes/editor-local keys) once the
    // transient Mask mode finishes.
    readonly property bool maskEditScopeActive: !!(root.maskCreation
                                                 && root.maskCreation.maskControlsActive)
    readonly property string cropEditShortcutScope: ShortcutRegistry.activeCropEditScope(
        root.visible && root.enabled && root.editorEditControlsEnabled
        && editorInteraction.cropToolEnabled,
        root.maskEditScopeActive || root.aiMaskToolActive || root.comparisonActive,
        root, root.Window.activeFocusItem)

    RegisteredShortcut {
        commandId: "crop.cycleGuide"
        activeScope: root.cropEditShortcutScope
        commandEnabled: !!root.editorBehavior && root.editorBehavior.cropGuideIndex >= 0
        onActivated: root.editorBehavior.cycleCropGuide()
    }

    RegisteredShortcut {
        commandId: "crop.rotateGuide"
        activeScope: root.cropEditShortcutScope
        commandEnabled: !!root.editorBehavior && root.editorBehavior.cropGuideOrientation >= 0
        onActivated: root.editorBehavior.rotateCropGuide()
    }

    RegisteredShortcut {
        objectName: "maskFinishEditShortcut"
        commandId: "mask.finishEdit"
        activeScope: root.maskEditScopeActive ? "editor.maskEdit" : ""
        commandEnabled: root.editorEditControlsEnabled
        onActivated: root.maskCreation.finishBody()
    }

    RegisteredShortcut {
        objectName: "maskDeleteSelectionShortcut"
        commandId: "mask.deleteSelection"
        activeScope: root.maskEditScopeActive ? "editor.maskEdit" : ""
        commandEnabled: root.editorEditControlsEnabled
        onActivated: root.maskCreation.deleteActiveMask()
    }

    RegisteredShortcut {
        objectName: "maskConfirmEditShortcut"
        commandId: "mask.confirmEdit"
        activeScope: root.maskEditScopeActive ? "editor.maskEdit" : ""
        commandEnabled: root.editorEditControlsEnabled
        onActivated: {
            if (typeof adjustmentStack.confirmMaskEditAndReturn === "function")
                adjustmentStack.confirmMaskEditAndReturn()
        }
    }

    // Escape closes the comparison from anywhere in the editor. A focused text field keeps its
    // own Escape (RegisteredShortcut.suppressWhileEditing).
    RegisteredShortcut {
        objectName: "comparisonCloseShortcut"
        commandId: "comparison.close"
        activeScope: root.comparisonActive ? "editor.comparison" : ""
        onActivated: root.comparison.close()
    }

    // The eyedropper (#1458): Escape disarms it from anywhere in the editor, and the crop tool
    // takes the left button from it. A comparison and a mask edit have their own Escape; the
    // tool is never armed with them.
    Shortcut {
        objectName: "eyedropperDisarmShortcut"
        sequence: "Escape"
        enabled: root.eyedropperOwnsLeftButton && !root.comparisonActive
                 && !root.maskEditScopeActive
        onActivated: root.eyedropper.disarm()
    }

    Connections {
        target: editorInteraction
        function onCropToolChanged() {
            if (editorInteraction.cropToolEnabled && root.eyedropper)
                root.eyedropper.disarm()
        }
    }

    RegisteredShortcut {
        objectName: "geometrySwapAspectShortcut"
        commandId: "geometry.swap_aspect"
        activeScope: root.cropEditShortcutScope
        commandEnabled: adjustmentStack.canSwapCropAspect
        onActivated: adjustmentStack.swapCropAspect()
    }

    // Geometry: Enter / numpad Enter leaves the panel for Tone. Lives on the
    // workspace so it still works when focus is on the right panel.
    Shortcut {
        sequences: [ "Return", "Enter" ]
        enabled: root.cropEditShortcutScope.length > 0
        onActivated: {
            if (typeof adjustmentStack.returnFromGeometryToTone === "function")
                adjustmentStack.returnFromGeometryToTone()
        }
    }
}
