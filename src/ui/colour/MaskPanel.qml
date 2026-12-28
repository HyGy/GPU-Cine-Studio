import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// Object Mask palette: click an object in the picture, see its mask at once, correct
// it with more clicks. Following it through the clip comes next, so does its effect on
// the node.
Item {
    id: root
    property var mask: null              // MaskTask
    property var media: ({ why: "" })    // WindowTrackTask.media()
    property var timelineEngine: null
    property string clipId: ""
    property string nodeId: ""
    property real clipPosition: 0        // seconds in the media
    property bool inClip: false
    property string tool: "add"           // "add" | "subtract" | "delete" (a point)
    property bool shown: true

    readonly property var m: mask && nodeId !== "" ? (mask.revision, mask.mask(clipId, nodeId)) : null
    readonly property bool has: !!m && m.points.length > 0
    readonly property bool usable: !!mask && mask.modelReady
    readonly property var shot: has ? (mask.revision, mask.shotAt(clipId, nodeId, clipPosition)) : null
    readonly property bool busy: !!shot && mask.busy(clipId, nodeId, clipPosition)
    property string note: ""
    onClipIdChanged: note = ""
    onNodeIdChanged: note = ""
    onClipPositionChanged: note = ""
    onShotChanged: note = ""

    function manage() { ApplicationWindow.window.showAiModels(mask.model ? mask.model.modelId : "object-mask") }
    function set(name, value) { var o = {}; o[name] = value; mask.put(clipId, nodeId, o) }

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

            // ---- the model: only the choice; everything else is in Settings > AI > Models
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                ComboBox {
                    id: modelBox
                    objectName: "maskModel"
                    Layout.fillWidth: true
                    implicitHeight: 24
                    font.pixelSize: 11
                    enabled: count > 0
                    model: root.mask ? root.mask.models : []
                    readonly property int chosen: root.mask ? root.mask.models.indexOf(root.mask.model) : -1
                    currentIndex: chosen
                    displayText: root.usable ? root.mask.model.info.name : "No model is downloaded"
                    onActivated: function(i) {
                        root.mask.choose(root.mask.models[i].modelId)
                        currentIndex = Qt.binding(function() { return modelBox.chosen })
                        root.mask.again(root.clipId, root.nodeId, root.clipPosition)
                    }
                    delegate: ItemDelegate {
                        required property var modelData
                        required property int index
                        width: ListView.view ? ListView.view.width : 200
                        height: 26
                        highlighted: modelBox.highlightedIndex === index
                        contentItem: Text { text: modelData.info.name; color: "white"; font.pixelSize: 11 }
                    }
                }
                Small {
                    objectName: "maskModels"
                    text: "Models..."
                    onClicked: root.manage()
                    ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Settings > AI > Models: download, check and delete"
                }
            }

            // ---- clicks; tracking comes next
            Flow {
                Layout.fillWidth: true
                spacing: 4
                enabled: root.usable && root.nodeId !== ""
                Tool { objectName: "maskAdd"; kind: "maskPlus"; on: root.tool === "add"; tip: "Click what belongs to the object (Shift: the other way)"; onClicked: root.tool = "add" }
                Tool { objectName: "maskSubtract"; kind: "maskMinus"; on: root.tool === "subtract"; tip: "Click a part that should not be in the mask (Shift: the other way)"; onClicked: root.tool = "subtract" }
                Tool { objectName: "maskDelete"; kind: "maskDelete"; on: root.tool === "delete"; tip: "Click a + or - point to delete it, as if it had never been clicked"; onClicked: root.tool = "delete" }
                Tool { objectName: "maskShow"; kind: "maskEye"; on: root.shown; tip: "Show the mask in colour over the picture"; onClicked: root.shown = !root.shown }
                Item { width: 8; height: 1 }
                Tool { objectName: "maskReverse"; kind: "trackReverse"; enabled: false; tip: "Track back to the clip's start (not ready yet)" }
                Tool { objectName: "maskStop"; kind: "trackStop"; enabled: false; tip: "Stop" }
                Tool { objectName: "maskBoth"; kind: "trackBoth"; enabled: false; tip: "Track forward to the end and back to the start (not ready yet)" }
                Tool { objectName: "maskForward"; kind: "trackForward"; enabled: false; tip: "Track forward to the clip's end (not ready yet)" }
                Item { width: 8; height: 1 }
                Small { objectName: "maskClear"; text: "Clear"; enabled: root.has; onClicked: { root.note = ""; root.mask.clear(root.clipId, root.nodeId) }
                        ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Remove the mask of this node" }
            }
            Text {
                objectName: "maskNote"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                font.pixelSize: 11
                color: root.note !== "" || root.shot && root.shot.error || root.usable && root.has && !root.shot ? "#e8b04a" : "#aeb3b9"
                text: root.note !== "" ? root.note
                      : root.nodeId === "" ? "Select a node."
                      : root.media.why ? root.media.why
                      : !root.inClip ? "Move the playhead into the clip."
                      : !root.usable ? "Download a model first (Models...), then click the object in the picture."
                      : root.busy ? (root.shot.id ? "Looking closer..." : "Looking for the object...")
                      : root.shot && root.shot.error ? root.shot.error
                      : !root.has ? "Click the object in the picture: the whole of it is looked for."
                      : !root.shot ? "No mask on this frame: click the object here too."
                      : (root.shot.note ? "It " + root.shot.note + "\n" : "")
                        + "Is something missing? Click it. Is something too much? Click it with - (or with Shift). The x tool deletes a point."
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
                Repeater {                      // the pictures that have a mask
                    model: root.has ? root.m.shots : []
                    delegate: Rectangle {
                        required property var modelData
                        x: strip.px(modelData.t) - 1; y: 5; width: 3; height: 16; color: "#2b8fb5"
                    }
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
                    label: "Softness"; from: 0; to: 100; decimals: 0; value: root.m ? root.m.soft : 0; defaultValue: 0
                    onMoved: function(v) { root.set("soft", Math.round(v)) }
                    onTyped: function(v) { root.set("soft", Math.round(v)) }
                    onResetRequested: root.set("soft", 0)
                }
            }
            RowLayout {
                enabled: root.has
                spacing: 10
                Check { objectName: "maskInvert"; text: "Invert"; checked: !!root.m && root.m.invert; onToggled: root.set("invert", checked) }
            }
            Item { Layout.fillHeight: true }
        }
    }
}
