import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// Object Mask palette: click an object in the picture, see its mask at once, correct
// it with more clicks, then let it be followed through the clip.
// SAMPLE for now (MaskSample): no model behind it yet.
Item {
    id: root
    property var mask: null              // MaskSample
    property var media: ({ why: "" })    // WindowTrackTask.media()
    property var timelineEngine: null
    property string clipId: ""
    property string nodeId: ""
    property real clipPosition: 0        // seconds in the media
    property bool inClip: false
    property bool subtract: false
    property bool shown: true

    readonly property var m: mask && nodeId !== "" ? (mask.revision, mask.mask(clipId, nodeId)) : null
    readonly property bool has: !!m && m.points.length > 0
    readonly property bool running: !!mask && mask.running
    readonly property bool usable: !!mask && mask.model.ready && mask.askConvert === ""
    readonly property bool covered: has && (mask.revision, mask.covers(clipId, nodeId, clipPosition))
    readonly property bool ready: usable && has && !running && inClip
    property string note: ""
    onClipIdChanged: note = ""
    onNodeIdChanged: note = ""
    Connections { target: root.mask; function onDone(message) { root.note = message } function onRevisionChanged() { if (!root.running) root.note = "" } }

    function track(direction) { note = ""; mask.track(clipId, nodeId, direction, media.from, media.to) }
    function set(name, value) { var o = {}; o[name] = value; mask.put(clipId, nodeId, o) }
    readonly property string need: {
        if (!mask) return ""
        var d = mask.model, v = mask.version, gb = d.need[v] * (mask.accelerator ? 0.7 : 1), s = d.seconds[v] * (mask.accelerator ? 0.5 : 1)
        return "About " + s.toFixed(1) + " s per frame, " + gb.toFixed(1) + " GB of video memory (" + mask.freeMemory.toFixed(1) + " GB free)"
    }
    readonly property bool tooBig: !!mask && mask.model.need[mask.version] * (mask.accelerator ? 0.7 : 1) > mask.freeMemory

    component Tool: Rectangle {
        id: tool
        property string kind: ""
        property string tip: ""
        property bool on: false
        signal clicked()
        width: 30; height: 24; radius: 3
        color: on ? "#3a5a78" : tma.containsMouse && enabled ? "#3a3e44" : "#2d3035"; border.color: on ? "#3daee9" : "#46494e"
        opacity: enabled ? 1 : 0.4
        ToolGlyph { anchors.centerIn: parent; width: 13; height: 13; kind: tool.kind; tint: "#e8eaed" }
        MouseArea { id: tma; anchors.fill: parent; hoverEnabled: true; onClicked: tool.clicked() }
        ToolTip.visible: tma.containsMouse; ToolTip.delay: 500; ToolTip.text: tip
    }
    component Small: Button { implicitHeight: 24; font.pixelSize: 11 }
    component Check: CheckBox { implicitHeight: 22; font.pixelSize: 11 }

    Flickable {
        id: flick
        anchors.fill: parent
        anchors.margins: 8
        clip: true
        contentWidth: width
        contentHeight: col.height
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {}
        ColumnLayout {
            id: col
            width: flick.width
            height: Math.max(flick.height, implicitHeight)
            spacing: 6

            // ---- the model
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                ComboBox {
                    id: modelBox
                    objectName: "maskModel"
                    Layout.fillWidth: true
                    implicitHeight: 24
                    font.pixelSize: 11
                    enabled: !root.running
                    model: root.mask ? root.mask.models : []
                    currentIndex: root.mask ? root.mask.models.findIndex(function(d) { return d.id === root.mask.modelId }) : -1
                    displayText: root.mask ? root.mask.model.level + "  -  " + root.mask.model.name : ""
                    onActivated: function(i) {
                        root.mask.choose(root.mask.models[i].id)
                        currentIndex = Qt.binding(function() { return root.mask.models.findIndex(function(d) { return d.id === root.mask.modelId }) })
                    }
                    delegate: ItemDelegate {
                        required property var modelData
                        required property int index
                        width: ListView.view ? ListView.view.width : 200
                        height: 38
                        highlighted: modelBox.highlightedIndex === index
                        contentItem: Column {
                            Text { text: modelData.level + "  -  " + modelData.name + (modelData.recommended ? "  (recommended for this card)" : ""); color: "white"; font.pixelSize: 12 }
                            Text { text: modelData.ready ? "On this computer" : "Not downloaded (" + modelData.size + ")"; color: modelData.ready ? "#7fd08a" : "#aeb3b9"; font.pixelSize: 10 }
                        }
                    }
                }
                ComboBox {
                    objectName: "maskVersion"
                    Layout.preferredWidth: 96
                    implicitHeight: 24
                    font.pixelSize: 11
                    enabled: !root.running && root.usable
                    model: ["Faster", "Original"]
                    currentIndex: root.mask && root.mask.version === "original" ? 1 : 0
                    onActivated: function(i) {
                        if (i === 0 && !root.mask.model.small) root.mask.askConvert = root.mask.modelId
                        else root.mask.version = i ? "original" : "small"
                        currentIndex = Qt.binding(function() { return root.mask.version === "original" ? 1 : 0 })
                    }
                    ToolTip.visible: hovered && !popup.visible; ToolTip.delay: 500
                    ToolTip.text: "Faster: half precision, about half the memory, practically the same mask.\nOriginal: full precision, as its makers published it."
                }
                Small {
                    objectName: "maskModels"
                    text: "Models..."
                    onClicked: ApplicationWindow.window.showAiModels("object-mask")
                    ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Download, check and delete the AI models"
                }
            }
            RowLayout {
                Layout.fillWidth: true
                visible: root.usable
                spacing: 6
                Text {
                    objectName: "maskNeed"
                    Layout.fillWidth: true
                    text: root.tooBig ? "Not enough free video memory for this one. Choose Faster or the Fast model.\n" + root.need : root.need
                    color: root.tooBig ? "#e8b04a" : "#8f959c"; font.pixelSize: 10; wrapMode: Text.WordWrap
                }
                Check {
                    objectName: "maskAccelerator"
                    text: "Accelerator"
                    enabled: !root.running
                    checked: !!root.mask && root.mask.accelerator
                    onToggled: root.mask.accelerator = checked
                    ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "A separate download (about 1.2 GB) that makes both models faster and lets them use less memory.\nWorks on NVIDIA cards only."
                }
                Rectangle {
                    implicitWidth: nv.implicitWidth + 8; implicitHeight: 15; radius: 3; color: "#33471f"; border.color: "#76b900"
                    Text { id: nv; anchors.centerIn: parent; text: "Only NVIDIA"; color: "#b7e070"; font.pixelSize: 9 }
                }
            }

            // ---- the model is not here yet / its faster version
            Rectangle {
                Layout.fillWidth: true
                visible: !!root.mask && !root.usable
                implicitHeight: ask.implicitHeight + 16
                color: "#23272d"; border.color: "#3b4149"; radius: 3
                ColumnLayout {
                    id: ask
                    anchors { left: parent.left; right: parent.right; top: parent.top; margins: 8 }
                    spacing: 6
                    readonly property bool converting: !!root.mask && root.mask.askConvert !== ""
                    readonly property bool loading: !!root.mask && root.mask.downloading !== ""
                    Text {
                        objectName: "maskAskText"
                        Layout.fillWidth: true; wrapMode: Text.WordWrap; color: "#d8dbdf"; font.pixelSize: 11
                        text: !root.mask ? ""
                              : ask.converting ? "Make a faster version of " + root.mask.model.name + " too? It needs about half the memory and the mask is practically the same. Recommended for this card. It takes a few seconds."
                              : ask.loading ? "Downloading " + root.mask.model.name + "... " + Math.round(root.mask.downloaded * 100) + " %"
                              : root.mask.model.name + " is not on this computer yet. It is downloaded once (" + root.mask.model.size + "); after that it works without the internet."
                    }
                    ProgressBar { Layout.fillWidth: true; visible: ask.loading; value: root.mask ? root.mask.downloaded : 0 }
                    RowLayout {
                        visible: !ask.loading
                        spacing: 6
                        Small { objectName: "maskDownload"; visible: !ask.converting; text: "Download"; highlighted: true; onClicked: root.mask.download(root.mask.modelId) }
                        Small { objectName: "maskConvert"; visible: ask.converting; text: "Make it (recommended)"; highlighted: true; onClicked: root.mask.convert(true) }
                        Small { objectName: "maskKeepOriginal"; visible: ask.converting; text: "Use the original"; onClicked: root.mask.convert(false) }
                    }
                }
            }

            // ---- clicks and tracking
            Flow {
                Layout.fillWidth: true
                spacing: 4
                enabled: root.usable && root.nodeId !== ""
                Tool { objectName: "maskAdd"; kind: "maskPlus"; on: !root.subtract; tip: "Click what belongs to the object (Shift: the other way)"; onClicked: root.subtract = false }
                Tool { objectName: "maskSubtract"; kind: "maskMinus"; on: root.subtract; tip: "Click what does not belong to it (Shift: the other way)"; onClicked: root.subtract = true }
                Tool { objectName: "maskShow"; kind: "maskEye"; on: root.shown; tip: "Show the mask in colour over the picture"; onClicked: root.shown = !root.shown }
                Item { width: 8; height: 1 }
                Tool { objectName: "maskReverse"; kind: "trackReverse"; enabled: root.ready; tip: "Track back to the clip's start"; onClicked: root.track("reverse") }
                Tool { objectName: "maskStop"; kind: "trackStop"; enabled: root.running; tip: "Stop: what was tracked so far stays"; onClicked: root.mask.stop() }
                Tool { objectName: "maskBoth"; kind: "trackBoth"; enabled: root.ready; tip: "Track forward to the end and back to the start"; onClicked: root.track("both") }
                Tool { objectName: "maskForward"; kind: "trackForward"; enabled: root.ready; tip: "Track forward to the clip's end"; onClicked: root.track("forward") }
                Item { width: 8; height: 1 }
                Small { objectName: "maskClear"; text: "Clear"; enabled: root.has && !root.running; onClicked: { root.note = ""; root.mask.clear(root.clipId, root.nodeId) }
                        ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Remove the mask of this node" }
            }
            Text {
                objectName: "maskNote"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                font.pixelSize: 11
                color: root.note !== "" || root.has && !root.covered ? "#e8b04a" : "#aeb3b9"
                text: root.running ? "Tracking... " + Math.round(root.mask.progress * 100) + " %"
                      : root.note !== "" ? root.note
                      : root.nodeId === "" ? "Select a node."
                      : root.media.why ? root.media.why
                      : !root.inClip ? "Move the playhead into the clip."
                      : !root.usable ? "Then click the object in the picture."
                      : !root.has ? "Click the object in the picture. Click again on parts that are missing, until the mask is right."
                      : !root.covered ? "No mask on this frame: track, or click the object here too."
                      : root.m.to - root.m.from < 0.1 ? "Is the mask right? Add or take away with more clicks, then track."
                      : "Click where the mask is wrong, then track again from there."
            }

            // ---- where there is a mask, and the clicks
            Rectangle {
                id: strip
                objectName: "maskStrip"
                Layout.fillWidth: true
                implicitHeight: 26
                color: "#1a1c1f"; border.color: "#35383d"
                readonly property real a: root.media.path ? root.media.from : 0
                readonly property real b: root.media.path ? root.media.to : 1
                function px(s) { return 1 + (s - a) / Math.max(0.001, b - a) * (width - 2) }
                Rectangle {
                    visible: root.has
                    x: root.has ? strip.px(Math.max(strip.a, root.m.from)) : 0; width: root.has ? Math.max(2, strip.px(Math.min(strip.b, root.m.to)) - x) : 0
                    y: 9; height: 8; radius: 2; color: "#2b8fb5"
                }
                Repeater {
                    model: root.has ? root.m.points : []
                    delegate: Rectangle {
                        required property var modelData
                        x: strip.px(modelData.t) - 3; y: 10; width: 6; height: 6; rotation: 45
                        color: modelData.add ? "#4cd06c" : "#ff6a5e"
                    }
                }
                Rectangle { visible: root.inClip; x: strip.px(root.clipPosition); y: 1; width: 1; height: parent.height - 2; color: "#ff5a4a" }
                MouseArea {
                    anchors.fill: parent
                    enabled: !!root.media.path
                    function go(x) {
                        var d = root.media, s = d.from + Math.max(0, Math.min(1, x / width)) * (d.to - d.from)
                        root.timelineEngine.seek(Math.round((d.start + (Math.min(s, d.to - 0.02) - d.from) / d.speed) * 1000), true)
                    }
                    onPressed: function(e) { go(e.x) }
                    onPositionChanged: function(e) { if (pressed) go(e.x) }
                }
            }

            // ---- the finished mask
            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                enabled: root.has
                opacity: enabled ? 1 : 0.45
                ColourSlider {
                    objectName: "maskGrow"; Layout.fillWidth: true
                    label: "Shrink / Grow"; from: -50; to: 50; decimals: 0; value: root.m ? root.m.grow : 0; defaultValue: 0
                    onMoved: function(v) { root.set("grow", Math.round(v)) }
                    onTyped: function(v) { root.set("grow", Math.round(v)) }
                    onResetRequested: root.set("grow", 0)
                }
                ColourSlider {
                    objectName: "maskSoft"; Layout.fillWidth: true
                    label: "Softness"; from: 0; to: 100; decimals: 0; value: root.m ? root.m.soft : 0; defaultValue: 10
                    onMoved: function(v) { root.set("soft", Math.round(v)) }
                    onTyped: function(v) { root.set("soft", Math.round(v)) }
                    onResetRequested: root.set("soft", 10)
                }
            }
            RowLayout {
                enabled: root.has
                spacing: 10
                Check {
                    objectName: "maskFine"; text: "Fine edges"; checked: !!root.m && root.m.fine
                    onToggled: root.set("fine", checked)
                    ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Work out hair and thin parts from the full picture (ViTMatte). Takes longer."
                }
                Check { objectName: "maskInvert"; text: "Invert"; checked: !!root.m && root.m.invert; onToggled: root.set("invert", checked) }
            }
            Item { Layout.fillHeight: true }
        }
    }
}
