import QtQuick
import QtQuick.Controls
import "GradeGraph.js" as GG
import QtQuick.Layouts
import QtQuick.Dialogs
import "../editing"
import "../components"
import VideoEditor 1.0
import "ColourMath.js" as CM
import "GradeKeys.js" as GK

// Inspector of the selected grade node (Colour tab, bottom right).
// Corrector: Primaries (4 wheels + 5 sliders) / Curves / ... / LUT (LutPanel).
//
// Drag gestures follow the Effect Stack sliders' pattern: press opens an undo
// scope, every move only pushes the value to GES (the whole grade with the
// live values folded in, timelineEngine.setClipGradeLive(): the grade is one
// element, no model write, no rebuild), release writes all the
// touched params with ONE setClipGrade() and commits the scope = one undo
// step, whatever number of params the drag changed (a wheel changes three).
Rectangle {
    id: root

    property var timelinePanel: null
    property var timelineEngine: null
    property var ops: null
    property string clipId: ""
    property string nodeId: ""

    color: palette.window
    border.color: "#1d1d1d"
    border.width: 1

    // ---- data ----
    readonly property var nodeData: {
        timelinePanel ? timelinePanel.effectsRevision : 0
        ops ? ops.clipId : ""
        return ops && nodeId !== "" ? ops.node(nodeId) : null
    }
    readonly property string nodeType: nodeData ? nodeData.type : ""
    // can the node select a part of the picture?
    readonly property bool selects: nodeType === "corrector" || nodeType === "between"
    // does the palette of this page (see `page`) work on the node?
    function fits(page) { return [2, 3, 7, 8].indexOf(page) >= 0 ? selects : nodeType === "corrector" || page === 5 && nodeType === "lut3d" }
    property var selection: null         // ColourStaticStore, for the Track Between page
    signal paletteRequested(string kind)
    readonly property string gradeId: {
        timelinePanel ? timelinePanel.effectsRevision : 0
        var g = ops ? ops.grade() : null
        return g ? g.id : "grade"
    }

    // Keyframes (GradeKeyframes): the palettes show the values of the playhead's
    // moment; a change goes where GradeKeys.write() puts it.
    property var keys: null
    readonly property bool animated: !!nodeData && GK.has(nodeData.params)
    readonly property var shown: !nodeData || !nodeData.params ? null
                                 : animated && keys ? GK.resolve(nodeData.params, keys.time) : nodeData.params
    property var gestureWhen: null

    // Live values of a running gesture, folded into val(). rev changes with
    // every live value and every node change: bindings read it to refresh.
    property var live: ({})
    property int rev: 0
    property bool gesturing: false
    onNodeDataChanged: { rev++ }

    // Low Range and High Range of the Log wheels cannot cross
    function limited(name, v) {
        if (name === "log-low-range") return Math.min(v, val("log-high-range", 0.55))
        if (name === "log-high-range") return Math.max(v, val("log-low-range", 0.333))
        return v
    }

    function val(name, def) {
        rev
        if (gesturing && live[name] !== undefined) return live[name]
        var p = shown ? shown[name] : undefined
        return typeof p === "number" ? p : def
    }
    function strVal(name, def) {
        rev
        var p = nodeData && nodeData.params ? nodeData.params[name] : undefined
        return typeof p === "string" && p !== "" ? p : def
    }

    // ---- gestures ----
    function gestureBegin() {
        if (!timelinePanel || nodeId === "") return
        timelinePanel.beginUndoableGesture()
        gestureWhen = keys ? keys.when(nodeId) : null       // the whole drag belongs to the moment it began at
        live = ({})
        gesturing = true
    }
    function liveParam(name, value) {
        if (!gesturing) return
        live[name] = limited(name, value)
        rev++
        pushLiveGrade({})
        liveRefresh.request()
    }
    // The stored grade with this node's params overridden by the running
    // gesture's values (+ `extra`), pushed to the live grade element.
    function pushLiveGrade(extra) {
        if (!timelineEngine || !ops || (timelinePanel && timelinePanel.isClipLocked(clipId))) return
        var g = ops.grade()
        var i = g ? ops.nodeIndex(g, nodeId) : -1
        if (i < 0) return
        if (!g.nodes[i].params) g.nodes[i].params = {}
        var changed = {}
        for (var k in live) changed[k] = live[k]
        for (var e in extra) changed[e] = extra[e]
        g.nodes[i].params = GK.write(g.nodes[i].params, changed, gesturing && gestureWhen ? gestureWhen : keys ? keys.when(nodeId) : { t: 0, eps: 0.01, start: 0 })
        timelineEngine.setClipGradeLive(clipId, JSON.stringify(g))
    }
    function gestureEnd(label) {
        if (!gesturing) return
        gesturing = false
        var p = live
        live = ({})
        var any = false
        for (var k in p) any = true
        if (any) {
            ops.setNodeParams(nodeId, p, label, gestureWhen)       // nested in the open scope
            timelinePanel.commitUndoableEdit(label)
        } else {
            timelinePanel.abortUndoableEdit()
        }
        rev++
        liveRefresh.flush()           // the exact end value on the monitor
    }
    // A non-gesture edit (typed number, double-click reset): one undo step.
    function commitParams(params, label) {
        if (!ops || nodeId === "") return
        for (var k in params) params[k] = limited(k, params[k])
        ops.setNodeParams(nodeId, params, label, keys ? keys.when(nodeId) : null)
        liveRefresh.flush()
    }
    // A paused pipeline does not repaint just because a property changed:
    // LiveRefresh re-renders the held frame continuously while a control is
    // dragged (one seek in flight at a time) and once more at the end value.
    LiveRefresh { id: liveRefresh; engine: root.timelineEngine }
    readonly property alias refresher: liveRefresh
    // Gesture in progress (a drag of a wheel / slider / curve point): the node
    // boxes keep their thumbnails until it ends (ops.gestureCount).
    readonly property bool busy: gesturing || curveEditor.dragging
    property bool busyCounted: false
    onBusyChanged: {
        if (!ops || busy === busyCounted) return
        busyCounted = busy
        ops.gestureCount += busy ? 1 : -1
    }

    // A node switch or clip switch while a gesture runs must not leak a scope.
    onNodeIdChanged: if (gesturing) gestureEnd("Adjust grade")
    onClipIdChanged: if (gesturing) gestureEnd("Adjust grade")

    property string curveChannel: "m"
    // Resolve's curve gang (the chain before Y R G B): on (default) = the plot edits the Y curve, which the
    // engine applies to R, G and B together, once, on top of their own curves (gstgradecommon.h step 12);
    // clicking a channel button ungangs and edits that one curve alone. The chain itself is a switch:
    // off = only Y stays lit and the plot edits the luma-only curve "y" (brightness, no colour change),
    // on = all four again
    property bool curveGang: true
    function toggleCurveGang() { curveEditor.selectedIndex = -1; curveGang = !curveGang; curveChannel = curveGang ? "m" : "y" }
    // Soft Clip gang (Resolve: on by default): on = R, G and B change together; the chain switches it, off = R alone
    property bool softClipGang: true
    property string softClipChannel: "r"
    function toggleSoftClipGang() { softClipChannel = "r"; softClipGang = !softClipGang }
    function softClipParams(name, v) {
        var p = {}
        ;(softClipGang ? ["r", "g", "b"] : [softClipChannel]).forEach(function(c) { p[name + "-" + c] = v })
        return p
    }
    // The pickers on the monitor (ColourLayout picks): "" | "black" (at Lift) | "white" (at Gain) |
    // "balance" (white balance eyedropper); "auto" = the A button waits for the node's input picture
    property string pointTool: ""
    // A picked input colour becomes black (Lift) / white (Gain): one undo step
    function applyPoint(tool, rgb) {
        if (tool === "balance") { commitParams(CM.pickWhite(rgb), "Pick white balance"); return }
        var p = CM.pickPoint(tool, rgb, function(name, def) { return root.val(name, def) })
        commitParams(p, tool === "black" ? "Pick black point" : "Pick white point")
    }
    // The A button: levels = {black: [r, g, b], white: [r, g, b]} of the node's input
    function applyAuto(levels) { commitParams(CM.autoBalance(levels, function(name, def) { return root.val(name, def) }), "Auto balance") }
    // The A button's mode: "auto" (Lift and Gain) or an AI method (AutoColour.methods). "ai" as pointTool =
    // it waits for the picture; then ColourLayout runs the model and puts the LUT on a node before this one
    property string autoMode: String(Backend.getSetting("colour/autoMode", "auto"))
    readonly property var autoMethod: AutoColour.methods.filter(function(m) { return m.id === autoMode })[0] || null
    property string autoNotice: ""
    function sayAuto(text) { autoNotice = text; autoNoticeTimer.restart() }
    Timer { id: autoNoticeTimer; interval: 8000; onTriggered: root.autoNotice = "" }
    function setAutoMode(id) { autoMode = id; Backend.setSetting("colour/autoMode", id) }
    function pressAuto() {
        if (AutoColour.busy) return
        if (pointTool === "auto" || pointTool === "ai") { pointTool = ""; return }
        if (!autoMethod) { pointTool = "auto"; return }
        if (autoMethod.ready) { autoNotice = ""; pointTool = "ai" }
        else { sayAuto(autoMethod.name + " is not downloaded yet."); ApplicationWindow.window.showAiModels("auto-balance") }
    }
    // what the palette needs without scrolling (the bottom row starts with it)
    readonly property real naturalHeight: 10 + 26 + 4 + topStrip.implicitHeight + wheelRow.implicitHeight + 16 + bottomStrip.implicitHeight
    // "primaries" (wheels + sliders; the LUT / layer / parallel inspectors too)
    // or "curves" (the corrector's curve editor): the Colour tab shows one of
    // each side by side, like Resolve's palettes.
    // The middle panel switches between "curves", "qualifier" and "window" (the icons of the PaletteBar).
    property string paletteKind: "primaries"
    property var trackTask: null         // WindowTrackTask
    property var objectTask: null        // ObjectTask
    property real frame: 0.04            // one picture of the timeline
    signal objectEditRequested(string objectId, real seconds)
    property alias maskPanel: maskPanel
    // page of the primaries palette: "wheels" (Lift / Gamma / Gain), "bars" (the same as sliders) or
    // "log" (Shadow / Midtone / Highlights)
    property string primariesMode: "wheels"
    readonly property bool logMode: primariesMode === "log"
    readonly property int page: ["primaries", "curves", "qualifier", "window", "key", "lut", "mixer", "tracker", "mask", "fx"].indexOf(paletteKind)
    readonly property bool middle: page > 0
    // Qualifier / Window / Key values (ColourStaticStore: in the clip's grade)
    property var store: null
    property alias qualifierPanel: qualifier
    readonly property var qualifierModeNames: ({ hsl: "HSL", rgb: "RGB", lum: "Luminance", "3d": "3D" })

    FileDialog {
        id: lutDialog
        title: "Choose a 3D LUT"
        nameFilters: ["3D LUT (*.cube)", "All files (*)"]
        onAccepted: root.ops.putLut(root.nodeId, decodeURIComponent(selectedFile.toString().replace("file://", "")))
    }

    PictureDialog {
        id: pictureDialog
        onPicked: function(path) { root.commitParams({ location: path }, "Change picture") }
    }

    readonly property var midDetailField: ({ p: "mid-detail", label: "Mid/Detail", grad: ["#2c2e31", "#9aa0a6", "#2c2e31", "#9aa0a6", "#2c2e31", "#9aa0a6", "#2c2e31"], from: -100, to: 100, def: 0, dec: 2, ul: "#9aa0a6" })
    component IconTool : Rectangle {
        id: it
        property string kind: ""
        property string tip: ""
        property bool on: false
        signal clicked()
        implicitWidth: 26; implicitHeight: 24; radius: 3
        opacity: enabled ? 1 : 0.4
        color: on ? "#3a6ea5" : itMa.containsMouse ? "#4a4d52" : "transparent"
        ToolGlyph { anchors.centerIn: parent; width: 18; height: 18; kind: it.kind; tint: it.on || itMa.containsMouse ? "#ffffff" : "#c4c8ce" }
        MouseArea {
            id: itMa
            anchors.fill: parent
            hoverEnabled: true
            Accessible.role: Accessible.Button
            Accessible.name: it.tip
            Accessible.onPressAction: it.clicked()
            onClicked: it.clicked()
        }
        ToolTip.visible: itMa.containsMouse; ToolTip.delay: 500; ToolTip.text: it.tip
    }
    // one numeric field of the primaries palette (model entry: p, label, from, to, def, dec, ul, scale?, shift?, off?)
    component PField : ValueField {
        required property var modelData
        objectName: "slider_" + modelData.p
        label: modelData.label
        from: modelData.from
        to: modelData.to
        min: modelData.min !== undefined ? modelData.min : modelData.from   // engine range (set_clip_grade's)
        max: modelData.max !== undefined ? modelData.max : modelData.to
        defaultValue: modelData.def
        decimals: modelData.dec
        scale: modelData.scale !== undefined ? modelData.scale : 1
        shift: modelData.shift !== undefined ? modelData.shift : 0
        underline: modelData.ul
        underlineStops: modelData.grad !== undefined ? modelData.grad : []
        boxWidth: 46
        enabled: !modelData.off
        tip: modelData.off ? modelData.label + ": coming" : modelData.tip !== undefined ? modelData.tip : ""
        value: (root.rev, root.val(modelData.p, modelData.def))
        onGestureStarted: root.gestureBegin()
        onMoved: function(v) { root.liveParam(modelData.p, v) }
        onGestureFinished: root.gestureEnd("Adjust " + modelData.label)
        onTyped: function(v) { var p = {}; p[modelData.p] = v; root.commitParams(p, "Set " + modelData.label) }
        onResetRequested: { var p = {}; p[modelData.p] = modelData.def; root.commitParams(p, "Reset " + modelData.label) }
    }

    // a strip of numbers over / under the wheels, the fields spread evenly
    component Strip : Rectangle {
        default property alias items: stripRow.data
        Layout.fillWidth: true
        implicitHeight: 36
        color: "#2c2f33"
        border.color: "#1b1c1f"
        RowLayout { id: stripRow; anchors.fill: parent; anchors.leftMargin: 6; anchors.rightMargin: 8; spacing: 4 }
    }
    component SpacedField : Item {
        required property var modelData
        Layout.fillWidth: true
        Layout.preferredWidth: spaced.implicitWidth
        Layout.fillHeight: true
        PField { id: spaced; modelData: parent.modelData; width: implicitWidth; anchors.right: parent.right; y: 6 }
    }
    // a quarter of the width each, whatever is in it
    component WheelCell : Item {
        property alias kind: group.kind
        property alias title: group.title
        property alias masterFrom: group.masterFrom
        property alias masterTo: group.masterTo
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        implicitHeight: group.implicitHeight
        Layout.fillHeight: true
        ColourWheelGroup { id: group; ctl: root; bars: root.primariesMode === "bars"; width: Math.min(parent.width - 8, 170); anchors.centerIn: parent }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 5
        spacing: 4
        enabled: !(root.nodeData && root.nodeData.locked)     // a locked node is read-only

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 26
            color: "#3d3d3d"
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 4
                Text {
                    Layout.fillWidth: true
                    objectName: "paletteTitle"
                    text: root.paletteKind === "curves" ? "Curves - Custom"
                          : root.paletteKind === "qualifier" ? "Qualifier - " + root.qualifierModeNames[qualifier.mode]
                          : root.paletteKind === "window" ? "Window"
                          : root.paletteKind === "tracker" ? "Tracker - Window"
                          : root.paletteKind === "mask" ? "Object Mask"
                          : root.paletteKind === "fx" ? "Effects"
                          : root.paletteKind === "key" ? "Key"
                          : root.paletteKind === "lut" ? "LUT"
                          : root.paletteKind === "mixer" ? "RGB Mixer"
                          : (!root.nodeData || root.nodeType === "corrector") ? "Primaries - " + (root.logMode ? "Log Wheels" : root.primariesMode === "bars" ? "Color Bars" : "Color Wheels")
                          : "Node " + (root.ops.nodeIndex(root.ops.grade(), root.nodeId) + 1) + " - "
                            + (root.nodeType === "lut3d" ? "3D LUT" : root.nodeType === "layer" ? "Layer mixer" : root.nodeType === "splitter" ? "Splitter"
                               : root.nodeType === "combiner" ? "Combiner" : root.nodeType === "media" ? "Media" : root.nodeType === "between" ? "Track Between" : "Parallel mixer")
                    color: "white"
                    font.pixelSize: 13
                    font.bold: true
                }
                // the A button's state; the credit its AI model asks for stays in sight
                Text {
                    objectName: "autoText"
                    visible: root.paletteKind === "primaries" && root.nodeType === "corrector" && text !== ""
                    text: AutoColour.busy || root.pointTool === "ai" ? (root.autoMethod ? root.autoMethod.name : "AI") + " is working..."
                          : root.autoNotice !== "" ? root.autoNotice : root.autoMethod ? root.autoMethod.credit : ""
                    color: root.autoNotice !== "" && !AutoColour.busy ? "#f0c070" : "#9aa0a6"
                    font.pixelSize: 11
                    elide: Text.ElideRight
                    Layout.maximumWidth: 330
                    Layout.rightMargin: 6
                }
                // mode icons of this panel (Resolve: Color Wheels, Color Bars, Log Wheels)
                PaletteTabs {
                    objectName: "primariesModes"
                    visible: root.paletteKind === "primaries" && (!root.nodeData || root.nodeType === "corrector")
                    iconSize: 14
                    model: [ { kind: "wheels", tip: "Primaries - Color Wheels", current: root.primariesMode === "wheels" },
                             { kind: "bars", tip: "Primaries - Color Bars", current: root.primariesMode === "bars" },
                             { kind: "logWheels", tip: "Primaries - Log Wheels", current: root.logMode } ]
                    onActivated: function(kind) {
                        if (root.gesturing) return
                        root.pointTool = ""
                        root.primariesMode = kind === "logWheels" ? "log" : kind
                        Backend.setSetting("colour/primariesMode", root.primariesMode)
                    }
                }
                // qualifier modes (Resolve: the icons at the right of the Qualifier header)
                PaletteTabs {
                    objectName: "qualifierModes"
                    visible: root.paletteKind === "qualifier" && root.selects
                    iconSize: 14
                    model: [ { kind: "modeHsl", tip: "HSL", current: qualifier.mode === "hsl" },
                             { kind: "modeRgb", tip: "RGB", current: qualifier.mode === "rgb" },
                             { kind: "modeLum", tip: "Luminance", current: qualifier.mode === "lum" },
                             { kind: "mode3d", tip: "3D", current: qualifier.mode === "3d" } ]
                    onActivated: function(kind) {
                        root.store.setQualifier(root.clipId, root.nodeId, "mode", ({ modeHsl: "hsl", modeRgb: "rgb", modeLum: "lum", mode3d: "3d" })[kind])
                    }
                }
                Button {
                    objectName: "resetQualifierButton"
                    visible: root.paletteKind === "qualifier" && root.selects
                    text: "Reset"
                    implicitHeight: 22
                    font.pixelSize: 11
                    onClicked: root.store.resetQualifier(root.clipId, root.nodeId)
                }
                IconTool {
                    objectName: "resetMixerButton"
                    visible: root.paletteKind === "mixer" && root.nodeType === "corrector"
                    kind: "resetAll"
                    tip: "Reset the RGB Mixer"
                    onClicked: { root.ops.resetMixer(root.nodeId); root.rev++; liveRefresh.flush() }
                }
                Rectangle { visible: root.paletteKind === "primaries"; width: 1; Layout.fillHeight: true; color: "#26282c" }
                IconTool {
                    objectName: "resetNodeButton"
                    visible: root.paletteKind === "primaries"
                    enabled: !!root.nodeData
                    kind: "resetAll"
                    tip: root.nodeType === "corrector" ? "Reset all Primaries controls of the node" : "Reset node"
                    onClicked: {
                        root.pointTool = ""
                        if (root.nodeType === "corrector") root.ops.resetPrimaries(root.nodeId)
                        else root.ops.resetNode(root.nodeId)
                        root.rev++
                        liveRefresh.flush()
                    }
                }
            }
        }

        Text {
            Layout.fillWidth: true
            visible: root.middle && !!root.nodeData && !root.fits(root.page)
            text: (root.paletteKind === "curves" ? "Curves apply" : root.paletteKind === "qualifier" ? "Qualifiers apply"
                   : root.paletteKind === "key" ? "Key settings apply" : root.paletteKind === "lut" ? "LUTs apply"
                   : root.paletteKind === "tracker" ? "Trackers apply"
                   : root.paletteKind === "mask" ? "Object masks apply"
                   : root.paletteKind === "fx" ? "Effects apply"
                   : root.paletteKind === "mixer" ? "The RGB Mixer applies" : "Windows apply")
                  + " to corrector nodes."
            color: "#888888"
            font.pixelSize: 11
        }
        Item { Layout.fillHeight: true; visible: root.middle && !!root.nodeData && !root.fits(root.page) }
        Text {
            Layout.fillWidth: true
            visible: !root.nodeData
            text: root.clipId === "" ? "Select a clip to grade it."
                  : "Select a node in the node editor to edit it."
            color: "#888888"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }

        // ---- Primaries ----
        Flickable {
            id: primaries
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.nodeType === "corrector" && root.page === 0
            clip: true
            contentWidth: primCol.width
            contentHeight: primCol.height
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            ScrollBar.horizontal: ScrollBar {}

            ColumnLayout {
                id: primCol
                // never from the fields' own widths: the three pages keep the wheels in the same places
                width: Math.max(primaries.width, 680)
                height: Math.max(primaries.height, implicitHeight)
                spacing: 0

                // Resolve's primaries layout: Temp / Tint / Contrast / Pivot / Mid-Detail, the four
                // wheels, Color Boost / Shadows / Highlights / Saturation / Hue / Lum Mix. Display scales
                // follow Resolve (Saturation 1.0 = 50.00); stored values are the engine's.
                Strip {
                    id: topStrip
                    IconTool {
                        objectName: "autoBalanceButton"
                        kind: "autoBalance"
                        on: root.pointTool === "auto" || root.pointTool === "ai" || AutoColour.busy
                        tip: root.autoMethod ? root.autoMethod.name + ": a LUT made for this frame, on a node of its own before this one"
                                               + (root.autoMethod.credit ? "\n" + root.autoMethod.credit : "")
                                             : "Auto balance: Lift and Gain from the darkest and the brightest part of this frame"
                        onClicked: root.pressAuto()
                    }
                    IconTool {
                        objectName: "autoModeButton"
                        kind: "menuArrow"
                        implicitWidth: 14
                        Layout.leftMargin: -4
                        tip: "What the A button does"
                        onClicked: autoMenu.popup(this, 0, height)
                        Menu {
                            id: autoMenu
                            objectName: "autoModeMenu"
                            width: 330
                            MenuItem {
                                objectName: "autoMode_auto"
                                text: "Auto balance"
                                checkable: true
                                checked: !root.autoMethod
                                onTriggered: { root.setAutoMode("auto"); checked = Qt.binding(function() { return !root.autoMethod }) }
                            }
                            Repeater {
                                model: AutoColour.methods
                                delegate: MenuItem {
                                    required property var modelData
                                    objectName: "autoMode_" + modelData.id
                                    text: modelData.name + (modelData.ready ? (modelData.credit ? "  -  " + modelData.credit : "") : "  -  Download...")
                                    checkable: modelData.ready
                                    checked: modelData.ready && root.autoMode === modelData.id
                                    onTriggered: {
                                        root.setAutoMode(modelData.id)
                                        if (!modelData.ready) { ApplicationWindow.window.showAiModels("auto-balance"); return }
                                        checked = Qt.binding(function() { return modelData.ready && root.autoMode === modelData.id })
                                    }
                                }
                            }
                        }
                    }
                    IconTool {
                        objectName: "whiteBalancePicker"
                        kind: "wbPicker"
                        on: root.pointTool === "balance"
                        tip: "White balance: click something in the picture that should be white or grey (Esc: cancel)"
                        onClicked: root.pointTool = on ? "" : "balance"
                    }
                    Repeater {
                        model: [
                            { p: "temperature", label: "Temp", grad: ["#2f6fd6", "#e0a030"], from: -1, to: 1, min: -5, max: 5, def: 0, dec: 2, ul: "#e08a2e" },
                            { p: "tint", label: "Tint", grad: ["#3fbf5a", "#d03fc0"], from: -1, to: 1, min: -5, max: 5, def: 0, dec: 2, ul: "#c24fb0" },
                            { p: "contrast", label: root.logMode ? "Cont" : "Contrast", grad: ["#000000", "#ffffff"], from: 0, to: 2, min: 0, max: 8, def: 1, dec: 3, ul: "#e4e6e8" },
                            { p: "pivot", label: "Pivot", grad: ["#26282b", "#5a5e63", "#26282b"], from: 0, to: 1, def: 0.435, dec: 3, ul: "#9aa0a6" }
                        ].concat(root.logMode ? [
                            { p: "log-low-range", label: "\u2193 Rng", tip: "Low Range: where the shadows end and the midtones begin", grad: ["#000000", "#55595e"], from: 0, to: 1, def: 0.333, dec: 3, ul: "#4a4f56" },
                            { p: "log-high-range", label: "\u2191 Rng", tip: "High Range: where the midtones end and the highlights begin", grad: ["#8a8e93", "#ffffff"], from: 0, to: 1, def: 0.55, dec: 3, ul: "#cfd3d8" }
                        ] : [root.midDetailField])
                        delegate: SpacedField {}
                    }
                }
                RowLayout {
                    id: wheelRow
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.topMargin: 8
                    Layout.bottomMargin: 8
                    spacing: 0
                    WheelCell {  kind: root.logMode ? "log-shadow" : "lift"; title: root.logMode ? "Shadow" : "Lift"
                                       masterFrom: -0.5; masterTo: 0.5 }
                    WheelCell {  kind: root.logMode ? "log-midtone" : "gamma"; title: root.logMode ? "Midtone" : "Gamma"
                                       masterFrom: root.logMode ? -0.5 : -1; masterTo: root.logMode ? 0.5 : 1 }
                    WheelCell {  kind: root.logMode ? "log-highlight" : "gain"; title: root.logMode ? "Highlights" : "Gain"
                                       masterFrom: root.logMode ? -0.5 : 0; masterTo: root.logMode ? 0.5 : 2 }
                    WheelCell {  kind: "offset"; title: "Offset"; masterFrom: -0.5; masterTo: 0.5 }
                }
                Strip {
                    id: bottomStrip
                    Repeater {
                        model: (root.logMode ? [Object.assign({}, root.midDetailField, { label: "Mid Details" })] : []).concat([
                            { p: "color-boost", label: "Color Boost", grad: ["#e04040", "#e0d040", "#40c060", "#40b0e0", "#6050e0", "#d040c0"], from: -100, to: 100, def: 0, dec: 2, ul: "#d46a4a" },
                            { p: "shadows", label: "Shadows", grad: ["#000000", "#55595e"], from: -100, to: 100, def: 0, dec: 2, ul: "#4a4f56" },
                            { p: "highlights", label: "Highlights", grad: ["#8a8e93", "#ffffff"], from: -100, to: 100, def: 0, dec: 2, ul: "#cfd3d8" },
                            { p: "saturation", label: "Saturation", grad: ["#808080", "#e04040", "#e0d040", "#40c060", "#40b0e0", "#d040c0"], from: 0, to: 2, def: 1, dec: 2, ul: "#c24fb0", scale: 50 },
                            { p: "hue", label: "Hue", grad: ["#e04040", "#e0d040", "#40c060", "#40b0e0", "#6050e0", "#d040c0", "#e04040"], from: -180, to: 180, def: 0, dec: 2, ul: "#46a758", scale: 1 / 3.6, shift: 50 }
                        ], root.logMode ? [] : [
                            { p: "lum-mix", label: "Lum Mix", grad: ["#e04040", "#40c060", "#4060e0", "#ffffff"], from: 0, to: 100, def: 100, dec: 2, ul: "#9aa0a6" }
                        ])
                        delegate: SpacedField {}
                    }
                }
            }
        }

        // ---- Curves ----
        Flickable {
            id: curveFlick
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.nodeType === "corrector" && root.page === 1
            clip: true
            contentWidth: width
            contentHeight: curveGrid.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            // Resolve's Curves - Custom: the plot on the left, the Edit / Soft Clip panel on its right
            // (compact - value boxes only - when the palette is narrow)
            readonly property bool wide: width >= 620
            GridLayout {
                id: curveGrid
                width: parent.width
                columns: 2
                columnSpacing: 10
                rowSpacing: 8
                EffectCurveEditor {
                    id: curveEditor
                    objectName: "gradeCurveEditor"
                    Layout.fillWidth: true
                    Layout.preferredHeight: implicitHeight
                    timelinePanel: root.timelinePanel
                    timelineEngine: root.timelineEngine
                    clipId: root.clipId
                    effectId: root.gradeId + "/" + root.nodeId
                    paramName: "curve-points"
                    resolveLook: true
                    plotHeight: Math.max(160, curveFlick.height - 4)
                    histogram: curveFlick.visible ? (Scopes.revision, Scopes.histogramData()) : []
                    value: (root.rev, root.strVal("curve-points", "m:0,0;1,1|r:0,0;1,1|g:0,0;1,1|b:0,0;1,1"))
                    activeChannel: root.curveChannel
                    onChannelSelected: function(channel) { root.curveChannel = channel }
                    commitHandler: function(str) { root.ops.setNodeParam(root.nodeId, "curve-points", str, "Adjust curve"); liveRefresh.flush() }
                    liveHandler: function(str) { root.pushLiveGrade({ "curve-points": str }); liveRefresh.request() }
                }
                ColumnLayout {
                    id: curveSide
                    objectName: "curveEditPanel"
                    Layout.preferredWidth: curveFlick.wide ? 300 : 180
                    Layout.fillWidth: false          // a nested layout fills by default
                    Layout.alignment: Qt.AlignTop
                    spacing: curveFlick.wide ? 6 : 1
                    // letter, label, slider / underline colour, lit button colour
                    readonly property var chans: [["m", "Y", "#d9d9d9", "#d9d4d4"], ["r", "R", "#e0201c", "#ea1414"],
                                                  ["g", "G", "#1fae2a", "#0ec218"], ["b", "B", "#1f5fe0", "#003cff"]]
                    // Edit: link + Y R G B (which curve the plot edits) + reset of all curves
                    RowLayout {
                        spacing: 6
                        Text { text: "Edit"; color: "#e4e6e8"; font.pixelSize: 14; Layout.preferredWidth: curveFlick.wide ? 70 : 0; visible: curveFlick.wide }
                        ToolButton {
                            objectName: "curveGang"
                            icon.source: "qrc:/icons/link.svg"
                            icon.color: root.curveGang ? "#ffffff" : "#888888"
                            icon.width: 16; icon.height: 16
                            display: AbstractButton.IconOnly
                            implicitWidth: 24; implicitHeight: 26
                            onClicked: root.toggleCurveGang()
                            background: Item {}
                            ToolTip.visible: hovered; ToolTip.delay: 500
                            ToolTip.text: root.curveGang ? "Ungang Y, R, G and B curves" : "Gang Y, R, G and B curves"
                        }
                        Repeater {
                            model: curveSide.chans
                            delegate: Rectangle {
                                required property var modelData
                                objectName: "curveChan_" + modelData[0]
                                readonly property bool on: root.curveChannel === modelData[0] || (modelData[0] === "m" && root.curveChannel === "y")
                                width: curveFlick.wide ? 30 : 24; height: curveFlick.wide ? 28 : 24; radius: 4
                                // Resolve: ganged = all four lit (Y light, R G B in their colours); ungrouped =
                                // only the edited curve's button lit, the others outlined
                                readonly property bool lit: root.curveGang || on
                                color: lit ? modelData[3] : "transparent"
                                border.width: lit ? 0 : 1
                                border.color: "#9b9b9b"
                                Text {
                                    anchors.centerIn: parent
                                    text: modelData[1]
                                    color: parent.lit ? "#28282e" : "#9b9b9b"
                                    font.pixelSize: 13; font.bold: modelData[0] === "m" && parent.lit
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: { curveEditor.selectedIndex = -1; root.curveGang = false; root.curveChannel = parent.modelData[0] === "m" ? "y" : parent.modelData[0] }
                                }
                            }
                        }
                        Item { Layout.fillWidth: true }
                        ToolButton {
                            objectName: "curveResetAll"
                            icon.source: "qrc:/icons/edit-reset.svg"; icon.color: "#c4c8ce"; icon.width: 18; icon.height: 18
                            display: AbstractButton.IconOnly
                            implicitWidth: curveFlick.wide ? 28 : 22; implicitHeight: 28
                            onClicked: curveEditor.resetAll()
                            ToolTip.visible: hovered; ToolTip.text: "Reset all curves"; ToolTip.delay: 500
                        }
                    }
                    // per-channel intensity (Resolve): how much of each curve is used
                    Repeater {
                        model: curveSide.chans
                        delegate: RowLayout {
                            id: intRow
                            required property var modelData
                            readonly property string pname: "curve-intensity-" + (modelData[0] === "m" ? "master" : modelData[0])
                            readonly property color chanColor: modelData[0] === "m" ? "#d9d9d9" : modelData[2]
                            readonly property real cur: (root.rev, root.val(pname, 100))
                            spacing: 8
                            Slider {
                                id: intSlider
                                objectName: "curveIntensitySlider_" + intRow.modelData[0]
                                Layout.fillWidth: true
                                visible: curveFlick.wide
                                implicitHeight: 20
                                padding: 0
                                from: 0; to: 100
                                value: intRow.cur
                                onPressedChanged: pressed ? root.gestureBegin() : root.gestureEnd("Adjust curve intensity")
                                onMoved: root.liveParam(intRow.pname, value)
                                WheelStep {
                                    onWheelStarted: root.gestureBegin()
                                    onWheelFinished: root.gestureEnd("Adjust curve intensity")
                                }
                                TapHandler { onDoubleTapped: Qt.callLater(intRow.reset) }
                                background: Rectangle { y: (intSlider.height - height) / 2; width: intSlider.width; height: 4; radius: 2; color: "#141516" }
                                handle: Rectangle {
                                    x: intSlider.visualPosition * (intSlider.width - width); y: (intSlider.height - height) / 2
                                    width: 14; height: 14; radius: 7
                                    color: intRow.chanColor
                                }
                            }
                            function reset() { var p = {}; p[pname] = 100; root.commitParams(p, "Reset curve intensity") }
                            ValueField {
                                objectName: "curveIntensity_" + intRow.modelData[0]
                                from: 0; to: 100; value: intRow.cur; defaultValue: 100; decimals: 0
                                boxWidth: curveFlick.wide ? 62 : 46
                                underline: intRow.chanColor
                                onGestureStarted: root.gestureBegin()
                                onMoved: function(v) { root.liveParam(intRow.pname, v) }
                                onGestureFinished: root.gestureEnd("Adjust curve intensity")
                                onTyped: function(v) { var p = {}; p[intRow.pname] = v; root.commitParams(p, "Set curve intensity") }
                                onResetRequested: intRow.reset()
                            }
                            ToolButton {
                                objectName: "curveIntensityReset_" + intRow.modelData[0]
                                icon.source: "qrc:/icons/edit-reset.svg"; icon.color: intRow.cur !== 100 ? "#c4c8ce" : "#6d7177"; icon.width: 16; icon.height: 16
                                display: AbstractButton.IconOnly
                                implicitWidth: 26; implicitHeight: 26
                                onClicked: intRow.reset()
                                ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Reset the " + intRow.modelData[1] + " curve's intensity"
                            }
                        }
                    }
                    Rectangle { Layout.fillWidth: true; height: 1; color: "#4a4c50"; Layout.topMargin: 3; Layout.bottomMargin: 3 }
                    // Soft Clip (Resolve): the chain gangs R G B (default); a channel button edits that one alone
                    RowLayout {
                        spacing: 6
                        Text { text: curveFlick.wide ? "Soft Clip" : "Clip"; color: "#e4e6e8"; font.pixelSize: curveFlick.wide ? 14 : 12; Layout.preferredWidth: curveFlick.wide ? 76 : 30 }
                        ToolButton {
                            objectName: "softClipGang"
                            icon.source: "qrc:/icons/link.svg"; icon.color: root.softClipGang ? "#ffffff" : "#888888"; icon.width: 16; icon.height: 16
                            display: AbstractButton.IconOnly
                            implicitWidth: 24; implicitHeight: 26
                            onClicked: root.toggleSoftClipGang()
                            background: Item {}
                            ToolTip.visible: hovered; ToolTip.delay: 500
                            ToolTip.text: root.softClipGang ? "Ungang R, G and B soft clip" : "Gang R, G and B soft clip"
                        }
                        Repeater {
                            model: curveSide.chans.slice(1)
                            delegate: Rectangle {
                                id: scChan
                                required property var modelData
                                objectName: "softClipChan_" + modelData[0]
                                readonly property bool lit: root.softClipGang || root.softClipChannel === modelData[0]
                                width: curveFlick.wide ? 30 : 24; height: curveFlick.wide ? 28 : 24; radius: 4
                                color: lit ? modelData[3] : "transparent"
                                border.width: lit ? 0 : 1; border.color: "#9b9b9b"
                                Text { anchors.centerIn: parent; text: scChan.modelData[1]; color: scChan.lit ? "#28282e" : "#9b9b9b"; font.pixelSize: 13 }
                                MouseArea { anchors.fill: parent; onClicked: { root.softClipGang = false; root.softClipChannel = scChan.modelData[0] } }
                            }
                        }
                        Item { Layout.fillWidth: true }
                        ToolButton {
                            objectName: "softClipReset"
                            icon.source: "qrc:/icons/edit-reset.svg"; icon.color: "#c4c8ce"; icon.width: 18; icon.height: 18
                            display: AbstractButton.IconOnly
                            implicitWidth: curveFlick.wide ? 28 : 22; implicitHeight: 28
                            onClicked: {
                                var p = {}
                                ;["r", "g", "b"].forEach(function(c) {
                                    p["clip-low-" + c] = 50; p["clip-high-" + c] = 50; p["clip-low-soft-" + c] = 0; p["clip-high-soft-" + c] = 0
                                })
                                root.commitParams(p, "Reset soft clip")
                            }
                            ToolTip.visible: hovered; ToolTip.text: "Reset soft clip"; ToolTip.delay: 500
                        }
                    }
                    GridLayout {
                        columns: 2
                        columnSpacing: curveFlick.wide ? 18 : 4
                        rowSpacing: curveFlick.wide ? 4 : 0
                        Repeater {
                            model: [["Low", "clip-low", 50, "Low clip level: 50 = black, higher lifts the darkest level"],
                                    ["High", "clip-high", 50, "High clip level: 50 = white, lower dims the brightest level"],
                                    ["L.S.", "clip-low-soft", 0, "Low Soft: rolls the shadows off softly before the low level"],
                                    ["H.S.", "clip-high-soft", 0, "High Soft: rolls the highlights off softly before the high level (brings back blown-out detail)"]]
                            delegate: ValueField {
                                id: scField
                                required property var modelData
                                objectName: "softClip_" + modelData[1]
                                label: modelData[0]
                                from: 0; to: 100; defaultValue: modelData[2]; decimals: 1
                                value: (root.rev, root.val(modelData[1] + "-" + root.softClipChannel, modelData[2]))
                                boxWidth: curveFlick.wide ? 62 : 40
                                underline: "transparent"
                                function commit(v, verb) { root.commitParams(root.softClipParams(modelData[1], v), verb + " soft clip") }
                                onGestureStarted: root.gestureBegin()
                                onMoved: function(v) { var p = root.softClipParams(modelData[1], v); for (var k in p) root.liveParam(k, p[k]) }
                                onGestureFinished: root.gestureEnd("Adjust soft clip")
                                onTyped: function(v) { commit(v, "Set") }
                                onResetRequested: commit(modelData[2], "Reset")
                                HoverHandler { id: scHover }
                                ToolTip.visible: scHover.hovered; ToolTip.delay: 700; ToolTip.text: modelData[3]
                            }
                        }
                    }
                }
            }
        }

        // ---- Layer mixer: blend mode + opacity of the layers over the bottom one ----
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.nodeType === "layer" && root.paletteKind === "primaries"
            spacing: 8
            RowLayout {
                Layout.fillWidth: true
                Text { text: "Mode"; color: "#cccccc"; font.pixelSize: 11; Layout.preferredWidth: 60 }
                ComboBox {
                    id: layerMode
                    objectName: "layerModeCombo"
                    Layout.preferredWidth: 180
                    implicitHeight: 26
                    readonly property var modes: GG.BLEND_MODES
                    model: GG.BLEND_NAMES
                    currentIndex: Math.max(0, modes.indexOf(root.strVal("mode", "normal")))
                    onActivated: root.commitParams({ mode: modes[currentIndex] }, "Set layer mode")
                }
            }
            ColourSlider {
                objectName: "slider_opacity"
                Layout.fillWidth: true
                Layout.maximumWidth: 320
                label: "Opacity"
                from: 0; to: 1; defaultValue: 1
                value: (root.rev, root.val("opacity", 1))
                onGestureStarted: root.gestureBegin()
                onMoved: function(v) { root.liveParam("opacity", v) }
                onGestureFinished: root.gestureEnd("Adjust layer opacity")
                onTyped: function(v) { root.commitParams({ opacity: v }, "Set layer opacity") }
                onResetRequested: root.commitParams({ opacity: 1.0 }, "Reset layer opacity")
            }
            Text {
                Layout.fillWidth: true
                text: "The first input is the bottom layer; every further input is blended over it."
                color: "#888888"; font.pixelSize: 11; wrapMode: Text.WordWrap
            }
            Item { Layout.fillHeight: true }
        }

        MediaPanel {
            objectName: "mediaPanel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.nodeType === "media" && root.paletteKind === "primaries"
            ctl: root
            onBrowse: pictureDialog.open()
        }

        BetweenPanel {
            objectName: "betweenPanel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.nodeType === "between" && root.paletteKind === "primaries"
            ctl: root
            store: root.selection
            timelinePanel: root.timelinePanel
            onPaletteRequested: function(kind) { root.paletteRequested(kind) }
        }

        // ---- Parallel mixer ----
        Text {
            Layout.fillWidth: true
            visible: ["parallel", "splitter", "combiner"].indexOf(root.nodeType) >= 0 && root.paletteKind === "primaries"
            objectName: "parallelMixerText"
            text: root.nodeType === "splitter" ? "Splitter: its three outputs are the red, the green and the blue channel, each as a grey picture. It has no parameters."
                  : root.nodeType === "combiner" ? "Combiner: takes the red channel of its first input, the green of the second and the blue of the third. It has no parameters."
                  : "Parallel mixer: averages all connected inputs equally. It has no parameters."
            color: "#aaaaaa"; font.pixelSize: 12; wrapMode: Text.WordWrap
        }
        Item { Layout.fillHeight: true; visible: ["parallel", "splitter", "combiner"].indexOf(root.nodeType) >= 0 && root.paletteKind === "primaries" }

        Text {
            Layout.fillWidth: true
            visible: root.nodeType === "lut3d" && root.paletteKind === "primaries"
            text: "The settings of this node are in the LUT palette."
            color: "#888888"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        Item { Layout.fillHeight: true; visible: root.nodeType === "lut3d" && root.page !== 5 }

        // ---- LUT ----
        LutPanel {
            objectName: "lutPanel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.page === 5 && (root.nodeType === "corrector" || root.nodeType === "lut3d")
            ctl: root
            onBrowse: lutDialog.open()
        }

        RgbMixerPanel {
            objectName: "rgbMixerPanel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.nodeType === "corrector" && root.page === 6
            ctl: root
        }

        // ---- Qualifier / Window ----
        QualifierPanel {
            id: qualifier
            objectName: "qualifierPanel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.selects && root.page === 2
            store: root.store
            clipId: root.clipId
            nodeId: root.selects ? root.nodeId : ""
        }
        WindowPanel {
            id: windowPanel
            objectName: "windowPanel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.selects && root.page === 3
            store: root.store
            clipId: root.clipId
            nodeId: root.selects ? root.nodeId : ""
        }

        TrackerPanel {
            id: trackerPanel
            objectName: "trackerPanel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.selects && root.page === 7
            store: root.store
            task: root.trackTask
            timelineEngine: root.timelineEngine
            clipId: root.clipId
            nodeId: root.selects ? root.nodeId : ""
        }

        MaskPanel {
            id: maskPanel
            between: root.nodeType === "between"
            objectName: "maskPanel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.selects && root.page === 8
            task: root.objectTask
            store: root.store
            timelinePanel: root.timelinePanel
            onEditRequested: function(id, seconds) { root.objectEditRequested(id, seconds) }
            media: trackerPanel.media
            // the frame that is shown: masks belong to frames, the playhead may stand between two
            readonly property real step: root.frame
            clipPosition: !trackerPanel.media.path ? 0 : trackerPanel.media.from + Math.max(0, Math.floor((trackerPanel.clipPosition - trackerPanel.media.from) / step + 0.05)) * step
            inClip: trackerPanel.inClip
            timelineEngine: root.timelineEngine
            clipId: root.clipId
            nodeId: root.selects ? root.nodeId : ""
        }

        EffectsPanel {
            objectName: "effectsPanel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.nodeType === "corrector" && root.page === 9
            store: root.store
            clipId: root.clipId
            nodeId: root.nodeType === "corrector" ? root.nodeId : ""
        }

        KeyPanel {
            id: keyPanel
            objectName: "keyPanel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.nodeType === "corrector" && root.page === 4
            store: root.store
            clipId: root.clipId
            nodeId: root.nodeType === "corrector" ? root.nodeId : ""
        }

        Item { Layout.fillHeight: true; visible: !root.nodeData }
    }
}
