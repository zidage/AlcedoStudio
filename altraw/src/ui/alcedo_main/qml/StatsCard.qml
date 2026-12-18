import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts

// Album Inspector value list (bars, chips, or rank dots). The section header, the
// fold state, and the header actions belong to the InspectorSection around it.
Item {
    id: card
    implicitHeight: cardCol.implicitHeight

    property var model: []
    readonly property int previewLimit: 10
    readonly property int chipPreviewLimit: 3
    property string selectedLabel: ""
    property string displayMode: "bars"
    /// True: a search field above the values filters them while the user types. It never
    /// changes the library query; only a click on a value does.
    property bool searchable: false
    property alias filterText: searchInput.text
    signal barClicked(string label)

    readonly property string filterKey: searchable ? filterText.trim().toLowerCase() : ""
    readonly property bool filtering: filterKey !== ""
    /// The model entries whose label contains the search text (case-insensitive). The
    /// selected value stays in the list; when it does not match, it comes first.
    readonly property var filteredItems: {
        if (!model) return [];
        if (!filtering) return model;
        const entries = [];
        let selectedEntry = null;
        for (let i = 0; i < model.length; ++i) {
            const label = String(model[i].label);
            if (label.toLowerCase().indexOf(filterKey) >= 0) {
                entries.push(model[i]);
            } else if (selectedLabel !== "" && label === selectedLabel) {
                selectedEntry = model[i];
            }
        }
        if (selectedEntry !== null) entries.unshift(selectedEntry);
        return entries;
    }

    function withAlpha(color, alpha) {
        return Qt.rgba(color.r, color.g, color.b, alpha);
    }

    // Neutral rank dots. A selected row sits on the light list well, so its dot uses the ink.
    function lensDotColor(index, isSelected) {
        if (isSelected) return appTheme.editorListSelectedInkColor;
        if (index === 0) return appTheme.textColor;
        if (index === 1) return appTheme.textMutedColor;
        if (index === 2) return card.withAlpha(appTheme.textMutedColor, 0.55);
        return card.withAlpha(appTheme.textMutedColor, 0.75);
    }

    readonly property int totalItems: model ? model.length : 0
    property bool showAll: false
    readonly property var visibleItems: {
        if (!model) return [];
        // While the user searches, every matching value shows; the preview limit returns
        // when the field is cleared.
        if (filtering) return filteredItems;

        const n = model.length;
        if (displayMode === "chips") {
            if (showAll) {
                return model;
            }
            const limit = Math.min(chipPreviewLimit, n);
            const entries = [];
            for (let i = 0; i < limit; ++i) entries.push(model[i]);

            if (selectedLabel !== "") {
                let alreadyVisible = false;
                for (let i = 0; i < entries.length; ++i) {
                    if (String(entries[i].label) === selectedLabel) {
                        alreadyVisible = true;
                        break;
                    }
                }
                if (!alreadyVisible) {
                    for (let i = limit; i < n; ++i) {
                        if (String(model[i].label) === selectedLabel) {
                            if (entries.length < chipPreviewLimit) {
                                entries.push(model[i]);
                            } else if (entries.length > 0) {
                                entries[entries.length - 1] = model[i];
                            }
                            break;
                        }
                    }
                }
            }
            return entries;
        }

        const limit = showAll ? n : Math.min(n, previewLimit);
        const entries = [];
        for (let i = 0; i < limit; ++i) entries.push(model[i]);
        return entries;
    }
    readonly property int visibleCount: visibleItems.length
    readonly property int hiddenCount: filtering ? 0 : Math.max(0, totalItems - visibleCount)
    readonly property bool hasOverflow: hiddenCount > 0
    /// "Show less" applies when every value shows and there are more than the preview.
    readonly property bool canShowLess: showAll && !filtering
        && totalItems > (displayMode === "chips" ? chipPreviewLimit : previewLimit)

    function maxCount() {
        let m = 1;
        if (!visibleItems) return m;
        for (let i = 0; i < visibleItems.length; ++i) {
            const c = Number(visibleItems[i].count);
            if (c > m) m = c;
        }
        return m;
    }

    ColumnLayout {
        id: cardCol
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 8

        // --- search: a plain TextInput in a hairline box, no style-provided field chrome ---
        Rectangle {
            objectName: "statsCardSearchField"
            visible: card.searchable && card.totalItems > 0
            Layout.fillWidth: true
            Layout.preferredHeight: appTheme.collectionRowHeight
            radius: appTheme.controlRadiusSmall
            color: appTheme.bgCanvasColor
            border.width: 1
            border.color: searchInput.activeFocus ? appTheme.textMutedColor
                                                  : appTheme.dividerColor

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: appTheme.spaceSm
                anchors.rightMargin: appTheme.spaceXs
                spacing: 6

                ColorImage {
                    Layout.preferredWidth: 12
                    Layout.preferredHeight: 12
                    Layout.alignment: Qt.AlignVCenter
                    source: "qrc:/panel_icons/search.svg"
                    sourceSize.width: 24
                    sourceSize.height: 24
                    fillMode: Image.PreserveAspectFit
                    smooth: true
                    color: appTheme.textMutedColor
                }

                TextInput {
                    id: searchInput
                    objectName: "statsCardSearchInput"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    verticalAlignment: TextInput.AlignVCenter
                    clip: true
                    selectByMouse: true
                    color: appTheme.textColor
                    font.family: appTheme.uiFontFamily
                    font.pixelSize: appTheme.fontSizeCaption
                    selectedTextColor: appTheme.textColor
                    selectionColor: card.withAlpha(appTheme.textMutedColor, 0.6)
                    Keys.onEscapePressed: function(event) {
                        if (searchInput.text.length > 0) {
                            searchInput.clear()
                            event.accepted = true
                        }
                    }

                    Text {
                        anchors.fill: parent
                        verticalAlignment: Text.AlignVCenter
                        visible: searchInput.text.length === 0
                                 && searchInput.preeditText.length === 0
                        text: qsTr("Search")
                        color: appTheme.textMutedColor
                        font: searchInput.font
                        elide: Text.ElideRight
                    }
                }

                Item {
                    objectName: "statsCardSearchClear"
                    visible: searchInput.text.length > 0
                    Layout.preferredWidth: 18
                    Layout.preferredHeight: 18
                    Layout.alignment: Qt.AlignVCenter

                    Label {
                        anchors.centerIn: parent
                        text: "×"
                        color: clearHit.containsMouse ? appTheme.textColor
                                                      : appTheme.textMutedColor
                        font.pixelSize: 14
                    }

                    MouseArea {
                        id: clearHit
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: searchInput.clear()
                    }
                }
            }
        }

        // --- bars ---
        ColumnLayout {
            visible: card.displayMode === "bars"
            Layout.fillWidth: true
            spacing: 3

            Repeater {
                model: card.visibleCount
                delegate: Item {
                    required property int index
                    Layout.fillWidth: true
                    implicitHeight: Math.max(24, statsBarRow.implicitHeight)

                    readonly property var entry: card.visibleItems[index]
                    readonly property string entryLabel: entry ? String(entry.label) : ""
                    readonly property int entryCount: entry ? Number(entry.count) : 0
                    readonly property real fraction: entryCount / card.maxCount()
                    readonly property bool isSelected: entryLabel === card.selectedLabel
                                                      && card.selectedLabel !== ""

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        hoverEnabled: true
                        onClicked: card.barClicked(entryLabel)

                        Rectangle {
                            anchors.fill: parent
                            radius: 3
                            color: "#FFFFFF"
                            opacity: parent.containsMouse && !isSelected ? 0.04 : 0
                        }
                    }

                    // Selected row: the monochrome list well behind the bar.
                    Rectangle {
                        visible: isSelected
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        height: 20
                        radius: 3
                        color: appTheme.editorListSelectedFillColor
                    }

                    Rectangle {
                        anchors.left: parent.left
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width * fraction
                        height: 20
                        radius: 3
                        color: isSelected ? appTheme.editorListSelectedInkColor
                                          : appTheme.textMutedColor
                        opacity: isSelected ? 0.18 : 0.3
                    }

                    RowLayout {
                        id: statsBarRow
                        anchors.fill: parent
                        anchors.leftMargin: 6
                        anchors.rightMargin: 6

                        Label {
                            Layout.fillWidth: true
                            text: entryLabel
                            color: isSelected ? appTheme.editorListSelectedInkColor
                                              : appTheme.textColor
                            font.family: appTheme.dataFontFamily
                            font.pixelSize: 11
                            font.weight: 400
                            wrapMode: Text.Wrap
                        }

                        Label {
                            text: entryCount
                            color: isSelected ? appTheme.editorListSelectedInkColor
                                              : appTheme.textMutedColor
                            font.family: appTheme.dataFontFamily
                            font.pixelSize: 11
                            font.weight: 500
                        }
                    }
                }
            }

            Label {
                visible: card.totalItems === 0
                text: qsTr("No data available")
                color: appTheme.textMutedColor
                font.pixelSize: 11
                font.italic: true
                Layout.alignment: Qt.AlignHCenter
                Layout.topMargin: 4
            }
        }

        // --- chips ---
        Item {
            visible: card.displayMode === "chips"
            Layout.fillWidth: true
            implicitHeight: chipsFlow.implicitHeight

            Flow {
                id: chipsFlow
                width: parent.width
                spacing: 8

                Repeater {
                    model: card.visibleCount
                    delegate: Rectangle {
                        required property int index
                        readonly property var entry: card.visibleItems[index]
                        readonly property string entryLabel: entry ? String(entry.label) : ""
                        readonly property bool isSelected: entryLabel === card.selectedLabel
                                                          && card.selectedLabel !== ""

                        id: chip
                        height: Math.max(38, chipLabel.implicitHeight + appTheme.spaceMd)
                        radius: 19
                        implicitWidth: Math.min(chipLabel.implicitWidth + 28, 170)
                        color: isSelected
                            ? appTheme.editorListSelectedFillColor
                            : chipHitArea.containsMouse
                                ? appTheme.controlHoveredFillColor
                                : appTheme.controlFillColor
                        border.width: 1
                        border.color: isSelected
                            ? appTheme.editorListSelectedFillColor
                            : appTheme.cardBorderColor

                        MouseArea {
                            id: chipHitArea
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            hoverEnabled: true
                            onClicked: card.barClicked(entryLabel)
                        }

                        Label {
                            id: chipLabel
                            anchors.centerIn: parent
                            width: Math.min(implicitWidth, 142)
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            text: entryLabel
                            color: isSelected ? appTheme.editorListSelectedInkColor
                                              : appTheme.textColor
                            font.family: appTheme.uiFontFamily
                            font.pixelSize: 11
                            font.weight: isSelected ? 700 : 600
                        }
                    }
                }

                Rectangle {
                    visible: card.hiddenCount > 0
                    height: 38
                    radius: 19
                    implicitWidth: moreLabel.implicitWidth + 28
                    color: "transparent"
                    border.width: 1
                    border.color: appTheme.controlBorderColor

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        hoverEnabled: true
                        onClicked: card.showAll = true
                    }

                    Label {
                        id: moreLabel
                        anchors.centerIn: parent
                        text: "+" + card.hiddenCount + qsTr(" more")
                        color: appTheme.textColor
                        font.family: appTheme.uiFontFamily
                        font.pixelSize: 11
                        font.weight: 700
                    }
                }

                Rectangle {
                    visible: card.canShowLess
                    height: 38
                    radius: 19
                    implicitWidth: collapseLabel.implicitWidth + 28
                    color: "transparent"
                    border.width: 1
                    border.color: appTheme.controlBorderColor

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        hoverEnabled: true
                        onClicked: card.showAll = false
                    }

                    Label {
                        id: collapseLabel
                        anchors.centerIn: parent
                        text: qsTr("Show less")
                        color: appTheme.textColor
                        font.family: appTheme.uiFontFamily
                        font.pixelSize: 11
                        font.weight: 700
                    }
                }

                Label {
                    visible: card.totalItems === 0
                    text: qsTr("No data available")
                    color: appTheme.textMutedColor
                    font.pixelSize: 11
                    font.italic: true
                }
            }
        }

        // --- dots ---
        ColumnLayout {
            visible: card.displayMode === "dots"
            Layout.fillWidth: true
            spacing: 6

            Repeater {
                model: card.visibleCount
                delegate: Item {
                    required property int index
                    Layout.fillWidth: true
                    implicitHeight: Math.max(42, statsDotRow.implicitHeight)

                    readonly property var entry: card.visibleItems[index]
                    readonly property string entryLabel: entry ? String(entry.label) : ""
                    readonly property int entryCount: entry ? Number(entry.count) : 0
                    readonly property bool isSelected: entryLabel === card.selectedLabel
                                                      && card.selectedLabel !== ""

                    Rectangle {
                        anchors.fill: parent
                        radius: 6
                        color: isSelected
                            ? appTheme.editorListSelectedFillColor
                            : dotHitArea.containsMouse
                                ? appTheme.controlFillColor
                                : "transparent"
                    }

                    MouseArea {
                        id: dotHitArea
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        hoverEnabled: true
                        onClicked: card.barClicked(entryLabel)
                    }

                    RowLayout {
                        id: statsDotRow
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        spacing: 10

                        Rectangle {
                            implicitWidth: 9
                            implicitHeight: 9
                            radius: 4.5
                            color: card.lensDotColor(index, isSelected)
                            Layout.alignment: Qt.AlignVCenter
                        }

                        Label {
                            Layout.fillWidth: true
                            text: entryLabel
                            color: isSelected ? appTheme.editorListSelectedInkColor
                                              : card.withAlpha(appTheme.textColor, 0.78)
                            font.family: appTheme.dataFontFamily
                            font.pixelSize: 12
                            font.weight: isSelected ? 600 : 500
                            wrapMode: Text.Wrap
                        }

                        Label {
                            text: entryCount
                            color: isSelected
                                ? appTheme.editorListSelectedInkColor
                                : appTheme.textMutedColor
                            font.family: appTheme.dataFontFamily
                            font.pixelSize: 12
                            font.weight: 500
                        }
                    }
                }
            }

            Label {
                visible: card.totalItems === 0
                text: qsTr("No data available")
                color: appTheme.textMutedColor
                font.pixelSize: 11
                font.italic: true
                Layout.alignment: Qt.AlignHCenter
                Layout.topMargin: 4
            }
        }

        Label {
            visible: (card.hasOverflow || card.canShowLess)
                     && (card.displayMode === "bars" || card.displayMode === "dots")
            text: card.showAll
                ? qsTr("Show less ▲")
                : qsTr("Show all %1 ▼").arg(card.totalItems)
            color: appTheme.textMutedColor
            font.pixelSize: 10
            font.underline: true
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: 2

            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: card.showAll = !card.showAll
            }
        }
    }
}
