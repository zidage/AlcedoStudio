import QtQuick

// The AI Denoise error of the open photo over the viewport (AI Denoise plan, DN7, section 2.4;
// #1056). `record` is EditorSessionController.renderError (ErrorRecordVariant, #1304); the card
// shows the ai_denoise_* records with their title, the message of the category, and the raw text
// as the detail. Each category has Turn Off AI Denoise; a missing model also has Manage (AI
// Models page) as the main action.
ViewportRenderAlert {
    id: root
    objectName: "editorAiDenoiseErrorCard"

    property var record: ({})
    property bool controlsEnabled: true

    signal manageRequested()
    signal turnOffRequested()

    readonly property string category: record && record.category !== undefined
                                       ? String(record.category) : ""
    readonly property bool aiDenoiseRecord: root.category.indexOf("ai_denoise_") === 0
    readonly property bool modelMissing: root.category === "ai_denoise_model_not_installed"

    function messageText() {
        switch (root.category) {
        case "ai_denoise_model_not_installed":
            return qsTr("The model file is not in the AI model folder.")
        case "ai_denoise_device_too_slow":
            return qsTr("This photo would take too long on this GPU.")
        case "ai_denoise_sensor_not_supported":
            return qsTr("AI Denoise supports Bayer RAW photos only.")
        default:
            return qsTr("The model stopped while processing this photo.")
        }
    }

    title: root.aiDenoiseRecord ? String(root.record.title || "") : ""
    message: root.aiDenoiseRecord ? root.messageText() : ""
    detail: root.aiDenoiseRecord ? String(root.record.detail || "") : ""
    primaryText: root.modelMissing ? qsTr("Manage") : qsTr("Turn Off AI Denoise")
    primaryEnabled: root.modelMissing || root.controlsEnabled
    secondaryText: root.modelMissing ? qsTr("Turn Off AI Denoise") : ""
    secondaryEnabled: root.controlsEnabled

    onPrimaryClicked: {
        if (root.modelMissing)
            root.manageRequested()
        else
            root.turnOffRequested()
    }
    onSecondaryClicked: root.turnOffRequested()
}
