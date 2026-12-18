import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Calendar filter of one date dimension (capture date or import time). `model` lists the days
// that match the other filters ({label: "YYYY-MM-DD", count}; a label that is not a day is the
// bucket of the photos without a date). The start period follows the span of those days: all
// years, the months of one year, the days of one month, or one day. A click on a year, month,
// or day selects that period and opens it; the breadcrumb returns to a coarser period.
Item {
    id: root
    objectName: "dateCalendar"
    implicitHeight: column.implicitHeight

    property var model: []
    /// "", a period ("YYYY", "YYYY-MM", "YYYY-MM-DD"), or the label of the no-date bucket.
    property string selectedLabel: ""
    /// The period to filter by, the no-date label, or "" to remove the date filter.
    signal periodSelected(string label)

    /// The locale of the app language (Settings > Language), not of the system: the month and
    /// weekday names, the first weekday, and the long date follow it.
    readonly property var uiLocale: {
        const code = typeof languageManager !== "undefined" && languageManager
                     ? String(languageManager.effectiveLanguageCode) : ""
        if (code.startsWith("zh"))
            return Qt.locale("zh_CN")
        if (code === "en")
            return Qt.locale("en_US")
        return Qt.locale()
    }

    readonly property int tileGap: 6
    readonly property int dayGap: 4
    readonly property color faintTextColor: Qt.rgba(appTheme.textMutedColor.r,
                                                    appTheme.textMutedColor.g,
                                                    appTheme.textMutedColor.b, 0.45)

    // --- periods ---

    function isPeriod(label) {
        return typeof label === "string" && /^\d{4}(-\d{2}(-\d{2})?)?$/.test(label)
    }

    function isDay(label) {
        return typeof label === "string" && /^\d{4}-\d{2}-\d{2}$/.test(label)
    }

    /// True when @p label is @p period or lies inside it. Every label lies inside "".
    function within(label, period) {
        return period === "" || label === period || label.startsWith(period + "-")
    }

    /// Counts by year, month, and day, and the no-date bucket.
    function buildIndex(rows) {
        const out = { years: {}, months: {}, days: {}, dayKeys: [], yearKeys: [],
                      unknownLabel: "", unknownCount: 0, datedCount: 0 }
        if (!rows)
            return out
        for (let i = 0; i < rows.length; ++i) {
            const label = String(rows[i].label)
            const count = Number(rows[i].count) || 0
            if (!isDay(label)) {
                out.unknownLabel = label
                out.unknownCount += count
                continue
            }
            const year = label.slice(0, 4)
            const month = label.slice(0, 7)
            if (out.years[year] === undefined)
                out.yearKeys.push(year)
            out.years[year] = (out.years[year] || 0) + count
            out.months[month] = (out.months[month] || 0) + count
            out.days[label] = (out.days[label] || 0) + count
            out.dayKeys.push(label)
            out.datedCount += count
        }
        out.yearKeys.sort(function(a, b) { return a < b ? 1 : a > b ? -1 : 0 })
        return out
    }

    /// The finest period that holds every day and the selected period: "" for several years,
    /// "YYYY" for one year, "YYYY-MM" for one month, "YYYY-MM-DD" for one day.
    function startPeriod(dayKeys, selected) {
        const labels = dayKeys.slice()
        if (isPeriod(selected))
            labels.push(selected)
        if (labels.length === 0)
            return ""
        let parts = labels[0].split("-")
        for (let i = 1; i < labels.length && parts.length > 0; ++i) {
            const other = labels[i].split("-")
            let n = 0
            while (n < parts.length && n < other.length && parts[n] === other[n])
                ++n
            parts = parts.slice(0, n)
        }
        return parts.join("-")
    }

    /// The period whose parts the calendar shows: the selection (the month of a selected day),
    /// or the start period when nothing finer is selected.
    function viewPeriod(start, selected) {
        if (start.length === 10)
            return start
        if (!isPeriod(selected) || !within(selected, start) || selected.length <= start.length)
            return start
        return selected.length === 10 ? selected.slice(0, 7) : selected
    }

    function partText(level, part) {
        if (level === 1)
            return root.uiLocale.standaloneMonthName(Number(part) - 1, Locale.ShortFormat)
        if (level === 2)
            return String(Number(part))
        return part
    }

    /// Breadcrumb entries from the start period down to the selection. Parts above the start
    /// period are context only; the last entry is the current one.
    function crumbsFor(start, selected, unknownLabel) {
        const out = []
        if (start === "")
            out.push({ period: "", text: qsTr("All"), context: false })
        const startParts = start === "" ? [] : start.split("-")
        for (let i = 0; i < startParts.length; ++i) {
            out.push({ period: startParts.slice(0, i + 1).join("-"),
                       text: partText(i, startParts[i]),
                       context: i < startParts.length - 1 })
        }
        if (isPeriod(selected) && within(selected, start) && selected.length > start.length) {
            const parts = selected.split("-")
            for (let i = startParts.length; i < parts.length; ++i) {
                out.push({ period: parts.slice(0, i + 1).join("-"),
                           text: partText(i, parts[i]), context: false })
            }
        } else if (selected !== "" && selected === unknownLabel) {
            out.push({ period: unknownLabel, text: qsTr("No date"), context: false })
        }
        for (let i = 0; i < out.length; ++i)
            out[i].current = i === out.length - 1
        return out
    }

    /// Select @p period; the start period removes the date filter. A click on the current
    /// selection changes nothing.
    function choosePeriod(period) {
        const label = period === startLabel ? "" : period
        if (label !== selectedLabel)
            periodSelected(label)
    }

    /// A click on a day: select it, or return to its month when it is already selected.
    function chooseDay(day) {
        choosePeriod(day === selectedLabel ? day.slice(0, 7) : day)
    }

    function countOf(period) {
        if (period === "")
            return dates.datedCount + dates.unknownCount
        if (period === dates.unknownLabel)
            return dates.unknownCount
        if (period.length === 4)
            return dates.years[period] || 0
        if (period.length === 7)
            return dates.months[period] || 0
        return dates.days[period] || 0
    }

    function formatCount(count) {
        return Number(count).toLocaleString(root.uiLocale, "f", 0)
    }

    function pad2(n) {
        return n < 10 ? "0" + n : String(n)
    }

    function daysInMonth(year, month) {
        return new Date(year, month, 0).getDate()
    }

    /// Bar heights (0..1) for @p counts; an empty part is -1.
    function bars(counts) {
        let max = 1
        for (let i = 0; i < counts.length; ++i)
            max = Math.max(max, counts[i])
        return counts.map(function(c) { return c > 0 ? c / max : -1 })
    }

    readonly property var dates: buildIndex(model)
    readonly property string startLabel: startPeriod(dates.dayKeys, selectedLabel)
    readonly property string viewLabel: viewPeriod(startLabel, selectedLabel)
    readonly property var crumbs: crumbsFor(startLabel, selectedLabel, dates.unknownLabel)
    readonly property bool hasDates: dates.dayKeys.length > 0
    readonly property bool showsSingleDay: viewLabel.length === 10
    readonly property bool showsDays: viewLabel.length === 7
    readonly property bool showsTiles: hasDates && viewLabel.length <= 4

    /// Year tiles (bars by month) or month tiles of one year (bars by day).
    readonly property var periodTiles: {
        if (!showsTiles)
            return []
        const out = []
        if (viewLabel === "") {
            for (let i = 0; i < dates.yearKeys.length; ++i) {
                const year = dates.yearKeys[i]
                const counts = []
                for (let m = 1; m <= 12; ++m)
                    counts.push(dates.months[year + "-" + pad2(m)] || 0)
                out.push({ period: year, title: year, count: dates.years[year], bars: bars(counts) })
            }
            return out
        }
        const year = Number(viewLabel)
        for (let m = 1; m <= 12; ++m) {
            const month = viewLabel + "-" + pad2(m)
            const counts = []
            for (let d = 1; d <= daysInMonth(year, m); ++d)
                counts.push(dates.days[month + "-" + pad2(d)] || 0)
            out.push({ period: month, title: partText(1, pad2(m)),
                       count: dates.months[month] || 0, bars: bars(counts) })
        }
        return out
    }

    // Qt gives Sunday as 7 or 0; the cells count from Sunday = 0.
    readonly property int firstWeekday: uiLocale.firstDayOfWeek % 7

    /// The day cells of the shown month, after blank cells up to its first weekday.
    readonly property var dayCells: {
        if (!showsDays)
            return []
        const year = Number(viewLabel.slice(0, 4))
        const month = Number(viewLabel.slice(5, 7))
        const out = []
        const lead = (new Date(year, month - 1, 1).getDay() - firstWeekday + 7) % 7
        for (let i = 0; i < lead; ++i)
            out.push({ period: "", day: 0, count: 0 })
        for (let d = 1; d <= daysInMonth(year, month); ++d) {
            const period = viewLabel + "-" + pad2(d)
            out.push({ period: period, day: d, count: dates.days[period] || 0 })
        }
        return out
    }

    // A short fade and scale when the shown period changes: in when it gets finer, out when
    // it gets coarser.
    property string shownView: ""
    onViewLabelChanged: {
        const finer = viewLabel.length > shownView.length
        shownView = viewLabel
        if (appTheme.reduceMotion)
            return
        body.scale = finer ? 0.97 : 1.03
        body.opacity = 0
        viewAnimation.restart()
    }
    Component.onCompleted: shownView = viewLabel

    ParallelAnimation {
        id: viewAnimation
        NumberAnimation {
            target: body; property: "opacity"; to: 1
            duration: appTheme.motionFadeMs; easing.type: appTheme.motionEasing
        }
        NumberAnimation {
            target: body; property: "scale"; to: 1
            duration: appTheme.motionFadeMs; easing.type: appTheme.motionEasing
        }
    }

    ColumnLayout {
        id: column
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 8

        // --- breadcrumb and the photo count of the selection ---
        RowLayout {
            visible: root.hasDates || root.dates.unknownCount > 0
            Layout.fillWidth: true
            Layout.preferredHeight: 22
            spacing: 2

            Repeater {
                model: root.crumbs

                delegate: RowLayout {
                    id: crumb
                    required property var modelData
                    required property int index
                    spacing: 2

                    Label {
                        visible: crumb.index > 0
                        text: "›"
                        color: root.faintTextColor
                        font.pixelSize: appTheme.fontSizeMicro
                    }

                    Rectangle {
                        id: crumbBox
                        readonly property bool canChoose: !crumb.modelData.context
                                                          && !crumb.modelData.current
                        objectName: "dateCalendarCrumb_" + (crumb.modelData.period === ""
                                                            ? "all" : crumb.modelData.period)
                        implicitWidth: crumbText.implicitWidth + 10
                        implicitHeight: 20
                        radius: 3
                        color: crumbBox.canChoose && crumbHit.containsMouse
                               ? appTheme.controlHoveredFillColor : "transparent"

                        Label {
                            id: crumbText
                            anchors.centerIn: parent
                            text: crumb.modelData.text
                            color: crumb.modelData.current || (crumbHit.containsMouse
                                                               && crumbBox.canChoose)
                                   ? appTheme.textColor : appTheme.textMutedColor
                            font.family: appTheme.headlineFontFamily
                            font.pixelSize: appTheme.fontSizeBody
                            font.weight: crumb.modelData.current ? 700 : 600
                        }

                        MouseArea {
                            id: crumbHit
                            anchors.fill: parent
                            enabled: crumbBox.canChoose
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: root.choosePeriod(crumb.modelData.period)
                        }
                    }
                }
            }

            Item { Layout.fillWidth: true }

            Label {
                objectName: "dateCalendarCount"
                text: root.formatCount(root.countOf(root.selectedLabel !== ""
                                                    ? root.selectedLabel : root.startLabel))
                color: appTheme.textMutedColor
                font.family: appTheme.headlineFontFamily
                font.pixelSize: appTheme.fontSizeCaption
                font.weight: 600
            }
        }

        Item {
            id: body
            Layout.fillWidth: true
            implicitHeight: bodyColumn.implicitHeight
            transformOrigin: Item.Top

            ColumnLayout {
                id: bodyColumn
                anchors.left: parent.left
                anchors.right: parent.right
                spacing: 8

                // --- years, or the months of one year ---
                Grid {
                    visible: root.showsTiles
                    Layout.fillWidth: true
                    columns: 3
                    spacing: root.tileGap

                    Repeater {
                        model: root.periodTiles

                        delegate: Rectangle {
                            id: tile
                            required property var modelData
                            readonly property bool empty: modelData.count <= 0
                            readonly property bool selected: modelData.period === root.selectedLabel
                            objectName: "dateCalendarTile_" + modelData.period
                            width: Math.floor((root.width - 2 * root.tileGap) / 3)
                            height: 66
                            radius: 3
                            color: empty ? "transparent"
                                         : selected ? appTheme.editorListSelectedFillColor
                                                    : tileHit.containsMouse
                                                      ? appTheme.controlHoveredFillColor
                                                      : appTheme.controlFillColor
                            border.width: 1
                            border.color: empty ? "transparent"
                                                : selected ? appTheme.editorListSelectedFillColor
                                                           : appTheme.cardBorderColor

                            Column {
                                x: 8
                                y: 7
                                spacing: 1

                                Label {
                                    text: tile.modelData.title
                                    color: tile.empty ? root.faintTextColor
                                                      : tile.selected
                                                        ? appTheme.editorListSelectedInkColor
                                                        : appTheme.textColor
                                    font.family: appTheme.headlineFontFamily
                                    font.pixelSize: 15
                                    font.weight: 700
                                }

                                Label {
                                    visible: !tile.empty
                                    text: root.formatCount(tile.modelData.count)
                                    color: tile.selected ? appTheme.editorListSelectedInkColor
                                                         : appTheme.textMutedColor
                                    font.family: appTheme.headlineFontFamily
                                    font.pixelSize: appTheme.fontSizeMicro
                                    font.weight: 600
                                }
                            }

                            // Photos by month of a year, or by day of a month.
                            Row {
                                visible: !tile.empty
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                anchors.leftMargin: 8
                                anchors.rightMargin: 8
                                anchors.bottomMargin: 6
                                height: 12
                                spacing: tile.modelData.bars.length > 12 ? 0.5 : 1

                                Repeater {
                                    model: tile.modelData.bars

                                    delegate: Rectangle {
                                        required property var modelData
                                        readonly property int barCount: tile.modelData.bars.length
                                        anchors.bottom: parent.bottom
                                        width: (parent.width - parent.spacing * (barCount - 1))
                                               / barCount
                                        height: modelData < 0 ? 1 : Math.max(2, 12 * modelData)
                                        radius: 1
                                        color: tile.selected ? appTheme.editorListSelectedInkColor
                                                             : appTheme.textMutedColor
                                        opacity: modelData < 0 ? 0.15 : 0.55
                                    }
                                }
                            }

                            MouseArea {
                                id: tileHit
                                anchors.fill: parent
                                enabled: !tile.empty
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: root.choosePeriod(tile.modelData.period)
                            }
                        }
                    }
                }

                // --- the days of one month ---
                Grid {
                    visible: root.showsDays
                    Layout.fillWidth: true
                    columns: 7
                    columnSpacing: root.dayGap
                    rowSpacing: root.dayGap

                    Repeater {
                        model: root.showsDays ? 7 : 0

                        delegate: Label {
                            required property int index
                            width: Math.floor((root.width - 6 * root.dayGap) / 7)
                            horizontalAlignment: Text.AlignHCenter
                            text: root.uiLocale.standaloneDayName((root.firstWeekday + index) % 7,
                                                                Locale.NarrowFormat)
                            color: root.faintTextColor
                            font.family: appTheme.uiFontFamily
                            font.pixelSize: appTheme.fontSizeMicro
                            font.weight: 700
                        }
                    }

                    Repeater {
                        model: root.dayCells

                        delegate: Rectangle {
                            id: dayCell
                            required property var modelData
                            readonly property bool blank: modelData.period === ""
                            readonly property bool empty: modelData.count <= 0
                            readonly property bool selected: !blank
                                                             && modelData.period === root.selectedLabel
                            objectName: blank ? "" : "dateCalendarDay_" + modelData.period
                            width: Math.floor((root.width - 6 * root.dayGap) / 7)
                            height: 36
                            radius: 3
                            color: blank || empty ? "transparent"
                                                  : selected ? appTheme.editorListSelectedFillColor
                                                             : dayHit.containsMouse
                                                               ? appTheme.controlHoveredFillColor
                                                               : appTheme.controlFillColor
                            border.width: 1
                            border.color: blank || empty ? "transparent"
                                                         : selected
                                                           ? appTheme.editorListSelectedFillColor
                                                           : appTheme.cardBorderColor

                            Column {
                                visible: !dayCell.blank
                                anchors.centerIn: parent

                                Label {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    text: dayCell.modelData.day
                                    color: dayCell.empty ? root.faintTextColor
                                                         : dayCell.selected
                                                           ? appTheme.editorListSelectedInkColor
                                                           : appTheme.textColor
                                    font.family: appTheme.headlineFontFamily
                                    font.pixelSize: appTheme.fontSizeTitle
                                    font.weight: 700
                                }

                                Label {
                                    visible: !dayCell.empty
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    text: root.formatCount(dayCell.modelData.count)
                                    color: dayCell.selected ? appTheme.editorListSelectedInkColor
                                                            : appTheme.textMutedColor
                                    font.family: appTheme.headlineFontFamily
                                    font.pixelSize: 9
                                    font.weight: 600
                                }
                            }

                            MouseArea {
                                id: dayHit
                                anchors.fill: parent
                                enabled: !dayCell.blank && !dayCell.empty
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: root.chooseDay(dayCell.modelData.period)
                            }
                        }
                    }
                }

                // --- one day: nothing to choose ---
                RowLayout {
                    id: singleDay
                    visible: root.showsSingleDay
                    Layout.fillWidth: true
                    spacing: 12

                    readonly property date day: root.showsSingleDay
                        ? new Date(Number(root.viewLabel.slice(0, 4)),
                                   Number(root.viewLabel.slice(5, 7)) - 1,
                                   Number(root.viewLabel.slice(8, 10)))
                        : new Date()

                    Rectangle {
                        objectName: "dateCalendarSingleDay"
                        implicitWidth: 52
                        implicitHeight: 58
                        radius: 3
                        color: appTheme.controlFillColor
                        border.width: 1
                        border.color: appTheme.cardBorderColor

                        Column {
                            anchors.centerIn: parent

                            Label {
                                anchors.horizontalCenter: parent.horizontalCenter
                                text: root.showsSingleDay
                                      ? root.partText(1, root.viewLabel.slice(5, 7)) : ""
                                color: appTheme.textMutedColor
                                font.family: appTheme.uiFontFamily
                                font.pixelSize: appTheme.fontSizeMicro
                                font.weight: 700
                            }

                            Label {
                                anchors.horizontalCenter: parent.horizontalCenter
                                text: root.showsSingleDay
                                      ? root.partText(2, root.viewLabel.slice(8, 10)) : ""
                                color: appTheme.textColor
                                font.family: appTheme.headlineFontFamily
                                font.pixelSize: 22
                                font.weight: 700
                            }
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        text: singleDay.day.toLocaleDateString(root.uiLocale, Locale.LongFormat)
                        elide: Text.ElideRight
                        color: appTheme.textColor
                        font.family: appTheme.uiFontFamily
                        font.pixelSize: appTheme.fontSizeTitle
                        font.weight: 600
                    }
                }

                // --- photos without a date, at the start period only ---
                Rectangle {
                    id: noDateChip
                    readonly property bool selected: root.dates.unknownLabel !== ""
                                                     && root.selectedLabel === root.dates.unknownLabel
                    visible: root.dates.unknownCount > 0 && root.viewLabel === root.startLabel
                    objectName: "dateCalendarNoDate"
                    implicitWidth: noDateRow.implicitWidth + 16
                    implicitHeight: 24
                    radius: 3
                    color: selected ? appTheme.editorListSelectedFillColor
                                    : noDateHit.containsMouse ? appTheme.controlHoveredFillColor
                                                              : appTheme.controlFillColor
                    border.width: 1
                    border.color: selected ? appTheme.editorListSelectedFillColor
                                           : appTheme.cardBorderColor

                    Row {
                        id: noDateRow
                        anchors.centerIn: parent
                        spacing: 6

                        Label {
                            text: qsTr("No date")
                            color: noDateChip.selected ? appTheme.editorListSelectedInkColor
                                                          : appTheme.textColor
                            font.family: appTheme.uiFontFamily
                            font.pixelSize: appTheme.fontSizeCaption
                            font.weight: 600
                        }

                        Label {
                            text: root.formatCount(root.dates.unknownCount)
                            color: noDateChip.selected ? appTheme.editorListSelectedInkColor
                                                          : appTheme.textMutedColor
                            font.family: appTheme.headlineFontFamily
                            font.pixelSize: appTheme.fontSizeCaption
                            font.weight: 600
                        }
                    }

                    MouseArea {
                        id: noDateHit
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.choosePeriod(noDateChip.selected ? root.startLabel
                                                                     : root.dates.unknownLabel)
                    }
                }

                Label {
                    visible: !root.hasDates && root.dates.unknownCount === 0
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 4
                    text: qsTr("No data available")
                    color: appTheme.textMutedColor
                    font.pixelSize: appTheme.fontSizeCaption
                    font.italic: true
                }
            }
        }
    }
}
