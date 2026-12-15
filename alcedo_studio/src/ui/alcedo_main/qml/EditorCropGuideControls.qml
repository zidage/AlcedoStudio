import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: root

    property var preferences: null
    readonly property bool valid: !!root.preferences && root.preferences.cropGuideIndex >= 0
    visible: !!root.preferences
    spacing: appTheme.spaceSm

    AdjustmentCombo {
        controlObjectName: "cropGuideSelector"
        visible: root.valid
        showResetButton: false
        model: QtObject {
            readonly property string label: qsTr("Guide")
            readonly property var entries: root.preferences
                ? root.preferences.cropGuideOptions.map(option => ({
                    value: option.value,
                    label: qsTranslate("EditorCropGuideControls", option.label)
                })) : []
            readonly property bool enabled: root.valid
            readonly property int currentIndex: root.valid
                ? entries.findIndex(option => option.value === root.preferences.cropGuideIndex)
                : -1
            function selectIndex(index) {
                root.preferences.selectCropGuide(entries[index].value)
            }
        }
    }

    AdjustmentCombo {
        controlObjectName: "cropGuideVisibilitySelector"
        visible: root.valid
        showResetButton: false
        model: QtObject {
            readonly property string label: qsTr("Show guide")
            // The indices follow CropGuideVisibility in crop_guide_paths.hpp.
            readonly property var entries: [
                { label: qsTr("Always") },
                { label: qsTr("During input") },
                { label: qsTr("Never") }
            ]
            readonly property bool enabled: root.valid
            readonly property int currentIndex: root.valid ? root.preferences.cropGuideVisibility : -1
            function selectIndex(index) {
                root.preferences.selectCropGuideVisibility(index)
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: appTheme.spaceXs
        visible: !!root.preferences && !root.valid

        Label {
            objectName: "cropGuidePreferenceError"
            Layout.fillWidth: true
            text: qsTr("Saved crop guide preferences are invalid.")
            wrapMode: Text.WordWrap
            color: appTheme.dangerColor
            font.pixelSize: appTheme.fontSizeBody
        }

        IconActionButton {
            objectName: "cropGuideResetButton"
            compact: true
            iconSrc: "qrc:/panel_icons/reset.svg"
            actionName: qsTr("Reset Guide")
            onClicked: root.preferences.resetCropGuide()
        }
    }
}
