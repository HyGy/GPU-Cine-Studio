import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// Object Mask palette: click an object in the picture, see its mask at once, correct
// it with more clicks, follow it through the clip: the node changes only the object.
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
    readonly property bool canTrack: usable && has && !tracking && !refining && !media.why
    readonly property string problem: has && mask.trackProblem && mask.trackProblem.clip === clipId && mask.trackProblem.node === nodeId ? mask.trackProblem.text : ""

    readonly property var m: mask && nodeId !== "" ? (mask.revision, mask.mask(clipId, nodeId)) : null
    readonly property bool has: !!m && (m.points.length > 0 || m.layers.length > 0)
    readonly property bool usable: !!mask && mask.modelReady
    readonly property var shot: has ? (mask.revision, mask.shotAt(clipId, nodeId, clipPosition)) : null
    readonly property bool busy: !!shot && mask.busy(clipId, nodeId, clipPosition)
    readonly property bool tracking: !!mask && mask.tracking
    readonly property bool here: tracking && mask.job.clip === clipId && mask.job.node === nodeId
    readonly property bool tracked: has && (mask.revision, mask.trackedAt(clipId, nodeId, clipPosition)) !== ""
    // the parts that have a track, and the one that is growing
    readonly property var ranges: here ? (MaskTracker.progress, MaskTracker.ranges(MaskTracker.track)) : has ? (mask.revision, ObjectMask.ranges(m.layers.filter(function(l) { return l.t === undefined }).map(function(l) { return l.file }))) : []
    readonly property bool refining: !!mask && mask.refining
    // edges that were not finished (stopped, or the program was closed)
    readonly property bool unfinished: has && m.fine && !refining && !tracking && (mask.revision, mask.rough(clipId, nodeId)).length > 0
    property string note: ""
    Connections { target: root.mask; function onTrackDone(r) { root.note = r.message } }
    function track(direction) { note = mask.track(clipId, nodeId, media, clipPosition, direction) }
    onClipIdChanged: note = ""
    onNodeIdChanged: note = ""
    onClipPositionChanged: note = ""
    onShotChanged: note = ""

    function manage() { ApplicationWindow.window.showAiModels(mask.model ? mask.model.modelId : "object-mask") }
    function set(name, value, later) { note = mask.set(clipId, nodeId, name, value, later) }
    Binding { target: root.mask; property: "shown"; value: ({ clip: root.clipId, node: root.nodeId, t: root.clipPosition }); when: root.mask !== null }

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
                    model: root.mask ? root.mask.versions : []
                    readonly property int chosen: root.mask ? root.mask.version : -1
                    currentIndex: chosen
                    displayText: root.usable && chosen >= 0 ? root.mask.versions[chosen].name : "No model is downloaded"
                    onActivated: function(i) {
                        root.mask.choose(root.mask.versions[i])
                        currentIndex = Qt.binding(function() { return modelBox.chosen })
                        root.mask.again(root.clipId, root.nodeId, root.clipPosition)
                    }
                    delegate: ItemDelegate {
                        required property var modelData
                        required property int index
                        width: ListView.view ? ListView.view.width : 200
                        height: 26
                        highlighted: modelBox.highlightedIndex === index
                        contentItem: Text { text: modelData.name; color: "white"; font.pixelSize: 11 }
                    }
                }
                Small {
                    objectName: "maskModels"
                    text: "Models..."
                    onClicked: root.manage()
                    ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Settings > AI > Models: download, check and delete"
                }
            }

            // ---- clicks and tracking
            Flow {
                Layout.fillWidth: true
                spacing: 4
                enabled: root.usable && root.nodeId !== ""
                Tool { objectName: "maskAdd"; kind: "maskPlus"; on: root.tool === "add"; tip: "Click what belongs to the object (Shift: the other way)"; onClicked: root.tool = "add" }
                Tool { objectName: "maskSubtract"; kind: "maskMinus"; on: root.tool === "subtract"; tip: "Click a part that should not be in the mask (Shift: the other way)"; onClicked: root.tool = "subtract" }
                Tool { objectName: "maskDelete"; kind: "maskDelete"; on: root.tool === "delete"; tip: "Click a + or - point to delete it, as if it had never been clicked"; onClicked: root.tool = "delete" }
                Tool { objectName: "maskShow"; kind: "maskEye"; on: root.shown; tip: "Show the mask in colour over the picture"; onClicked: root.shown = !root.shown }
                Item { width: 8; height: 1 }
                Small { objectName: "maskBoth"; text: "Track Clip"; enabled: root.canTrack; onClicked: root.track("both")
                        ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Track the whole clip, forward and back (from any frame): what is missing is made" }
                Tool { objectName: "maskReverse"; kind: "trackReverse"; enabled: root.canTrack; tip: "Track back to the clip's start (from any frame)"; onClicked: root.track("reverse") }
                Tool { objectName: "maskForward"; kind: "trackForward"; enabled: root.canTrack; tip: "Track forward to the clip's end (from any frame)"; onClicked: root.track("forward") }
                Tool { objectName: "maskStop"; kind: "trackStop"; enabled: root.tracking || root.refining; tip: "Stop: what is done so far stays"; onClicked: { MaskTracker.stop(); MaskEdges.stop() } }
                Item { width: 8; height: 1 }
                Small { objectName: "maskClear"; text: "Clear"; enabled: root.has && !root.here; onClicked: { root.note = root.mask.clear(root.clipId, root.nodeId) }
                        ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Remove the mask of this node" }
            }
            Text {
                objectName: "maskNote"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                font.pixelSize: 11
                color: root.note !== "" || root.problem !== "" || root.shot && root.shot.error || root.usable && root.has && !root.shot && !root.tracked ? "#e8b04a" : "#aeb3b9"
                text: root.here ? "Tracking: you can go on working meanwhile. The square button stops it."
                      : root.note !== "" ? root.note
                      : root.refining ? "Refining the edges: you can go on working meanwhile. The square button stops it."
                      : root.problem !== "" ? "The tracking broke off. " + root.problem
                      : root.has && root.mask.edgeNote !== "" ? root.mask.edgeNote
                      : root.nodeId === "" ? "Select a node."
                      : root.media.why ? root.media.why
                      : !root.inClip ? "Move the playhead into the clip."
                      : !root.usable ? "Download a model first (Models...), then click the object in the picture."
                      : root.busy ? (root.shot.look ? "Looking closer..." : "Looking for the object...")
                      : root.shot && root.shot.error ? root.shot.error
                      : !root.has ? "Click the object in the picture: the whole of it is looked for."
                      : !root.shot && root.tracked ? "Tracked. If it is wrong here, click what is missing, or with - what is too much, then track on from here."
                      : !root.shot ? "No mask on this frame. Track Clip goes on from the nearest frame that has one; or click the object here too."
                      : (root.shot.note ? "It " + root.shot.note + "\n" : "")
                        + "Is something missing? Click it. Is something too much? Click it with - (or with Shift). When it is right, click Track Clip."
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
                Repeater {                      // the tracked parts
                    model: root.ranges
                    delegate: Rectangle {
                        required property var modelData
                        objectName: "maskRange"
                        x: strip.px(Math.max(strip.a, modelData.from)); y: 8; height: 10; color: "#1f5f78"
                        width: Math.max(1, strip.px(Math.min(strip.b, modelData.to)) - x)
                        visible: modelData.to > strip.a && modelData.from < strip.b
                    }
                }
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
                    onMoved: function(v) { root.set("grow", Math.round(v), true) }
                    onTyped: function(v) { root.set("grow", Math.round(v)) }
                    onResetRequested: root.set("grow", 0)
                }
                ColourSlider {
                    objectName: "maskSoft"; Layout.fillWidth: true
                    label: "Softness"; from: 0; to: 100; decimals: 0; value: root.m ? root.m.soft : 0; defaultValue: 0
                    onMoved: function(v) { root.set("soft", Math.round(v), true) }
                    onTyped: function(v) { root.set("soft", Math.round(v)) }
                    onResetRequested: root.set("soft", 0)
                }
            }
            RowLayout {
                enabled: root.has
                spacing: 10
                Check { objectName: "maskInvert"; text: "Invert"; checked: !!root.m && root.m.invert; onToggled: root.set("invert", checked) }
                Check {
                    id: fineBox
                    objectName: "maskFine"; text: "Fine edges"
                    checked: !!root.m && root.m.fine
                    onToggled: { root.note = root.mask.setFine(root.clipId, root.nodeId, checked); checked = Qt.binding(function() { return !!root.m && root.m.fine }) }
                    ToolTip.visible: hovered; ToolTip.delay: 500
                    ToolTip.text: "Hair, fur and blurred edges: a second model (ViTMatte) goes along the edge of every mask, once"
                }
                Small {
                    objectName: "maskFineGoOn"; text: "Go on"; visible: root.unfinished
                    onClicked: root.note = root.mask.refine(root.clipId, root.nodeId)
                    ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Some frames have no fine edges yet"
                }
            }
            Item { Layout.fillHeight: true }
        }
    }
}
