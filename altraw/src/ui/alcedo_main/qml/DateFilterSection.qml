import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Album-inspector date filter: the DateCalendar or a GitHub-style activity graph.
// Style is local; both views consume the same dateStats list. The header band, the fold
// state, and the header actions come from InspectorSection.
InspectorSection {
    id: section
    objectName: "dateFilterSection"

    property var model: []
    property string selectedLabel: ""
    property var folderKey: 0
    property string styleKey: "calendar"
    /// False shows only the calendar, without the activity graph and the style switch.
    property bool activityAvailable: true
    /// A date label to toggle with StatsEngine.ToggleStatsFilter: a year, month, or day, or
    /// the no-date label. The current label clears the filter.
    signal dayClicked(string label)

    readonly property var styleItems: [
        {
            key: "calendar",
            icon: "qrc:/panel_icons/calendar.svg",
            label: qsTr("Calendar"),
            itemObjectName: "dateFilterStyleCalendar"
        },
        {
            key: "activity",
            icon: "qrc:/panel_icons/layout-grid.svg",
            label: qsTr("Activity"),
            itemObjectName: "dateFilterStyleActivity"
        }
    ]

    SlidingIconNav {
        id: styleNav
        objectName: "dateFilterStyleNav"
        visible: section.contentLive && section.activityAvailable
        Layout.alignment: Qt.AlignLeft
        currentKey: section.styleKey
        items: section.styleItems
        thumbObjectName: "dateFilterStyleNavThumb"
        trackColor: appTheme.bgCanvasColor
        onActivated: function(key) {
            section.styleKey = key
        }
    }

    Loader {
        id: calendarLoader
        objectName: "dateFilterCalendarLoader"
        Layout.fillWidth: true
        active: section.contentLive
                && (section.styleKey === "calendar" || !section.activityAvailable)
        visible: status === Loader.Ready
        Layout.preferredHeight: (status === Loader.Ready && item) ? item.implicitHeight : 0
        sourceComponent: calendarComponent
    }

    Loader {
        id: graphLoader
        objectName: "dateFilterGraphLoader"
        Layout.fillWidth: true
        active: section.contentLive && section.activityAvailable
                && section.styleKey === "activity"
        asynchronous: true
        visible: status === Loader.Ready
        Layout.preferredHeight: (status === Loader.Ready && item) ? item.implicitHeight : 0
        sourceComponent: graphComponent
    }

    Component {
        id: calendarComponent
        DateCalendar {
            model: section.model
            selectedLabel: section.selectedLabel
            // ToggleStatsFilter replaces a different label and clears the same one.
            onPeriodSelected: function(label) {
                section.dayClicked(label === "" ? section.selectedLabel : label)
            }
        }
    }

    Component {
        id: graphComponent
        DateCommitGraph {
            model: section.model
            selectedLabel: section.selectedLabel
            folderKey: section.folderKey
            onDayClicked: function(label) { section.dayClicked(label) }
        }
    }
}
