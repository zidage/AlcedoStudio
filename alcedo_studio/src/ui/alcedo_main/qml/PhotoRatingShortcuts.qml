import QtQuick

Item {
    id: root

    required property string workspace
    required property bool inputAvailable
    signal ratingRequested(int rating)

    readonly property string ratingScope: workspace === "library" || workspace === "editor"
                                          ? "workspace.photoRatings" : ""

    Repeater {
        model: ["editor.clearRating", "editor.rate1", "editor.rate2", "editor.rate3",
                "editor.rate4", "editor.rate5"]
        delegate: RegisteredShortcut {
            required property int index
            required property string modelData

            commandId: modelData
            activeScope: root.ratingScope
            commandEnabled: root.inputAvailable
            onActivated: root.ratingRequested(index)
        }
    }
}
