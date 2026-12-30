import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs
import "../components"
import VideoEditor 1.0
import "../components/PictureEffects.js" as PE

// Per-clip ordered effect stack: enable toggle, reorder, delete, and
// live parameter sliders. Reordering/enabling/deleting are instant
// (wrapped in a single undoable edit each) - only numeric parameter
// drags use the gesture idiom (EffectParamSlider.qml), since those are
// the only ones that fire many times per interaction.
Rectangle {
    id: root

    SplitView.minimumWidth: 260
    SplitView.preferredWidth: 580
    color: palette.window
    border.color: "#1d1d1d"
    border.width: 1

    property string selectedClipId: ""
    property var timelinePanel: null
    property var timelineEngine: null

    // "type.param" -> {from, to} slider range. Params not listed here
    // (string paths - lut-file, location) get a text field instead.
    // Single source of truth: src/core/edit/EffectParamInfo.cpp (shared
    // with the MCP tools' list_effect_types / set_keyframes).
    readonly property var paramRanges: Edit.effectParamRanges()

    readonly property var effectNames: ({
        colorbalance: "Color Balance",
        gamma: "Gamma",
        lut3d: "3D LUT (GPU)",
        imageoverlay: "Image Overlay",
        colorkey: "Chroma Key: Advanced (Colour Selection)",
        transform: "Position and Zoom",
        fade: "Fade from/to Black",
        brightness: "Brightness",
        contrast: "Contrast",
        volume: "Volume",
        cleanvoice: "Clean Voice",
        curves: "Curves",
        blur: "Blur", mosaic: "Mosaic", sharpen: "Sharpen", glow: "Glow", vignette: "Vignette", grain: "Film Grain",
        crop: "Crop", flip: "Flip", rotate: "Rotate"
    })

    // Params that must never be driven by a keyframe control source,
    // even though they're plain numbers like any other param (fade.in/out
    // are durations anchored to the clip's start/end; colorkey's
    // "enum-as-float" mode selectors) - EffectParamInfo.cpp.
    readonly property var nonAnimatable: Edit.nonAnimatableParams()

    // Per-param "is its keyframe editor expanded" state, keyed by
    // "effectId:paramName" and kept on the PANEL (not the Repeater
    // delegate) so it survives the delegate recreation every effects
    // edit causes (currentEffects() returns a fresh array each time,
    // so `model:` below always rebuilds) - otherwise committing a
    // keyframe drag would collapse its own editor.
    property var expandedParams: ({})
    property int expandedRevision: 0
    function isParamExpanded(key) { return !!root.expandedParams[key] }
    function toggleParamExpanded(key) {
        root.expandedParams[key] = !root.isParamExpanded(key)
        root.expandedRevision++
    }
    function expandParam(key) {
        root.expandedParams[key] = true
        root.expandedRevision++
    }

    // Same "survive delegate recreation" reasoning as expandedParams
    // above, for EffectCurveEditor's selected R/G/B/master channel -
    // every point add/move/delete commits through setClipEffects(),
    // which rebuilds this Repeater, which would otherwise reset the
    // editor's local activeChannel back to its "m" default on every
    // single edit (reported: switching to R, editing a point, snapping
    // back to RGB on release).
    property var curveActiveChannel: ({})
    property int curveChannelRevision: 0
    function getCurveActiveChannel(key) { return root.curveActiveChannel[key] || "m" }
    function setCurveActiveChannel(key, channel) {
        root.curveActiveChannel[key] = channel
        root.curveChannelRevision++
    }

    // "Fit to frame" row of the transform effect: its controls start from the
    // project default each time another clip is selected.
    property string fitScaling: "fit"
    property string fitAnchorH: "center"
    property string fitAnchorV: "center"
    function resetFitControls() {
        if (!timelinePanel) return
        var d = timelinePanel.fitDefaults()
        fitScaling = d.scaling; fitAnchorH = d.ah; fitAnchorV = d.av
    }
    onSelectedClipIdChanged: resetFitControls()
    onTimelinePanelChanged: resetFitControls()

    // Overwrites the clip's static position/size with the chosen fit. One
    // undo step (writeEffects). Returns false when it cannot apply.
    function applyFit(effectIndex) {
        var cv = timelinePanel ? timelinePanel.projectCanvasSize() : null
        var src = timelinePanel ? timelinePanel.clipSourceSize(root.selectedClipId) : null
        if (!cv || !src) return false
        var r = timelinePanel.computeFitRect(src.w, src.h, cv.w, cv.h, fitScaling, fitAnchorH, fitAnchorV)
        var effects = currentEffects()
        var p = effects[effectIndex].params
        p.fposx = r.fposx; p.fposy = r.fposy; p.fwidth = r.fwidth; p.fheight = r.fheight
        writeEffects(effects, "Fit to frame")
        return true
    }

    // Reset Position and Zoom: the project's default fit (Project Settings), static values (any
    // position / size keyframes dropped). One undo step.
    function resetTransform(effectIndex) {
        if (!timelinePanel) return false
        var d = timelinePanel.fitDefaults()
        fitScaling = d.scaling; fitAnchorH = d.ah; fitAnchorV = d.av
        var cv = timelinePanel.projectCanvasSize()
        var src = timelinePanel.clipSourceSize(root.selectedClipId)
        if (!cv || !src) return false
        var r = timelinePanel.computeFitRect(src.w, src.h, cv.w, cv.h, d.scaling, d.ah, d.av)
        var effects = currentEffects()
        var p = effects[effectIndex].params
        p.fposx = r.fposx; p.fposy = r.fposy; p.fwidth = r.fwidth; p.fheight = r.fheight
        writeEffects(effects, "Reset Position and Zoom")
        return true
    }

    // The effect presets (EffectBrowserPanel.categories): a param's DEFAULT is what a freshly
    // added effect starts with. Double-click on a slider resets to it.
    property var effectCatalog: null
    // Position and Zoom: the default is the project's default fit (like Reset Position and Zoom).
    // Returns { has, value }.
    function paramDefault(type, name) {
        var none = { has: false, value: 0 }
        if (!root.effectCatalog) return none
        if (type === "transform") {
            if (!timelinePanel || root.selectedClipId === "") return none
            var d = timelinePanel.fitDefaults()
            var cv = timelinePanel.projectCanvasSize()
            var src = timelinePanel.clipSourceSize(root.selectedClipId)
            if (!cv || !src) return none
            var r = timelinePanel.computeFitRect(src.w, src.h, cv.w, cv.h, d.scaling, d.ah, d.av)
            return r && typeof r[name] === "number" ? { has: true, value: r[name] } : none
        }
        for (var c = 0; c < root.effectCatalog.length; c++) {
            var items = root.effectCatalog[c].items || []
            for (var i = 0; i < items.length; i++)
                if (items[i].type === type && items[i].params && typeof items[i].params[name] === "number")
                    return { has: true, value: items[i].params[name] }
        }
        return none
    }

    readonly property var clipboard: timelinePanel ? timelinePanel.clipboard : null

    // the lock that keeps the selected clip's effects from being edited, or ""
    readonly property string lockedTrack: timelinePanel && timelinePanel.lockedClipIds.has(selectedClipId)
                                          ? timelinePanel.lockedTrackOfClip(selectedClipId) : ""

    function currentEffects() {
        if (!timelinePanel || root.selectedClipId === "") return []
        return timelinePanel.clipEffects(root.selectedClipId)
    }

    // How a parameter is called on the screen, where its own name says little.
    readonly property var paramLabels: ({ transform: { fposx: "Position X", fposy: "Position Y", fwidth: "Width", fheight: "Height" },
                                          fade: { "in": "Fade in (s)", out: "Fade out (s)" }, cleanvoice: { strength: "Strength" } })
    function paramLabel(type, name) { return (paramLabels[type] || {})[name] || PE.label(type, name) || name }

    function writeEffects(effects, label) {
        timelinePanel.beginUndoableEdit()
        timelinePanel.setClipEffects(root.selectedClipId, effects, true)
        timelinePanel.commitUndoableEdit(label)
    }

    function toggleEnabled(index) {
        var effects = currentEffects()
        effects[index].enabled = !effects[index].enabled
        writeEffects(effects, "Toggle effect")
    }

    function removeEffect(index) {
        var effects = currentEffects()
        var name = root.effectNames[effects[index].type] || effects[index].type
        effects.splice(index, 1)
        writeEffects(effects, "Remove " + name)
    }

    function moveEffect(index, delta) {
        var effects = currentEffects()
        var j = index + delta
        if (j < 0 || j >= effects.length) return
        var tmp = effects[index]
        effects[index] = effects[j]
        effects[j] = tmp
        writeEffects(effects, "Reorder effects")
    }

    FileDialog {
        id: pathPickerDialog
        property int targetEffectIndex: -1
        property string targetParam: ""
        onAccepted: {
            var effects = root.currentEffects()
            effects[targetEffectIndex].params[targetParam] = selectedFile.toString().replace("file://", "")
            root.writeEffects(effects, "Set " + targetParam)
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 5
        spacing: 5

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 30
            color: "#3d3d3d"
            Text {
                anchors.centerIn: parent
                text: "Effect Stack"
                color: "white"
                font.pixelSize: 13
                font.bold: true
            }
        }

        Text {
            Layout.fillWidth: true
            visible: root.selectedClipId === ""
            text: "Select a clip to see its effects."
            color: "#888888"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        // with nothing selected the list is hidden: this takes the free height so the header stays at the top
        Item {
            objectName: "effectStackFiller"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.selectedClipId === ""
        }

        Text {
            objectName: "effectStackLocked"
            Layout.fillWidth: true
            visible: root.lockedTrack !== ""
            text: "Track " + root.lockedTrack + " is locked."
            color: "#e0a040"
            font.pixelSize: 11
        }

        ListView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.selectedClipId !== ""
            clip: true
            spacing: 6
            // Re-reads on every relevant model/selection change - the
            // effect stack is small (a handful of entries per clip), so
            // re-deriving the whole array is simpler and safer than
            // trying to keep an incremental ListModel in sync with the
            // JSON string stored on the clip row.
            //
            // The `root.timelinePanel.effectsRevision,` is a deliberate
            // forced dependency, not dead code: currentEffects() reads
            // the clip's effects through ListModel.get(), which QML's
            // binding tracker can't see into, so without reading this
            // counter the binding would never re-evaluate after the
            // first setClipEffects() call.
            //
            // Scroll position: assigning a new array rebuilds the delegates
            // and resets contentY. effectsRebuild() saves contentY first and
            // restores it (clamped) right after the synchronous relayout; it
            // only goes back to the top when the selected clip changed.
            id: effectList
            property string shownClipId: ""
            property int rev: root.timelinePanel ? root.timelinePanel.effectsRevision : 0
            function effectsRebuild() {
                var keep = (shownClipId === root.selectedClipId)
                var y = effectList.contentY
                shownClipId = root.selectedClipId
                effectList.model = root.currentEffects()
                effectList.forceLayout()
                if (keep) {
                    var maxY = Math.max(0, effectList.contentHeight - effectList.height)
                    effectList.contentY = Math.min(y, maxY)
                } else {
                    effectList.positionViewAtBeginning()
                }
            }
            onRevChanged: effectsRebuild()
            Connections {
                target: root
                function onSelectedClipIdChanged() { effectList.effectsRebuild() }
            }
            Component.onCompleted: effectsRebuild()
            ScrollBar.vertical: ScrollBar {
                id: effVBar
                policy: ScrollBar.AlwaysOn
                width: 12
                contentItem: Rectangle {
                    implicitWidth: 12
                    radius: 4
                    color: effVBar.pressed ? "#9aa0a6" : "#6b7075"
                }
                background: Rectangle { color: "#1c1f22" }
            }

            delegate: Rectangle {
                id: effectDelegate
                // Captured once, outside any nested Repeater scope, so
                // the inner param-list Repeater below (which has its own
                // `index`/`modelData` for the param name string) never
                // shadows the effect's own index/data.
                property int effectIndex: index
                property var effectData: modelData

                width: ListView.view.width - 16
                height: headerRow.height + paramsCol.height + 10
                color: "#2d2d2d"
                radius: 3
                readonly property bool isPicked: !!root.clipboard && root.clipboard.area !== "timeline"
                                                 && root.clipboard.area !== "bin"
                                                 && root.clipboard.stackEffectId === effectData.id
                border.color: isPicked ? "#3daee9" : "#1d1d1d"

                function pick() {
                    root.clipboard.stackEffectId = effectData.id
                    root.clipboard.area = "stack"
                }

                // A press anywhere picks the card (Copy / Cut / Paste act on
                // it) and goes on to the control underneath; right click: menu.
                MouseArea {
                    anchors.fill: parent
                    z: 100
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    onPressed: function(mouse) {
                        if (!root.clipboard) { mouse.accepted = false; return }
                        effectDelegate.pick()
                        if (mouse.button === Qt.RightButton) effectMenu.popup()
                        else mouse.accepted = false
                    }
                }
                Menu {
                    id: effectMenu
                    objectName: "effectCardMenu"
                    width: 200
                    function keyed(label, id) {
                        var t = Backend.shortcuts.revision >= 0 ? Backend.shortcuts.displayText(id) : ""
                        return t ? label + "\t" + t : label
                    }
                    MenuItem {
                        objectName: "effectCopy"
                        text: effectMenu.keyed("Copy", "copy")
                        onTriggered: { effectDelegate.pick(); root.clipboard.copyEffect(false) }
                    }
                    MenuItem {
                        objectName: "effectCut"
                        text: effectMenu.keyed("Cut", "cut")
                        enabled: root.lockedTrack === ""
                        onTriggered: { effectDelegate.pick(); root.clipboard.copyEffect(true) }
                    }
                    MenuItem {
                        objectName: "effectPaste"
                        text: effectMenu.keyed("Paste", "paste")
                        enabled: root.lockedTrack === "" && !!root.clipboard && !!root.clipboard.content
                                 && root.clipboard.content.kind === "effect"
                        onTriggered: root.clipboard.pasteEffect()
                    }
                }

                ColumnLayout {
                    id: contentCol
                    enabled: root.lockedTrack === ""
                    opacity: enabled ? 1.0 : 0.55
                    anchors.fill: parent
                    anchors.margins: 5
                    spacing: 4

                    RowLayout {
                        id: headerRow
                        Layout.fillWidth: true
                        spacing: 4

                        CheckBox {
                            checked: effectDelegate.effectData.enabled
                            onToggled: root.toggleEnabled(effectDelegate.effectIndex)
                        }
                        Text {
                            Layout.fillWidth: true
                            text: root.effectNames[effectDelegate.effectData.type] || effectDelegate.effectData.type
                            color: effectDelegate.effectData.enabled ? "white" : "#888888"
                            font.pixelSize: 12
                            font.bold: true
                        }
                        ToolButton {
                            objectName: "transformResetBtn"
                            visible: effectDelegate.effectData.type === "transform"
                            implicitWidth: 24; implicitHeight: 24
                            icon.source: "qrc:/icons/edit-reset.svg"
                            icon.color: enabled ? "#eff0f1" : "#6d6f73"
                            icon.width: 16; icon.height: 16
                            display: AbstractButton.IconOnly
                            enabled: !!root.timelinePanel && !!root.timelinePanel.projectCanvasSize()
                                     && !!root.timelinePanel.clipSourceSize(root.selectedClipId)
                            ToolTip.visible: hovered; ToolTip.delay: 500
                            ToolTip.text: "Reset Position and Zoom (the project's default fit, keyframes removed)"
                            onClicked: root.resetTransform(effectDelegate.effectIndex)
                        }
                        Item { visible: effectDelegate.effectData.type === "transform"; implicitWidth: 10; implicitHeight: 1 }
                        Button {
                            text: "▲"
                            implicitWidth: 24; implicitHeight: 24
                            enabled: effectDelegate.effectIndex > 0
                            onClicked: root.moveEffect(effectDelegate.effectIndex, -1)
                        }
                        Button {
                            text: "▼"
                            implicitWidth: 24; implicitHeight: 24
                            enabled: effectDelegate.effectIndex < root.currentEffects().length - 1
                            onClicked: root.moveEffect(effectDelegate.effectIndex, 1)
                        }
                        Button {
                            text: "✕"
                            implicitWidth: 24; implicitHeight: 24
                            onClicked: root.removeEffect(effectDelegate.effectIndex)
                        }
                    }

                    ColumnLayout {
                        id: paramsCol
                        Layout.fillWidth: true
                        spacing: 2

                        // Clean Voice: how far its sound is
                        RowLayout {
                            id: voiceRow
                            objectName: "cleanVoiceRow"
                            visible: effectDelegate.effectData.type === "cleanvoice" && voiceState !== "ready"
                            Layout.fillWidth: true
                            Layout.preferredHeight: visible ? implicitHeight : 0
                            spacing: 6
                            readonly property string file: effectDelegate.effectData.type === "cleanvoice" && root.timelinePanel ? root.timelinePanel.clipFile(root.selectedClipId) : ""
                            readonly property string voiceState: (CleanVoice.revision, file === "" ? "no-file" : CleanVoice.state(file))
                            Text {
                                objectName: "cleanVoiceText"
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                color: voiceRow.voiceState === "failed" || voiceRow.voiceState === "no-model" || voiceRow.voiceState === "no-file" ? "#f0c070" : "#cccccc"
                                font.pixelSize: 11
                                text: {
                                    switch (voiceRow.voiceState) {
                                    case "running": return "Cleaning the sound: " + Math.round(CleanVoice.progress * 100) + " %. The original is heard until then."
                                    case "waiting": return "Waiting for its turn to be cleaned. The original is heard until then."
                                    case "failed": return "The sound could not be cleaned: " + CleanVoice.why(voiceRow.file)
                                    case "no-model": return "The model for this is not downloaded yet. The original is heard."
                                    case "no-file": return "This works on recordings only: put it on the clips inside the timeline."
                                    }
                                    return effectDelegate.effectData.enabled ? "The original is heard until the sound is cleaned." : ""
                                }
                            }
                            Button {
                                objectName: "cleanVoiceButton"
                                visible: voiceRow.voiceState === "no-model" || voiceRow.voiceState === "failed"
                                text: voiceRow.voiceState === "failed" ? "Try again" : "Models..."
                                onClicked: voiceRow.voiceState === "failed" ? CleanVoice.retry(voiceRow.file) : ApplicationWindow.window.showAiModels("clean-voice")
                            }
                        }

                        // Fit to frame (transform only)
                        ColumnLayout {
                            id: fitRow
                            objectName: "fitToFrameRow"
                            visible: effectDelegate.effectData.type === "transform"
                            Layout.fillWidth: true
                            Layout.preferredHeight: visible ? implicitHeight : 0
                            spacing: 3
                            readonly property var fitCanvas: (root.timelinePanel ? root.timelinePanel.effectsRevision : 0, root.timelinePanel ? root.timelinePanel.projectCanvasSize() : null)
                            readonly property var fitSrc: (root.timelinePanel ? root.timelinePanel.effectsRevision : 0, root.timelinePanel ? root.timelinePanel.clipSourceSize(root.selectedClipId) : null)
                            readonly property bool animatedGeometry: {
                                var p = effectDelegate.effectData.params
                                var names = ["fposx", "fposy", "fwidth", "fheight"]
                                for (var i = 0; i < names.length; i++) {
                                    var v = p[names[i]]
                                    if (v !== undefined && v !== null && typeof v === "object") return true
                                }
                                return false
                            }
                            readonly property string whyDisabled: animatedGeometry
                                ? "Position and size are keyframed - remove the keyframes first, Fit to frame sets static values."
                                : (!fitSrc ? "The source size of this clip is not known (no media metadata)."
                                   : (!fitCanvas ? "The project frame size is not set yet (auto profile)." : ""))
                            Text { text: "Fit to frame"; color: "#cccccc"; font.pixelSize: 11; font.bold: true }
                            FitControls {
                                objectName: "fitControls"
                                Layout.fillWidth: true
                                showExplanation: false
                                textColor: "#dddddd"; dimColor: "#999999"
                                panelColor: "#3a3a3a"; borderColor: "#555555"
                                scaling: root.fitScaling
                                anchorH: root.fitAnchorH
                                anchorV: root.fitAnchorV
                                onScalingChanged: root.fitScaling = scaling
                                onAnchorHChanged: root.fitAnchorH = anchorH
                                onAnchorVChanged: root.fitAnchorV = anchorV
                                // applied at once (no Apply button), only on a user pick - not when the
                                // controls are reset for another clip
                                enabled: fitRow.whyDisabled === ""
                                onEdited: root.applyFit(effectDelegate.effectIndex)
                            }
                            Text {
                                visible: fitRow.whyDisabled !== ""
                                Layout.fillWidth: true
                                text: fitRow.whyDisabled
                                color: "#999999"; font.pixelSize: 10; wrapMode: Text.WordWrap
                            }
                        }

                        Repeater {
                            model: Object.keys(effectDelegate.effectData.params)
                            delegate: Item {
                                id: paramItem
                                // This Repeater's own `index`/`modelData`
                                // (the param name string) intentionally
                                // shadow the outer effect delegate's -
                                // everything about the OUTER effect is
                                // reached through effectDelegate.* instead.
                                Layout.fillWidth: true
                                implicitHeight: paramItem.isColorTarget ? (colorSwatchRow.visible ? colorSwatchRow.implicitHeight : 0)
                                              : paramItem.isCurveParam ? curveRow.implicitHeight
                                              : paramItem.isBoolParam ? boolRow.implicitHeight
                                              : paramItem.isAnimated ? animatedCol.implicitHeight
                                              : pathRow.visible ? pathRow.implicitHeight : numericRow.implicitHeight

                                readonly property string paramName: modelData
                                readonly property string paramKey: effectDelegate.effectData.type + "." + paramName
                                readonly property var range: root.paramRanges[paramKey]
                                readonly property var dflt: (root.selectedClipId, root.effectCatalog, root.paramDefault(effectDelegate.effectData.type, paramName))
                                readonly property bool isAnimatable: paramItem.range !== undefined && !root.nonAnimatable[paramKey]
                                readonly property string expandKey: effectDelegate.effectData.id + ":" + paramName
                                // Forces a dependency on expandedRevision even
                                // though it's read through a plain function call -
                                // same pattern as effectsRevision elsewhere in
                                // this file, see its comment.
                                readonly property bool expanded: (root.expandedRevision, root.isParamExpanded(expandKey))
                                // colorkey's color-to-select-r/g/b are one RGB
                                // color, not three independent scalars - picked
                                // together via a single swatch (rendered once,
                                // on -r; -g/-b render nothing here at all).
                                readonly property bool isColorTarget:
                                    effectDelegate.effectData.type === "colorkey"
                                    && (paramName === "color-to-select-r" || paramName === "color-to-select-g" || paramName === "color-to-select-b")
                                readonly property bool isColorSwatchPrimary: isColorTarget && paramName === "color-to-select-r"
                                // The GPU curves effect's control-point
                                // string - rendered as the interactive
                                // EffectCurveEditor graph below, never as
                                // a slider (it's not a range-bound
                                // number) or the path-picker row (it's
                                // not a file path either, even though it
                                // IS a string - paramItem.range stays
                                // undefined for it on purpose, same as a
                                // path param, which is why both
                                // numericRow and pathRow below must
                                // additionally exclude isCurveParam).
                                readonly property bool isCurveParam:
                                    effectDelegate.effectData.type === "curves" && paramName === "curve-points"
                                readonly property bool isBoolParam:
                                    typeof effectDelegate.effectData.params[paramName] === "boolean"
                                // An animated param (ClipEffects.cpp's
                                // {"kf":[{t,v},...]} shape, see applyAnimation())
                                // is a JS object, not a plain number - the
                                // slider below expects a number and would
                                // render broken/NaN on one, and pathRow would
                                // show it as "[object Object]" with a
                                // meaningless file-picker button. v1 has no
                                // in-app keyframe editor (see TODO.txt) so
                                // this is a read-only indicator, not yet
                                // editable here.
                                readonly property bool isAnimated: {
                                    var v = effectDelegate.effectData.params[paramName]
                                    return !!v && typeof v === "object" && v.kf !== undefined
                                }

                                RowLayout {
                                    id: numericRow
                                    visible: !paramItem.isColorTarget && !paramItem.isCurveParam && !paramItem.isBoolParam && !paramItem.isAnimated && paramItem.range !== undefined
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    spacing: 2

                                    EffectParamSlider {
                                        id: paramSlider
                                        Layout.fillWidth: true
                                        timelinePanel: root.timelinePanel
                                        timelineEngine: root.timelineEngine
                                        clipId: root.selectedClipId
                                        effectId: effectDelegate.effectData.id
                                        paramName: paramItem.paramName
                                        label: root.paramLabel(effectDelegate.effectData.type, paramItem.paramName)
                                        from: paramItem.range ? paramItem.range.from : 0
                                        to: paramItem.range ? paramItem.range.to : 1
                                        value: effectDelegate.effectData.params[paramItem.paramName]
                                        hasDefault: paramItem.dflt.has
                                        defaultValue: paramItem.dflt.value
                                    }
                                    Button {
                                        text: "◆"
                                        visible: paramItem.isAnimatable
                                        implicitWidth: 20; implicitHeight: 20
                                        ToolTip.visible: hovered
                                        ToolTip.text: "Animate with keyframes"
                                        onClicked: {
                                            // Starts a 1-point curve at the
                                            // playhead's position within this
                                            // clip (clamped into it), holding
                                            // the param's current value - the
                                            // keyframe editor opens with
                                            // something sensible to drag from
                                            // rather than an empty plot.
                                            //
                                            // Capture the expand key and mark
                                            // it expanded BEFORE writeEffects():
                                            // that call bumps effectsRevision,
                                            // which rebuilds this very Repeater
                                            // (currentEffects() returns a fresh
                                            // array each time) - effectDelegate/
                                            // paramItem below may already be a
                                            // stale, about-to-be-destroyed
                                            // instance by the time a statement
                                            // AFTER writeEffects() runs, which
                                            // was silently losing this call
                                            // entirely (reported: the editor
                                            // never auto-opened).
                                            var key = effectDelegate.effectData.id + ":" + paramItem.paramName
                                            root.expandParam(key)

                                            var effects = root.currentEffects()
                                            var clipT = root.timelinePanel ? root.timelinePanel.clipTiming(root.selectedClipId) : null
                                            var mediaT = 0
                                            if (clipT && root.timelineEngine) {
                                                mediaT = ((root.timelineEngine.position / 1000) - clipT.startTime) * clipT.speed + clipT.sourceOffset
                                                mediaT = Math.max(clipT.sourceOffset, Math.min(clipT.sourceOffset + clipT.durationSeconds * clipT.speed, mediaT))
                                            }
                                            var v = effectDelegate.effectData.params[paramItem.paramName]
                                            effects[effectDelegate.effectIndex].params[paramItem.paramName] = { kf: [{ t: mediaT, v: v }] }
                                            root.writeEffects(effects, "Animate " + paramItem.paramName)
                                        }
                                    }
                                }

                                RowLayout {
                                    id: boolRow
                                    visible: paramItem.isBoolParam
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    spacing: 6
                                    CheckBox {
                                        objectName: "effectSwitch_" + paramItem.paramName
                                        text: root.paramLabel(effectDelegate.effectData.type, paramItem.paramName)
                                        checked: !!effectDelegate.effectData.params[paramItem.paramName]
                                        onToggled: {
                                            var effects = root.currentEffects()
                                            effects[effectDelegate.effectIndex].params[paramItem.paramName] = checked
                                            root.writeEffects(effects, "Set " + paramItem.paramName)
                                        }
                                        contentItem: Text {
                                            text: parent.text; color: "#cccccc"; font.pixelSize: 11
                                            leftPadding: parent.indicator.width + 6
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                    }
                                }

                                RowLayout {
                                    id: colorSwatchRow
                                    visible: paramItem.isColorSwatchPrimary
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    spacing: 6

                                    Text { text: "color"; color: "#cccccc"; font.pixelSize: 11; Layout.preferredWidth: 70 }
                                    Rectangle {
                                        Layout.preferredWidth: 22; Layout.preferredHeight: 22
                                        radius: 3
                                        border.color: "#555"; border.width: 1
                                        // select0r's color-to-select-* are
                                        // already normalized 0-1 floats -
                                        // Qt.rgba() wants exactly that, no
                                        // /255 conversion needed (unlike the
                                        // old target-r/g/b 0-255 ints).
                                        color: Qt.rgba(
                                            effectDelegate.effectData.params["color-to-select-r"],
                                            effectDelegate.effectData.params["color-to-select-g"],
                                            effectDelegate.effectData.params["color-to-select-b"], 1)
                                        MouseArea {
                                            anchors.fill: parent
                                            onClicked: {
                                                colorPicker.selectedColor = parent.color
                                                colorPicker.open()
                                            }
                                        }
                                    }
                                    Button {
                                        text: "Pick Color..."
                                        implicitHeight: 24
                                        onClicked: {
                                            colorPicker.selectedColor = Qt.rgba(
                                                effectDelegate.effectData.params["color-to-select-r"],
                                                effectDelegate.effectData.params["color-to-select-g"],
                                                effectDelegate.effectData.params["color-to-select-b"], 1)
                                            colorPicker.open()
                                        }
                                        background: Rectangle { color: "#4a4f55"; radius: 2 }
                                        contentItem: Text { text: parent.text; color: "white"; font.pixelSize: 11; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                                    }
                                    Item { Layout.fillWidth: true }

                                    ColorDialog {
                                        id: colorPicker
                                        title: "Pick Color to Key Out"
                                        onAccepted: {
                                            var effects = root.currentEffects()
                                            effects[effectDelegate.effectIndex].params["color-to-select-r"] = selectedColor.r
                                            effects[effectDelegate.effectIndex].params["color-to-select-g"] = selectedColor.g
                                            effects[effectDelegate.effectIndex].params["color-to-select-b"] = selectedColor.b
                                            root.writeEffects(effects, "Set Colour to select")
                                        }
                                    }
                                }

                                ColumnLayout {
                                    id: animatedCol
                                    visible: paramItem.isAnimated
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    spacing: 2

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 4

                                        Button {
                                            text: paramItem.expanded ? "▾" : "▸"
                                            implicitWidth: 18; implicitHeight: 18
                                            background: Rectangle { color: "transparent" }
                                            contentItem: Text { text: parent.text; color: "#cccccc"; font.pixelSize: 10; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                                            onClicked: root.toggleParamExpanded(paramItem.expandKey)
                                        }
                                        Text {
                                            text: paramItem.paramName
                                            color: "#cccccc"
                                            font.pixelSize: 11
                                            Layout.preferredWidth: 60
                                        }
                                        Text {
                                            Layout.fillWidth: true
                                            text: {
                                                var v = effectDelegate.effectData.params[paramItem.paramName]
                                                var n = (v && v.kf) ? v.kf.length : 0
                                                return "animated (" + n + " keyframes)"
                                            }
                                            color: "#888888"
                                            font.pixelSize: 10
                                            font.italic: true
                                        }
                                        Button {
                                            text: "✕"
                                            implicitWidth: 18; implicitHeight: 18
                                            ToolTip.visible: hovered
                                            ToolTip.text: "Remove animation (keep current value)"
                                            onClicked: {
                                                var effects = root.currentEffects()
                                                var v = effectDelegate.effectData.params[paramItem.paramName]
                                                var kfArr = (v && v.kf) ? v.kf : []
                                                // Sample at the first keyframe rather
                                                // than picking an arbitrary point -
                                                // closest thing to "what it looked
                                                // like before any automation played".
                                                var staticValue = kfArr.length > 0 ? kfArr[0].v : paramItem.range.from
                                                effects[effectDelegate.effectIndex].params[paramItem.paramName] = staticValue
                                                root.writeEffects(effects, "Remove animation")
                                            }
                                        }
                                    }

                                    EffectKeyframeEditor {
                                        effectType: effectDelegate.effectData.type
                                        Layout.fillWidth: true
                                        visible: paramItem.expanded
                                        timelinePanel: root.timelinePanel
                                        timelineEngine: root.timelineEngine
                                        clipId: root.selectedClipId
                                        effectId: effectDelegate.effectData.id
                                        paramName: paramItem.paramName
                                        from: paramItem.range ? paramItem.range.from : 0
                                        to: paramItem.range ? paramItem.range.to : 1
                                        keyframes: {
                                            var v = effectDelegate.effectData.params[paramItem.paramName]
                                            return (v && v.kf) ? v.kf : []
                                        }
                                    }
                                }

                                RowLayout {
                                    id: curveRow
                                    visible: paramItem.isCurveParam
                                    anchors.left: parent.left
                                    anchors.right: parent.right

                                    EffectCurveEditor {
                                        Layout.fillWidth: true
                                        timelinePanel: root.timelinePanel
                                        timelineEngine: root.timelineEngine
                                        clipId: root.selectedClipId
                                        effectId: effectDelegate.effectData.id
                                        paramName: paramItem.paramName
                                        value: effectDelegate.effectData.params[paramItem.paramName]
                                        activeChannel: (root.curveChannelRevision, root.getCurveActiveChannel(paramItem.expandKey))
                                        onChannelSelected: function(channel) { root.setCurveActiveChannel(paramItem.expandKey, channel) }
                                    }
                                }

                                RowLayout {
                                    id: pathRow
                                    visible: !paramItem.isColorTarget && !paramItem.isCurveParam && !paramItem.isBoolParam && !paramItem.isAnimated && paramItem.range === undefined
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    spacing: 4

                                    Text {
                                        text: paramItem.paramName
                                        color: "#cccccc"
                                        font.pixelSize: 11
                                        Layout.preferredWidth: 70
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: {
                                            var v = effectDelegate.effectData.params[paramItem.paramName]
                                            return v && v !== "" ? v : "(none)"
                                        }
                                        color: "#888888"
                                        font.pixelSize: 10
                                        elide: Text.ElideMiddle
                                    }
                                    Button {
                                        text: "..."
                                        implicitWidth: 28; implicitHeight: 22
                                        onClicked: {
                                            pathPickerDialog.targetEffectIndex = effectDelegate.effectIndex
                                            pathPickerDialog.targetParam = paramItem.paramName
                                            pathPickerDialog.open()
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
