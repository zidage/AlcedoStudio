import QtQuick
import QtQuick.Controls

// Shared dark popup menu for Alcedo chrome (Library grid, editor filmstrip,
// toolbar dropdowns). Visual identity: DESIGN.md "Context menus" —
// bgBaseColor surface, panelRadius shell, dividerColor hairline, hoverColor
// row wash via the AppMenuItem default delegate (also styles sub-menu rows).
Menu {
    id: control

    delegate: AppMenuItem {}
    padding: appTheme.spaceXs
    // True: the menu is as wide as its widest row (at least the 180 px shell), so rows with
    // key caps (AppIconMenuItem) are not squeezed into the shell width. False keeps the shell
    // width, and long AppMenuItem titles wrap.
    property bool fitRowWidth: false

    width: {
        if (!fitRowWidth)
            return implicitWidth
        let widest = 180 - leftPadding - rightPadding
        for (let i = 0; i < count; ++i) {
            const item = itemAt(i)
            if (item)
                widest = Math.max(widest, item.implicitWidth)
        }
        return widest + leftPadding + rightPadding
    }

    function openAt(sceneX, sceneY) {
        x = Math.max(0, sceneX)
        y = Math.max(0, sceneY)
        open()
    }

    background: Rectangle {
        implicitWidth: 180
        radius: appTheme.panelRadius
        color: appTheme.bgBaseColor
        border.width: 1
        border.color: appTheme.dividerColor
    }

    enter: Transition {
        NumberAnimation {
            property: "opacity"
            from: 0.0
            to: 1.0
            duration: appTheme.reduceMotion ? 0 : appTheme.motionFadeMs
        }
    }

    exit: Transition {
        NumberAnimation {
            property: "opacity"
            from: 1.0
            to: 0.0
            duration: appTheme.reduceMotion ? 0 : appTheme.motionFadeMs
        }
    }
}
