import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Alcedo.Main 1.0

// Clarity and Sharpen of one owner (#1495; node_detail_and_inspection_plan.md, section 5): the
// DRT/Post finish of the document on the Post Processing page, the selected Color Grade on the
// Detail page. Each slider is the scalar field of one value (app/editor_detail_fields.hpp), for
// example `sharpen_radius` of the finish or `grade_sharpen_radius` of the grade; the catalog gives
// its range, default, and step. The header of each section names the owner that the sliders change.
//
// Loading never submits: loadFromSnapshot and showDefaults set the values through the plain
// property setters of the models. A drag is one settled write (AdjustmentSlider).
ColumnLayout {
    id: detailControls

    // "post": the DRT/Post finish. "grade": the selected Color Grade.
    property string scope: "post"
    property var editorSession: null
    property bool controlsEnabled: true
    // Owner of the values, shown at the right of each section header.
    property string targetName: ""
    // Scroll area of the page; a drag on a slider locks it.
    property var flickable: null

    property color textColor: appTheme.textColor
    property color mutedColor: appTheme.textMutedColor
    property color surfaceColor: appTheme.cardSurfaceColor
    property color borderColor: appTheme.cardBorderColor
    property color hoverColor: appTheme.hoverColor
    property color accentColor: appTheme.accentColor

    readonly property string keyPrefix: detailControls.scope === "grade" ? "grade_" : ""
    readonly property var valueModels: [
        clarityAmountModel, clarityScaleModel, clarityMidtoneModel, clarityEdgeProtectionModel,
        sharpenAmountModel, sharpenRadiusModel, sharpenThresholdModel, sharpenDetailModel,
        sharpenEdgeMaskingModel
    ]

    spacing: appTheme.spaceSm
    Layout.fillWidth: true

    /// Load the values of this owner from the panel snapshot; a value that the snapshot lacks shows
    /// its default. Loading never submits.
    function loadFromSnapshot(snapshot) {
        if (snapshot === undefined || snapshot === null)
            return
        for (let i = 0; i < detailControls.valueModels.length; ++i) {
            const model = detailControls.valueModels[i]
            if (snapshot[model.fieldKey] !== undefined)
                model.loadFromSnapshot(snapshot)
            else if (!model.dragActive)
                model.value = model.defaultValue
        }
    }

    /// Show the default of every value, without a submit (no owner to read from).
    function showDefaults() {
        for (let i = 0; i < detailControls.valueModels.length; ++i) {
            const model = detailControls.valueModels[i]
            if (!model.dragActive)
                model.value = model.defaultValue
        }
    }

    // Before the first snapshot, the sliders show the defaults of the catalog.
    Component.onCompleted: detailControls.showDefaults()

    EditorAdjustmentValueModel {
        id: clarityAmountModel
        objectName: detailControls.scope + "ClarityAmountModel"
        fieldKey: detailControls.keyPrefix + "clarity"
        label: qsTr("Amount")
        enabled: detailControls.controlsEnabled
        submitter: detailControls.editorSession
    }
    EditorAdjustmentValueModel {
        id: clarityScaleModel
        objectName: detailControls.scope + "ClarityScaleModel"
        fieldKey: detailControls.keyPrefix + "clarity_scale"
        label: qsTr("Scale")
        suffix: " px"
        enabled: detailControls.controlsEnabled
        submitter: detailControls.editorSession
    }
    EditorAdjustmentValueModel {
        id: clarityMidtoneModel
        objectName: detailControls.scope + "ClarityMidtoneEmphasisModel"
        fieldKey: detailControls.keyPrefix + "clarity_midtone_emphasis"
        label: qsTr("Midtone Emphasis")
        enabled: detailControls.controlsEnabled
        submitter: detailControls.editorSession
    }
    EditorAdjustmentValueModel {
        id: clarityEdgeProtectionModel
        objectName: detailControls.scope + "ClarityEdgeProtectionModel"
        fieldKey: detailControls.keyPrefix + "clarity_edge_protection"
        label: qsTr("Edge Protection")
        enabled: detailControls.controlsEnabled
        submitter: detailControls.editorSession
    }
    EditorAdjustmentValueModel {
        id: sharpenAmountModel
        objectName: detailControls.scope + "SharpenAmountModel"
        fieldKey: detailControls.keyPrefix + "sharpen"
        label: qsTr("Amount")
        enabled: detailControls.controlsEnabled
        submitter: detailControls.editorSession
    }
    EditorAdjustmentValueModel {
        id: sharpenRadiusModel
        objectName: detailControls.scope + "SharpenRadiusModel"
        fieldKey: detailControls.keyPrefix + "sharpen_radius"
        label: qsTr("Radius")
        suffix: " px"
        enabled: detailControls.controlsEnabled
        submitter: detailControls.editorSession
    }
    EditorAdjustmentValueModel {
        id: sharpenThresholdModel
        objectName: detailControls.scope + "SharpenThresholdModel"
        fieldKey: detailControls.keyPrefix + "sharpen_threshold"
        label: qsTr("Threshold")
        enabled: detailControls.controlsEnabled
        submitter: detailControls.editorSession
    }
    EditorAdjustmentValueModel {
        id: sharpenDetailModel
        objectName: detailControls.scope + "SharpenDetailModel"
        fieldKey: detailControls.keyPrefix + "sharpen_detail"
        label: qsTr("Detail")
        enabled: detailControls.controlsEnabled
        submitter: detailControls.editorSession
    }
    EditorAdjustmentValueModel {
        id: sharpenEdgeMaskingModel
        objectName: detailControls.scope + "SharpenEdgeMaskingModel"
        fieldKey: detailControls.keyPrefix + "sharpen_edge_masking"
        label: qsTr("Edge Masking")
        enabled: detailControls.controlsEnabled
        submitter: detailControls.editorSession
    }

    // The owner at the right end of a section header.
    Component {
        id: targetLabelComponent
        Label {
            objectName: detailControls.scope + "DetailTargetLabel"
            // At most half the header, so the section title keeps its room.
            width: Math.min(implicitWidth, detailControls.width / 2)
            height: appTheme.iconButtonHitSizeCompact
            verticalAlignment: Text.AlignVCenter
            horizontalAlignment: Text.AlignRight
            text: detailControls.targetName
            color: detailControls.mutedColor
            font.pixelSize: appTheme.fontSizeCaption
            elide: Text.ElideRight
        }
    }

    CollapsibleSection {
        objectName: "editorAdjustmentGroupShell_" + detailControls.scope + "_clarity"
        Layout.fillWidth: true
        title: qsTr("Clarity")
        expanded: true
        controlsEnabled: detailControls.controlsEnabled
        surfaceColor: detailControls.surfaceColor
        disabledSurfaceColor: detailControls.surfaceColor
        borderColor: detailControls.borderColor
        textColor: detailControls.textColor
        mutedColor: detailControls.mutedColor
        hoverColor: detailControls.hoverColor
        accentColor: detailControls.accentColor
        headerActions: targetLabelComponent
        bodyContentHeight: clarityBody.implicitHeight + appTheme.spaceSm

        ColumnLayout {
            id: clarityBody
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: appTheme.spaceXs
            spacing: appTheme.spaceSm
            AdjustmentSlider {
                objectName: detailControls.scope + "ClarityAmountSlider"
                model: clarityAmountModel
                flickable: detailControls.flickable
            }
            AdjustmentSlider {
                objectName: detailControls.scope + "ClarityScaleSlider"
                model: clarityScaleModel
                flickable: detailControls.flickable
            }
            AdjustmentSlider {
                objectName: detailControls.scope + "ClarityMidtoneEmphasisSlider"
                model: clarityMidtoneModel
                flickable: detailControls.flickable
            }
            AdjustmentSlider {
                objectName: detailControls.scope + "ClarityEdgeProtectionSlider"
                model: clarityEdgeProtectionModel
                flickable: detailControls.flickable
            }
        }
    }

    CollapsibleSection {
        objectName: "editorAdjustmentGroupShell_" + detailControls.scope + "_sharpen"
        Layout.fillWidth: true
        title: qsTr("Sharpen")
        expanded: true
        controlsEnabled: detailControls.controlsEnabled
        surfaceColor: detailControls.surfaceColor
        disabledSurfaceColor: detailControls.surfaceColor
        borderColor: detailControls.borderColor
        textColor: detailControls.textColor
        mutedColor: detailControls.mutedColor
        hoverColor: detailControls.hoverColor
        accentColor: detailControls.accentColor
        headerActions: targetLabelComponent
        bodyContentHeight: sharpenBody.implicitHeight + appTheme.spaceSm

        ColumnLayout {
            id: sharpenBody
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: appTheme.spaceXs
            spacing: appTheme.spaceSm
            AdjustmentSlider {
                objectName: detailControls.scope + "SharpenAmountSlider"
                model: sharpenAmountModel
                flickable: detailControls.flickable
            }
            AdjustmentSlider {
                objectName: detailControls.scope + "SharpenRadiusSlider"
                model: sharpenRadiusModel
                flickable: detailControls.flickable
            }
            AdjustmentSlider {
                objectName: detailControls.scope + "SharpenThresholdSlider"
                model: sharpenThresholdModel
                flickable: detailControls.flickable
            }
            AdjustmentSlider {
                objectName: detailControls.scope + "SharpenDetailSlider"
                model: sharpenDetailModel
                flickable: detailControls.flickable
            }
            AdjustmentSlider {
                objectName: detailControls.scope + "SharpenEdgeMaskingSlider"
                model: sharpenEdgeMaskingModel
                flickable: detailControls.flickable
            }
        }
    }
}
