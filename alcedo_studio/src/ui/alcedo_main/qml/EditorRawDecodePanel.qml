import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Alcedo.Main 1.0

// RAW Decode panel. Import already asked LibRaw whether the file is
// decodable; this panel only presents controls and submits complete operator
// parameter objects through the typed adjustment models. The option lists,
// defaults, and parameter objects come from EditorParameterCatalog. For a raster image
// (JPEG, PNG, TIFF, OpenEXR) it hides white balance and the RAW decode
// controls and shows the input color and the input profile menu instead.
Item {
    id: root
    objectName: "editorAdjustmentPanel_raw"

    property var theme: null
    property var editorSession: null
    // EditorAiDenoiseControl (AI Denoise plan, DN7); null hides the switch.
    property var aiDenoise: null
    // The application host: opens the AI Models page of the settings.
    property var host: null
    property bool controlsEnabled: true
    property bool restoring: false
    // Develop `input` object of a raster document, from the "input_profile"
    // projection. rasterInput is false for a RAW document.
    property bool rasterInput: false
    property var inputInfo: ({})
    property var lensBrandEntries: []
    property var lensModelEntries: []
    // Auto-recognition checkbox state. Checked = submit the detected catalog
    // pair; cleared by manual picks. Derived on snapshot load: detection
    // available AND (empty maker/model OR pair equals the detected entry).
    property bool lensAutoDetect: true
    // Lensfun profile that the Auto setting uses for the image, published by
    // the session (empty when no profile matches).
    readonly property string autoLensMake: editorSession
            && editorSession.autoLensMake !== undefined
            ? String(editorSession.autoLensMake) : ""
    readonly property string autoLensModel: editorSession
            && editorSession.autoLensModel !== undefined
            ? String(editorSession.autoLensModel) : ""

    readonly property var rawDefaults: parameterCatalog.uiDefault("raw_decode")
    // The AI Denoise switch of the open photo, read from the snapshot (load-only).
    property bool aiDenoiseOn: false
    readonly property bool aiDenoiseAvailable: root.aiDenoise !== null && root.aiDenoise.available
    readonly property string aiDenoiseSensor: root.aiDenoise ? String(root.aiDenoise.sensorLayout) : ""
    readonly property bool aiDenoiseSupported: root.aiDenoiseSensor === ""
                                               || root.aiDenoiseSensor === "bayer"
    // The model also does the demosaic: one locked segment replaces the method choices.
    readonly property var aiDenoiseMethodEntries: [{ value: "ai_denoise", label: qsTr("AI Denoise") }]

    function setAiDenoise(on) {
        if (!root.aiDenoise)
            return
        if (!on) {
            root.aiDenoise.turnOff()
            return
        }
        const result = String(root.aiDenoise.turnOn())
        if (result === "model_not_installed" && root.host && root.host.openAiModelSettings)
            root.host.openAiModelSettings()
        if (result !== "on")
            aiDenoiseSwitch.checked = false
    }
    readonly property var lensDefaults: parameterCatalog.uiDefault("lens_calib")
    // The method of the document: the snapshot value or the last selection.
    property string documentMethod: "default"
    // Legacy is the X-Trans interpolation: the list has it for an X-Trans photo only. A Bayer
    // photo with a stored `legacy` renders with LMMSE and shows Auto. The sensor of the photo is
    // read after the snapshot, so the panel shows the document method again when the list changes.
    readonly property var rawMethodEntries: root.methodEntriesForSensor(root.aiDenoiseSensor)
    onRawMethodEntriesChanged: root.showDocumentMethod()
    // Decision D5: Auto keeps the description read from the file.
    readonly property var inputProfileEntries: root.catalogEntries("input_profile",
                                                                   "profile_override")

    EditorParameterCatalog {
        id: parameterCatalog
        objectName: "rawParameterCatalog"
    }

    // Catalog choices with the labels translated in this panel's context.
    function catalogEntries(field, name) {
        var result = []
        const options = parameterCatalog.options(field, name)
        for (var i = 0; i < options.length; ++i)
            result.push({ value: String(options[i].value), label: qsTr(String(options[i].label)) })
        return result
    }

    function methodEntriesForSensor(sensor) {
        const entries = root.catalogEntries("raw_decode", "method")
        if (sensor === "xtrans")
            return entries
        return entries.filter(function (entry) { return entry.value !== "legacy" })
    }

    function showDocumentMethod() {
        rawMethodModel.entries = root.rawMethodEntries
        root.setEnumValue(rawMethodModel, root.documentMethod, rawMethodModel.defaultIndex)
    }

    // UI value of a snapshot entry, or the field default when the entry is missing.
    function catalogUiValue(field, entry) {
        if (entry === undefined || entry === null)
            return parameterCatalog.uiDefault(field)
        return parameterCatalog.uiValue(field, entry)
    }

    function inputOriginText(origin) {
        switch (String(origin)) {
        case "icc_matrix_shaper":
        case "icc_cicp":
            return qsTr("embedded ICC")
        case "icc_lut_converted":
            return qsTr("embedded ICC, converted on import")
        case "png_cicp":
            return qsTr("PNG cICP")
        case "png_srgb_chunk":
            return qsTr("PNG sRGB chunk")
        case "png_gama_chrm":
            return qsTr("PNG gamma and chromaticities")
        case "exr_chromaticities":
            return qsTr("EXR chromaticities")
        case "exr_aces_container":
            return qsTr("EXR ACES container")
        case "exif_interop_adobe_rgb":
            return qsTr("EXIF Adobe RGB tag")
        default:
            return qsTr("no profile, assumed")
        }
    }

    // "Display P3 — embedded ICC", "sRGB — no profile, assumed".
    function inputColorText(info) {
        if (!info)
            return ""
        var name = info.profile_description ? String(info.profile_description) : ""
        if (name.length === 0) {
            if (info.origin === "default_srgb")
                name = qsTr("sRGB")
            else if (info.referral === "scene_linear")
                name = qsTr("Scene linear")
            else
                name = qsTr("Display referred")
        }
        return name + " \u2014 " + root.inputOriginText(info.origin)
    }

    function buildInputProfileParams() {
        return parameterCatalog.modelParamsJson("input_profile", {
            profile_override: String(inputProfileModel.currentValue || "auto")
        })
    }

    readonly property color colText: theme ? theme.colText : appTheme.textColor
    readonly property color colMuted: theme ? theme.colTextMuted : appTheme.textMutedColor
    readonly property color colAccent: theme ? theme.colAccentPrimary : appTheme.accentColor
    readonly property color colCardSurface: theme ? theme.colCardSurface : appTheme.cardSurfaceColor
    readonly property color colCardBorder: theme ? theme.colCardBorder : appTheme.cardBorderColor
    readonly property color colBase: theme ? theme.colBgBase : appTheme.bgBaseColor
    readonly property color colHover: theme ? theme.colHover : appTheme.hoverColor

    // Panel-level selection aliases so the method-track segments re-evaluate
    // when currentIndex changes or snapshot load restores (selectedPath rule).
    readonly property int selectedMethodIndex: rawMethodModel.currentIndex
    readonly property string selectedMethodValue: {
        var _dep = rawMethodModel.currentIndex
        return rawMethodModel.currentValue ? String(rawMethodModel.currentValue) : ""
    }
    readonly property int selectedLensBrandIndex: lensBrandModel.currentIndex
    readonly property string selectedLensBrandValue: {
        var _dep = lensBrandModel.currentIndex
        return lensBrandModel.currentValue ? String(lensBrandModel.currentValue) : ""
    }
    readonly property int selectedLensModelIndex: lensModelModel.currentIndex
    readonly property string selectedLensModelValue: {
        var _dep = lensModelModel.currentIndex
        return lensModelModel.currentValue ? String(lensModelModel.currentValue) : ""
    }

    EditorLensCatalogModel {
        id: lensCatalog
        objectName: "rawLensCatalog"
    }

    function setEnumValue(model, value, fallbackIndex) {
        if (!model)
            return
        var index = fallbackIndex === undefined ? 0 : fallbackIndex
        for (var i = 0; i < model.entries.length; ++i) {
            if (String(model.entries[i].value) === String(value)) {
                index = i
                break
            }
        }
        model.currentIndex = index
    }

    function buildRawParams() {
        return parameterCatalog.modelParamsJson("raw_decode", {
            method: String(rawMethodModel.currentValue || "default"),
            highlights_reconstruct: Boolean(rawHighlightsModel.value)
        })
    }

    function buildLensEntries(values) {
        var result = [{ value: "", label: qsTr("Auto (metadata)") }]
        for (var i = 0; i < values.length; ++i) {
            result.push({ value: String(values[i].value), label: String(values[i].label) })
        }
        return result
    }

    function buildLensModelEntries(values) {
        var result = []
        for (var i = 0; i < values.length; ++i) {
            result.push({ value: String(values[i].value), label: String(values[i].label) })
        }
        return result
    }

    function refreshLensBrandEntries() {
        root.lensBrandEntries = root.buildLensEntries(lensCatalog.brands)
        lensBrandModel.entries = root.lensBrandEntries
    }

    function refreshLensModelEntries(brand, requestedModel) {
        const catalogValues = lensCatalog.modelsForBrand(brand)
        var entries = brand && brand.length > 0
                      ? root.buildLensModelEntries(catalogValues)
                      : root.buildLensEntries([])
        if (requestedModel && requestedModel.length > 0) {
            var found = false
            for (var i = 0; i < entries.length; ++i) {
                if (entries[i].value === requestedModel) {
                    found = true
                    break
                }
            }
            if (!found)
                entries.push({ value: requestedModel, label: requestedModel })
        }
        root.lensModelEntries = entries
        lensModelModel.entries = entries
        root.setEnumValue(lensModelModel, requestedModel, 0)
    }

    // The catalog keeps the lens model empty while the maker is empty (Auto).
    function buildLensParams() {
        return parameterCatalog.modelParamsJson("lens_calib", {
            enabled: Boolean(lensEnabledModel.value),
            lens_maker: String(lensBrandModel.currentValue || ""),
            lens_model: String(lensModelModel.currentValue || "")
        })
    }

    function submitLens(settled) {
        if (!root.editorSession || typeof root.editorSession.submitPatch !== "function")
            return false
        return root.editorSession.submitPatch("lens_calib", root.buildLensParams(), settled)
    }

    // Programmatic maker/model write without submitting. The enable-toggle
    // path uses this inside onValueChanged: commitValue emits valueChanged
    // before its own settled submit, so updating the models here lets that
    // submit carry the detected pair without a duplicate commit.
    function applyLensEntry(brand, value) {
        root.setEnumValue(lensBrandModel, brand, 0)
        root.refreshLensModelEntries(brand, value)
        root.setEnumValue(lensModelModel, value, 0)
    }

    // applyLensEntry + one settled submit. Snapshot restore must keep using
    // loadLensSnapshot instead — this is the user-edit path.
    function submitLensEntry(brand, value) {
        root.applyLensEntry(brand, value)
        root.submitLens(true)
    }

    // User pick from the picker list: selecting an entry is a manual choice,
    // so the auto-recognition box unchecks (spec).
    function applyLensPick(brand, value) {
        root.lensAutoDetect = false
        root.submitLensEntry(brand, value)
        lensPicker.expanded = false
    }

    // Derive the auto-recognition checkbox from the current params and the
    // detection result. Detection failure forces unchecked (disabled state).
    function syncLensAutoDetect() {
        if (!lensPicker.detectionAvailable) {
            root.lensAutoDetect = false
            return
        }
        const maker = String(lensBrandModel.currentValue || "")
        const model = String(lensModelModel.currentValue || "")
        const detected = lensPicker.detectedEntry
        root.lensAutoDetect = maker.length === 0
                || (detected && maker === detected.brand && model === detected.value)
    }

    function resetLensModels() {
        lensEnabledModel.value = lensEnabledModel.defaultValue
        root.setEnumValue(lensBrandModel, "", 0)
        root.refreshLensModelEntries("", "")
        root.syncLensAutoDetect()
    }

    function resetLens() {
        root.restoring = true
        root.resetLensModels()
        root.restoring = false
        root.submitLens(true)
    }

    function wireLensEnabled() {
        const enabled = root.controlsEnabled
        lensEnabledModel.enabled = enabled
        lensBrandModel.enabled = enabled
        lensModelModel.enabled = enabled && lensBrandModel.currentValue.length > 0
                                 && lensModelModel.entries.length > 0
    }

    function loadLensSnapshot(snapshot) {
        const raw = snapshot ? snapshot["lens_calib"] : undefined
        root.restoring = true
        if (!raw) {
            root.resetLensModels()
            root.restoring = false
            root.wireLensEnabled()
            return
        }
        const entry = parameterCatalog.uiValue("lens_calib", raw)
        lensEnabledModel.value = entry.enabled !== undefined
                                 ? Boolean(entry.enabled) : lensEnabledModel.defaultValue
        const brand = entry.lens_maker !== undefined ? String(entry.lens_maker) : ""
        const model = entry.lens_model !== undefined ? String(entry.lens_model) : ""
        if (brand.length > 0) {
            var brandKnown = false
            for (var brandIndex = 0; brandIndex < lensBrandModel.entries.length; ++brandIndex) {
                if (String(lensBrandModel.entries[brandIndex].value) === brand) {
                    brandKnown = true
                    break
                }
            }
            if (!brandKnown) {
                var entries = lensBrandModel.entries.slice(0)
                entries.push({ value: brand, label: brand })
                root.lensBrandEntries = entries
                lensBrandModel.entries = entries
            }
        }
        root.setEnumValue(lensBrandModel, brand, 0)
        root.refreshLensModelEntries(brand, model)
        root.syncLensAutoDetect()
        root.restoring = false
        root.wireLensEnabled()
    }

    function loadFromSnapshot(snapshot) {
        root.restoring = true
        const rawEntry = root.catalogUiValue("raw_decode",
                                             snapshot ? snapshot["raw_decode"] : undefined)
        root.documentMethod = String(rawEntry.method)
        root.setEnumValue(rawMethodModel, root.documentMethod, rawMethodModel.defaultIndex)
        // The catalog value has no AI Denoise key; it is read from the projection.
        const rawWrapper = snapshot ? snapshot["raw_decode"] : undefined
        const rawObject = rawWrapper && rawWrapper["raw"] !== undefined ? rawWrapper["raw"] : rawWrapper
        root.aiDenoiseOn = Boolean(rawObject && rawObject.ai_denoise)
        // A toggle of the switch ends its binding; the snapshot is the switch state.
        aiDenoiseSwitch.checked = root.aiDenoiseOn
        rawHighlightsModel.value = rawEntry.highlights_reconstruct !== undefined
                ? Boolean(rawEntry.highlights_reconstruct) : rawHighlightsModel.defaultValue
        cameraProfileSection.loadFromSnapshot(snapshot)
        if (typeof whiteBalanceSection.loadFromSnapshot === "function")
            whiteBalanceSection.loadFromSnapshot(snapshot)
        if (!root.lensBrandEntries.length)
            root.refreshLensBrandEntries()
        root.loadLensSnapshot(snapshot)
        var inputWrapper = snapshot ? snapshot["input_profile"] : undefined
        var inputEntry = inputWrapper && inputWrapper["input"] !== undefined
                ? inputWrapper["input"] : inputWrapper
        root.rasterInput = Boolean(inputEntry && inputEntry.raster)
        root.inputInfo = inputEntry ? inputEntry : ({})
        root.setEnumValue(inputProfileModel,
                          inputEntry && inputEntry.profile_override !== undefined
                          ? String(inputEntry.profile_override) : "auto",
                          inputProfileModel.defaultIndex)
        root.restoring = false
    }

    Flickable {
        id: rawScroll
        objectName: "editorRawDecodePanelScroll"
        anchors.fill: parent
        contentWidth: width
        contentHeight: rawColumn.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        pressDelay: 0

        property int inputLockCount: 0
        function beginInputLock() {
            if (inputLockCount === 0)
                interactive = false
            inputLockCount += 1
        }
        function endInputLock() {
            if (inputLockCount > 0)
                inputLockCount -= 1
            if (inputLockCount <= 0) {
                inputLockCount = 0
                interactive = true
            }
        }

        WheelHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            grabPermissions: PointerHandler.CanTakeOverFromItems
                             | PointerHandler.CanTakeOverFromHandlersOfDifferentType
                             | PointerHandler.ApprovesTakeOverByAnything
            onWheel: function (event) {
                var step = event.pixelDelta.y !== 0
                           ? event.pixelDelta.y
                           : event.angleDelta.y / 120 * 48
                var maxY = Math.max(0, rawScroll.contentHeight - rawScroll.height)
                rawScroll.contentY = Math.max(0, Math.min(maxY, rawScroll.contentY - step))
                event.accepted = true
            }
        }

        ColumnLayout {
            id: rawColumn
            width: rawScroll.width
            spacing: appTheme.spaceSm

            Label {
                objectName: "rawDecodeTitle"
                Layout.fillWidth: true
                text: root.rasterInput ? qsTr("Input") : qsTr("RAW Decode")
                color: root.colText
                font.pixelSize: appTheme.fontSizeTitle
                font.weight: appTheme.fontWeightHeading
            }

            CollapsibleSection {
                id: inputColorSection
                objectName: "editorAdjustmentGroupShell_raw_input"
                Layout.fillWidth: true
                visible: root.rasterInput
                title: qsTr("Input Color")
                expanded: true
                controlsEnabled: root.controlsEnabled
                surfaceColor: root.colCardSurface
                disabledSurfaceColor: root.colCardSurface
                borderColor: root.colCardBorder
                textColor: root.colText
                mutedColor: root.colMuted
                hoverColor: root.colHover
                accentColor: root.colAccent
                bodyContentHeight: inputBody.implicitHeight + appTheme.spaceSm

                ColumnLayout {
                    id: inputBody
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: appTheme.spaceXs
                    spacing: appTheme.spaceSm

                    Label {
                        objectName: "rawInputColorLabel"
                        Layout.fillWidth: true
                        text: root.inputColorText(root.inputInfo)
                        color: root.colText
                        wrapMode: Text.WordWrap
                        font.pixelSize: appTheme.fontSizeBody
                    }

                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Input Profile")
                        color: root.colMuted
                        font.pixelSize: appTheme.fontSizeCaption
                        font.weight: appTheme.fontWeightStrong
                    }

                    AdjustmentCombo {
                        objectName: "rawInputProfileCombo"
                        Layout.fillWidth: true
                        model: inputProfileModel
                    }
                }
            }

            EditorCameraProfileSection {
                id: cameraProfileSection
                visible: !root.rasterInput
                Layout.fillWidth: true
                theme: root.theme
                editorSession: root.editorSession
                controlsEnabled: root.controlsEnabled
            }

            EditorWhiteBalanceSection {
                id: whiteBalanceSection
                visible: !root.rasterInput
                Layout.fillWidth: true
                theme: root.theme
                editorSession: root.editorSession
                flickable: rawScroll
                controlsEnabled: root.controlsEnabled
            }

            CollapsibleSection {
                id: lensSection
                objectName: "editorAdjustmentGroupShell_raw_lens"
                Layout.fillWidth: true
                title: qsTr("Lens Calibration")
                expanded: true
                controlsEnabled: root.controlsEnabled
                surfaceColor: root.colCardSurface
                disabledSurfaceColor: root.colCardSurface
                borderColor: root.colCardBorder
                textColor: root.colText
                mutedColor: root.colMuted
                hoverColor: root.colHover
                accentColor: root.colAccent
                bodyContentHeight: lensControls.implicitHeight + appTheme.spaceSm

                ColumnLayout {
                    id: lensControls
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: appTheme.spaceXs
                    spacing: appTheme.spaceSm

                    AdjustmentToggle {
                        objectName: "rawLensEnabledToggle"
                        Layout.fillWidth: true
                        model: lensEnabledModel
                    }
                    ThemeCheckBox {
                        objectName: "rawLensAutoDetectCheck"
                        Layout.fillWidth: true
                        enabled: root.controlsEnabled && lensPicker.detectionAvailable
                        checked: root.lensAutoDetect
                        text: lensPicker.detectionAvailable
                              ? qsTr("Auto-detect lens")
                              : qsTr("Manual selection required")
                        onToggled: function(checked) {
                            root.lensAutoDetect = checked
                            if (checked && lensPicker.detectedEntry) {
                                lensPicker.revealDetected()
                                root.submitLensEntry(lensPicker.detectedEntry.brand,
                                                     lensPicker.detectedEntry.value)
                            }
                        }
                    }
                    LensCatalogPicker {
                        id: lensPicker
                        objectName: "rawLensCatalogPicker"
                        Layout.fillWidth: true
                        enabled: root.controlsEnabled
                        controlsEnabled: root.controlsEnabled
                        catalog: lensCatalog
                        autoLensMake: root.autoLensMake
                        autoLensModel: root.autoLensModel
                        selectedBrand: root.selectedLensBrandValue
                        selectedValue: root.selectedLensModelValue
                        autoEngaged: root.lensAutoDetect
                        onLensPicked: function(brand, value) {
                            root.applyLensPick(brand, value)
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        // Only surfaces the catalog-unavailable state; the
                        // "N brands available" count is redundant noise.
                        visible: !lensCatalog.brands || lensCatalog.brands.length === 0
                        text: lensCatalog.statusText
                        color: root.colMuted
                        font.pixelSize: appTheme.fontSizeCaption
                        wrapMode: Text.WordWrap
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: appTheme.spaceSm
                        Item { Layout.fillWidth: true }
                        IconActionButton {
                            objectName: "rawLensResetButton"
                            compact: true
                            enabled: root.controlsEnabled
                            iconSrc: "qrc:/panel_icons/reset.svg"
                            actionName: qsTr("Reset lens calibration")
                            onClicked: root.resetLens()
                        }
                    }
                }
            }

            CollapsibleSection {
                id: rawSection
                objectName: "editorAdjustmentGroupShell_raw_decode"
                Layout.fillWidth: true
                visible: !root.rasterInput
                title: qsTr("RAW Decode")
                expanded: true
                controlsEnabled: root.controlsEnabled
                surfaceColor: root.colCardSurface
                disabledSurfaceColor: root.colCardSurface
                borderColor: root.colCardBorder
                textColor: root.colText
                mutedColor: root.colMuted
                hoverColor: root.colHover
                accentColor: root.colAccent
                bodyContentHeight: rawBody.implicitHeight + appTheme.spaceSm

                ColumnLayout {
                    id: rawBody
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: appTheme.spaceXs
                    spacing: appTheme.spaceSm

                    Item {
                        id: aiDenoiseRow
                        objectName: "rawAiDenoiseRow"
                        Layout.fillWidth: true
                        visible: root.aiDenoiseAvailable
                        implicitHeight: aiDenoiseRowLayout.implicitHeight

                        HoverHandler {
                            id: aiDenoiseHover
                        }
                        ToolTip.visible: aiDenoiseHover.hovered && !root.aiDenoiseSupported
                        ToolTip.delay: 300
                        ToolTip.text: root.aiDenoiseSensor === "xtrans"
                                      ? qsTr("Not supported for X-Trans sensors")
                                      : qsTr("Not supported for this sensor")

                        RowLayout {
                            id: aiDenoiseRowLayout
                            anchors.fill: parent
                            spacing: appTheme.spaceSm

                            Label {
                                Layout.fillWidth: true
                                text: qsTr("AI Denoise")
                                color: root.colText
                                opacity: aiDenoiseSwitch.enabled ? 1.0 : 0.45
                                font.pixelSize: appTheme.fontSizeBody
                            }

                            Switch {
                                id: aiDenoiseSwitch
                                objectName: "rawAiDenoiseSwitch"
                                // Off for a photo that is not Bayer unless the switch is already
                                // on (a paste can set it): then it can still be turned off.
                                enabled: root.controlsEnabled
                                         && (root.aiDenoiseSupported || root.aiDenoiseOn)
                                checked: root.aiDenoiseOn
                                activeFocusOnTab: true
                                Accessible.role: Accessible.CheckBox
                                Accessible.name: qsTr("AI Denoise")
                                onToggled: root.setAiDenoise(aiDenoiseSwitch.checked)
                            }
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Method")
                        color: root.colMuted
                        font.pixelSize: appTheme.fontSizeCaption
                        font.weight: appTheme.fontWeightStrong
                    }

                    SegmentedCardSwitcher {
                        objectName: "rawAiDenoiseMethodControl"
                        Layout.fillWidth: true
                        visible: root.aiDenoiseOn
                        entries: root.aiDenoiseMethodEntries
                        currentIndex: 0
                        currentValue: "ai_denoise"
                        enabled: false
                        trackColor: root.colBase
                        trackBorderColor: root.colCardBorder
                        textColor: root.colText
                        hoverColor: root.colHover
                    }

                    SegmentedCardSwitcher {
                        objectName: "rawDemosaicMethodControl"
                        Layout.fillWidth: true
                        visible: !root.aiDenoiseOn
                        entries: rawMethodModel.entries
                        currentIndex: root.selectedMethodIndex
                        currentValue: root.selectedMethodValue
                        enabled: root.controlsEnabled
                        trackColor: root.colBase
                        trackBorderColor: root.colCardBorder
                        textColor: root.colText
                        hoverColor: root.colHover
                        onSelected: function(index, value) {
                            rawMethodModel.selectIndex(index)
                            root.documentMethod = String(rawMethodModel.currentValue)
                        }
                    }

                    AdjustmentToggle {
                        objectName: "rawHighlightsControl"
                        model: rawHighlightsModel
                    }
                }
            }
        }
    }

    EditorAdjustmentEnumModel {
        id: rawMethodModel
        objectName: "rawDemosaicMethodModel"
        fieldKey: "raw_decode"
        label: qsTr("Method")
        entries: root.rawMethodEntries
        defaultIndex: 0
        enabled: root.controlsEnabled
        submitter: root.editorSession
        paramsBuilder: root.buildRawParams
    }

    EditorAdjustmentToggleModel {
        id: rawHighlightsModel
        objectName: "rawHighlightsModel"
        fieldKey: "raw_decode"
        label: qsTr("Enable Highlight Reconstruction")
        defaultValue: Boolean(root.rawDefaults.highlights_reconstruct)
        value: Boolean(root.rawDefaults.highlights_reconstruct)
        enabled: root.controlsEnabled
        submitter: root.editorSession
        paramsBuilder: root.buildRawParams
    }

    EditorAdjustmentEnumModel {
        id: inputProfileModel
        objectName: "rawInputProfileModel"
        fieldKey: "input_profile"
        label: qsTr("Input Profile")
        entries: root.inputProfileEntries
        defaultIndex: 0
        enabled: root.controlsEnabled && root.rasterInput
        submitter: root.editorSession
        paramsBuilder: function (value) { return root.buildInputProfileParams() }
    }

    EditorAdjustmentToggleModel {
        id: lensEnabledModel
        objectName: "rawLensEnabledModel"
        fieldKey: "lens_calib"
        label: qsTr("Enable Lens Calibration")
        defaultValue: Boolean(root.lensDefaults.enabled)
        value: Boolean(root.lensDefaults.enabled)
        submitter: root.editorSession
        paramsBuilder: function (value) { return root.buildLensParams() }
    }
    EditorAdjustmentEnumModel {
        id: lensBrandModel
        objectName: "rawLensBrandModel"
        fieldKey: "lens_calib"
        label: qsTr("Lens Brand")
        entries: root.lensBrandEntries
        submitter: root.editorSession
        paramsBuilder: function (value) { return root.buildLensParams() }
    }
    EditorAdjustmentEnumModel {
        id: lensModelModel
        objectName: "rawLensModelModel"
        fieldKey: "lens_calib"
        label: qsTr("Lens Model")
        entries: root.lensModelEntries
        submitter: root.editorSession
        paramsBuilder: function (value) { return root.buildLensParams() }
    }

    Connections {
        target: lensEnabledModel
        function onValueChanged() {
            root.wireLensEnabled()
            // User-driven enable while auto-recognition is engaged writes the
            // detected pair into the models; the toggle's own settled submit
            // (paramsBuilder runs after valueChanged) then carries it — no
            // duplicate patch needed.
            if (!root.restoring && lensEnabledModel.value && root.lensAutoDetect
                    && lensPicker.detectionAvailable) {
                const detected = lensPicker.detectedEntry
                if (String(lensBrandModel.currentValue || "") !== detected.brand
                        || String(lensModelModel.currentValue || "") !== detected.value)
                    root.applyLensEntry(detected.brand, detected.value)
            }
        }
    }
    Connections {
        target: lensBrandModel
        function onCurrentIndexChanged() {
            const requested = root.restoring ? lensModelModel.currentValue : ""
            root.refreshLensModelEntries(lensBrandModel.currentValue, requested)
            root.wireLensEnabled()
        }
    }
    Connections {
        target: lensPicker
        function onDetectionAvailableChanged() {
            // Image switches / EXIF updates re-derive the box: detection loss
            // unchecks it; detection arriving re-checks it when params are
            // empty or already equal the detected pair.
            root.syncLensAutoDetect()
        }
    }

    onControlsEnabledChanged: root.wireLensEnabled()

    onEditorSessionChanged: {
        root.loadFromSnapshot(root.editorSession ? root.editorSession.adjustmentSnapshot : null)
    }

    Component.onCompleted: {
        root.refreshLensBrandEntries()
        root.refreshLensModelEntries("", "")
        root.wireLensEnabled()
        root.loadFromSnapshot(root.editorSession ? root.editorSession.adjustmentSnapshot : null)
    }
}
