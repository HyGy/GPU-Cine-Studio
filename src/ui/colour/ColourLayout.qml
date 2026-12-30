import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
import "../editing"
import "GradeKeys.js" as GK
import "GradeGraph.js" as GG
import "PictureTurn.js" as PT

// The Colour tab (EditingWorkspace layoutMode "colour"). The regular
// TimelinePanel is NOT shown here - it is parked in a hidden slot; the tab
// only navigates (mini-timeline + thumbnail strip) and grades (node editor +
// inspector). Layout:
// DaVinci Resolve's arrangement:
//   top:    program monitor (reparented into monitorSlot) | node graph editor
//   middle: thumbnail strip, the thin mini-timeline under it
//   bottom: the palette bar (its icons switch the panel under them), then
//           Primaries | Curves / Qualifier / Window / Key | Keyframes / Scopes
// Splitter positions are remembered app-wide (Backend.setSetting "colour/...").
Item {
    id: root

    property var timelinePanel: null
    property var timelineEngine: null
    property var formatTimecode: null
    property bool active: false
    property var projectMonitor: null
    property alias monitorSlot: monitorSlot
    property alias staticStore: staticStore
    property alias windowOverlay: windowOverlay
    property alias clipList: clipList
    property alias nodeEditor: nodeEditor
    property alias nodeInspector: nodeInspector
    property alias curvesInspector: curvesInspector
    property alias thumbnailStrip: thumbnailStrip
    property alias miniTimeline: miniTimeline
    property alias gradeOps: ops
    property alias scopePanel: scopePanel
    property alias galleryPanel: galleryPanel
    property alias gradeKeyframes: gradeKeyframes
    property alias keyframePanel: keyframePanel
    property alias paletteBar: paletteBar
    property var timelineStore: null

    // What the tab grades: the selected clip, or the finished picture of the whole
    // timeline (Resolve's Clip / Timeline switch at the top of the node editor)
    property bool wholeTimeline: false
    readonly property string clipId: !timelinePanel ? "" : wholeTimeline ? timelinePanel.timelineGradeId : timelinePanel.selectedClipId
    // a clip on a locked track can be looked at, not graded
    readonly property string lockedTrack: timelinePanel && timelinePanel.lockedClipIds.has(clipId)
                                          ? timelinePanel.lockedTrackOfClip(clipId) : ""
    readonly property string clipName: {
        if (!timelinePanel || clipId === "") return ""
        if (wholeTimeline) return "Timeline"
        var row = timelinePanel.findClipRowById(clipId)
        return row < 0 ? "" : timelinePanel.clipsModel.get(row).itemName
    }

    // The thumbnailer's disk cache lives in the project's cache folder.
    Binding {
        target: ClipThumbs
        property: "cacheDir"
        value: Backend.cacheManager.cacheDir ? Backend.cacheManager.cacheDir + "/thumbs" : ""
    }

    // Qualifier / Window values: in the selected clip's grade (staged edits,
    // one undo step per run of changes - see ColourStaticStore)
    GradeKeyframes {
        id: gradeKeyframes
        timelinePanel: root.timelinePanel
        timelineEngine: root.timelineEngine
        ops: ops
        store: staticStore
        clipId: root.clipId
        active: root.active
    }
    ColourStaticStore {
        id: staticStore
        keys: gradeKeyframes
        timelinePanel: root.timelinePanel
        timelineEngine: root.timelineEngine
    }
    Connections {
        target: root.timelinePanel
        function onAboutToUndoRedo() { staticStore.flush() }
    }


    // the selected node's windows over the monitor picture, while the Window palette is shown
    // Where the selected clip's own picture lands on the monitor (its Position and Zoom / fit on the
    // canvas, TimelineEngine::clipPlacement): the node's input picture - what the qualifier / windows
    // select from and the Highlight shows - is the clip's whole frame, so the overlays follow it.
    property var placement: ({ ok: false })
    function refreshPlacement() {
        var p = root.timelineEngine && root.clipId !== "" ? root.timelineEngine.clipPlacement(root.clipId) : null
        if (!p || !p.ok) p = { ok: false }
        if (JSON.stringify(p) !== JSON.stringify(placement)) placement = p
        refreshTurn()
    }
    // Where Flip and Rotate put the selected node's input picture: {before, after} of ObjectLinks.turns
    property var turn: ({ before: PT.NONE, after: PT.NONE })
    readonly property bool turned: PT.some(turn.after)
    function refreshTurn() {
        var t = { before: PT.NONE, after: PT.NONE }
        if (root.active && root.clipId !== "") {
            var list = root.timelinePanel.clipEffects(root.clipId), p = staticStore.pending
            var g = (p && p.clipId === root.clipId ? staticStore.gradeWith(p) : null) || root.timelinePanel.clipGrade(root.clipId) || { nodes: [] }
            if (/"type":"(flip|rotate)"/.test(JSON.stringify([list, g.nodes]))) {
                var s = root.timelinePanel.pictureSize(root.clipId)
                t = ObjectLinks.turns(list, g, nodeEditor.selectedNodeId, [gradeKeyframes.time], s.w, s.h)[0]
            }
        }
        if (JSON.stringify(t) !== JSON.stringify(turn)) turn = t
    }
    Connections { target: gradeKeyframes; function onTimeChanged() { root.refreshTurn() } }
    Timer { interval: 200; repeat: true; running: root.active && root.clipId !== ""; triggeredOnStart: true
            onTriggered: root.refreshPlacement() }
    readonly property rect monitorPic: root.projectMonitor ? root.projectMonitor.pictureRect : Qt.rect(0, 0, 0, 0)
    readonly property rect placedRect: {
        var pic = monitorPic, p = placement
        if (!p.ok || !(p.canvasWidth > 0) || !(p.canvasHeight > 0)) return pic
        var sx = pic.width / p.canvasWidth, sy = pic.height / p.canvasHeight
        return Qt.rect(pic.x + p.x * sx, pic.y + p.y * sy, p.width * sx, p.height * sy)
    }
    readonly property rect placedOnMonitor: Qt.rect(placedRect.x - monitorPic.x, placedRect.y - monitorPic.y, placedRect.width, placedRect.height)
    // the overlays drawn on the picture never spill outside the canvas
    Item {
        id: pictureClip
        objectName: "colourPictureClip"
        parent: root.projectMonitor ? root.projectMonitor.overlayLayer : root
        x: root.monitorPic.x; y: root.monitorPic.y; width: root.monitorPic.width; height: root.monitorPic.height
        clip: true
        z: 1
    }

    WindowOverlay {
        id: windowOverlay
        objectName: "windowOverlay"
        parent: root.projectMonitor ? root.projectMonitor.overlayLayer : root
        anchors.fill: parent
        visible: root.active && (root.middleShown === "window" || root.middleShown === "tracker") && curvesInspector.selects
        enabled: visible && root.lockedTrack === ""
        store: staticStore
        clipId: root.clipId
        nodeId: curvesInspector.selects ? nodeEditor.selectedNodeId : ""
        pic: root.placedRect
        transform: Matrix4x4 { matrix: PT.matrix(root.turn.after, root.placedRect) }
    }

    // ---- Qualifier picker on the monitor + Highlight view (src/core/ColourMatte.h) ----
    property alias pickOverlay: pickOverlay
    property alias qualifierPaths: pathCanvas
    property alias highlightImage: highlightImage
    property string highlightMode: ""            // "" | "colour" | "bw"
    readonly property string matteNode: curvesInspector.selects ? nodeEditor.selectedNodeId : ""
    Binding { target: Matte; property: "engine"; value: root.timelineEngine }
    // The picker and the Highlight sample the selected node's INPUT (Resolve):
    // the grade element posts it while the Qualifier or Key palette or a Highlight is up,
    // with the node's key (the Key palette's preview).
    readonly property bool probeWanted: root.active && root.matteNode !== ""
                                        && (root.middleShown === "qualifier" || root.middleShown === "key" || root.highlightMode !== "" || root.pointTool !== "")
    // the automatic colour looks at the input of ITS node when there is one already
    readonly property string probeNode: autoNode !== "" ? autoNode : matteNode
    readonly property string probeKey: probeWanted ? root.clipId + "\n" + root.probeNode : ""
    onProbeKeyChanged: Matte.setProbe(probeWanted ? root.clipId : "", probeWanted ? root.probeNode : "")
    function updateHighlight() {
        var on = root.active && root.highlightMode !== "" && root.matteNode !== ""
        Matte.setHighlight(on ? root.highlightMode : "",
                           on ? staticStore.qualifier(root.clipId, root.matteNode) : ({}),
                           on ? staticStore.windows(root.clipId, root.matteNode) : [])
    }
    onHighlightModeChanged: updateHighlight()
    onMatteNodeChanged: { staticStore.flush(); updateHighlight() }
    onClipIdChanged: { staticStore.flush(); updateHighlight() }
    onActiveChanged: updateHighlight()
    Connections { target: staticStore; function onRevisionChanged() { if (root.highlightMode !== "") root.updateHighlight() } }

    Item {                       // a turned picture ends where the clip's picture ends
        id: turnedClip
        parent: pictureClip
        readonly property bool on: root.turned && highlightImage.probe
        x: on ? root.placedOnMonitor.x : 0; y: on ? root.placedOnMonitor.y : 0
        width: on ? root.placedOnMonitor.width : parent.width; height: on ? root.placedOnMonitor.height : parent.height
        clip: on
    }
    Image {
        id: highlightImage
        objectName: "highlightImage"
        parent: turnedClip
        // the probe picture is the clip's own frame: placed like the clip; the monitor-frame fallback
        // (no probe yet) covers the whole picture
        readonly property bool probe: (Matte.revision, Matte.usingProbe())
        readonly property rect pic: probe ? root.placedRect : root.monitorPic
        // whole pixels, one pixel over each edge: no seam of the picture under it at fractional edges
        x: Math.floor(pic.x - root.monitorPic.x) - 1 - turnedClip.x; y: Math.floor(pic.y - root.monitorPic.y) - 1 - turnedClip.y
        width: Math.ceil(pic.x + pic.width) - Math.floor(pic.x) + 2; height: Math.ceil(pic.y + pic.height) - Math.floor(pic.y) + 2
        transform: Matrix4x4 { matrix: PT.matrix(turnedClip.on ? root.turn.after : PT.NONE, Qt.rect(0, 0, highlightImage.width, highlightImage.height)) }
        visible: Matte.mode !== "" && root.active
        cache: false
        smooth: true
        source: visible ? "image://matte/" + Matte.revision : ""
    }

    // the qualifier picker tools on the picture, while the Qualifier palette is shown
    MouseArea {
        id: pickOverlay
        objectName: "pickOverlay"
        parent: pictureClip
        // picks in the clip's own frame (the node input the picker samples)
        readonly property rect pic: root.placedRect
        x: pic.x - root.monitorPic.x; y: pic.y - root.monitorPic.y; width: pic.width; height: pic.height
        transform: Matrix4x4 { matrix: PT.matrix(root.turn.after, Qt.rect(0, 0, pickOverlay.width, pickOverlay.height)) }
        // a picker tool chosen (clicking the lit tool again or Esc turns picking off)
        readonly property string tool: root.matteNode !== "" ? (staticStore.revision, staticStore.qualifier(root.clipId, root.matteNode).tool || "") : ""
        visible: root.active && root.middleShown === "qualifier" && root.matteNode !== "" && tool !== ""
        enabled: visible
        Shortcut {
            sequence: "Esc"
            enabled: pickOverlay.visible && !pointOverlay.visible
            onActivated: staticStore.setQualifier(root.clipId, root.matteNode, "tool", "")
        }
        cursorShape: Qt.CrossCursor
        property var stroke: []
        property int picks: 0
        // 3D: the key is followed while the line is drawn; Alt / Ctrl takes colours out
        property var before: null                    // the qualifier without this line
        property bool minus: false
        property string modeBefore: ""
        readonly property bool in3d: visible && staticStore.qualifier(root.clipId, root.matteNode).mode === "3d"
        function norm(m) { return [Math.max(0, Math.min(1, m.x / width)), Math.max(0, Math.min(1, m.y / height))] }
        function apply(live) {
            var q = before
            var t = q.mode === "3d" && minus ? "pickerMinus" : q.tool
            staticStore.applyQualifier(root.clipId, root.matteNode, Matte.pick(q, stroke, t), live)
        }
        Timer { id: followTimer; interval: 60; onTriggered: if (pickOverlay.pressed && pickOverlay.before) pickOverlay.apply(true) }
        function done() {
            followTimer.stop()
            staticStore.held = false
            if (before && before.mode === "3d" && nodeInspectorQualifier.autoBw) root.highlightMode = modeBefore
            before = null
            stroke = []; strokeCanvas.requestPaint()
        }
        onPressed: function(m) {
            staticStore.flush()
            before = staticStore.qualifier(root.clipId, root.matteNode)
            minus = (m.modifiers & (Qt.AltModifier | Qt.ControlModifier)) !== 0 || before.tool === "pickerMinus"
            stroke = [norm(m)]; strokeCanvas.requestPaint()
            if (before.mode !== "3d") return
            staticStore.held = true
            modeBefore = root.highlightMode
            if (nodeInspectorQualifier.autoBw) root.highlightMode = "bw"
            followTimer.start()
        }
        onPositionChanged: function(m) {
            if (!pressed) return
            var s = stroke; s.push(norm(m)); stroke = s; strokeCanvas.requestPaint()
            if (before && before.mode === "3d" && !followTimer.running) followTimer.start()
        }
        onReleased: {
            if (before) apply(false)
            done()
            picks++
        }
        onCanceled: { if (before && before.mode === "3d") staticStore.cancel(); done() }
        Canvas {                                   // the stroke while dragging
            id: strokeCanvas
            anchors.fill: parent
            onPaint: {
                var c = getContext("2d"); c.reset()
                root.drawPath(c, pickOverlay.stroke, width, height,
                              !pickOverlay.before || pickOverlay.before.mode !== "3d" ? "rgba(255,255,255,0.85)" : pickOverlay.minus ? "#ff4a3d" : "#3da0ff")
            }
        }
    }
    function drawPath(c, s, w, h, colour) {
        if (!s || s.length < 1) return
        c.strokeStyle = colour; c.fillStyle = colour; c.lineWidth = 1.5
        c.beginPath(); c.moveTo(s[0][0] * w, s[0][1] * h)
        for (var i = 1; i < s.length; i++) c.lineTo(s[i][0] * w, s[i][1] * h)
        c.stroke()
        if (s.length === 1) { c.beginPath(); c.arc(s[0][0] * w, s[0][1] * h, 3, 0, 2 * Math.PI); c.fill() }
    }
    // 3D qualifier, Show Paths: the lines in the strokes list, blue = added, red = taken out
    readonly property var nodeInspectorQualifier: curvesInspector.qualifierPanel
    Canvas {
        id: pathCanvas
        objectName: "qualifierPaths"
        parent: pictureClip
        x: pickOverlay.x; y: pickOverlay.y; width: pickOverlay.width; height: pickOverlay.height
        transform: Matrix4x4 { matrix: PT.matrix(root.turn.after, Qt.rect(0, 0, pathCanvas.width, pathCanvas.height)) }
        readonly property var q: root.active && root.middleShown === "qualifier" && root.matteNode !== "" ? staticStore.qualifier(root.clipId, root.matteNode) : null
        readonly property var lines: q && q.mode === "3d" ? q.d3.strokes : []
        visible: lines.length > 0 && nodeInspectorQualifier.showPaths && root.highlightMode === ""
        onLinesChanged: requestPaint()
        onVisibleChanged: requestPaint()
        onWidthChanged: requestPaint()
        onPaint: {
            var c = getContext("2d"); c.reset()
            lines.forEach(function(s) { if (s.on !== false) root.drawPath(c, s.points, width, height, s.sub ? "#ff4a3d" : "#3da0ff") })
        }
    }

    // ---- Gallery: a still beside the current picture (src/core/StillGallery.h) ----
    Binding { target: Stills; property: "engine"; value: root.timelineEngine }
    property bool galleryOpen: String(Backend.getSetting("colour/galleryOpen", false)) === "true"
    function toggleGallery() { galleryOpen = !galleryOpen; Backend.setSetting("colour/galleryOpen", galleryOpen) }
    StillCompare {
        id: stillCompare
        objectName: "stillCompare"
        parent: pictureClip
        z: 5
        active: root.active
    }
    Shortcut {
        sequence: "Esc"
        enabled: stillCompare.visible && !pickOverlay.visible && !pointOverlay.visible && galleryPanel.editingId === ""
        onActivated: Stills.compareId = ""
    }
    // What belongs to a still taken now: the selected clip when the playhead is
    // in it, else the one under the playhead.
    function stillInfo() {
        staticStore.flush()
        var sec = timelineEngine ? timelineEngine.position / 1000 : 0
        var t = clipId !== "" ? timelinePanel.clipTiming(clipId) : null
        var id = t && sec >= t.startTime - 0.001 && sec < t.startTime + t.durationSeconds ? clipId : ""
        if (id === "" && !wholeTimeline) {
            var i = clipList.indexAt(sec)
            id = i >= 0 ? clipList.model.get(i).clipId : ""
        }
        var row = id !== "" ? timelinePanel.findClipRowById(id) : -1
        var it = timelineStore ? timelineStore.activeItem() : null
        // a keyframed grade: the still keeps what the picture shows (Resolve's default too)
        var g = id !== "" ? timelinePanel.clipGrade(id) : null
        if (g && GK.has(g)) { var ct = timelinePanel.clipTiming(id); g = GK.resolveGrade(g, ct.sourceOffset + (sec - ct.startTime) * ct.speed) }
        return { clipName: row >= 0 ? timelinePanel.clipsModel.get(row).itemName : wholeTimeline ? "Timeline" : "", timeline: it ? it.name : "",
                 timecode: formatTimecode ? formatTimecode(sec * 1000) : "", grade: g }
    }

    // Black / white point picker (Lift / Gain header): one click on the picture, in the node's INPUT
    // picture like the qualifier picker; over every other overlay while it is on
    readonly property string pointTool: nodeInspector.pointTool
    property alias pointOverlay: pointOverlay
    readonly property string pointKey: root.active + "\n" + root.clipId + "\n" + root.matteNode
    onPointKeyChanged: nodeInspector.pointTool = ""     // another clip / node / tab: picking ends
    MouseArea {
        id: pointOverlay
        objectName: "pointOverlay"
        parent: pictureClip
        z: 10
        readonly property rect pic: root.placedRect
        x: pic.x - root.monitorPic.x; y: pic.y - root.monitorPic.y; width: pic.width; height: pic.height
        visible: root.active && root.matteNode !== "" && ["", "auto", "ai"].indexOf(root.pointTool) < 0
        enabled: visible
        cursorShape: Qt.CrossCursor
        hoverEnabled: true
        property var at: null
        property int tries: 0
        onVisibleChanged: { at = null; readout = null; waitProbe.stop() }
        // the colour under the pointer, 0..255 (Resolve shows it beside the tool)
        property var readout: null
        function inNode(x, y) { return PT.point(PT.inverse(root.turn.after), x / width, y / height) }
        function read() {
            var p = inNode(mouseX, mouseY), s = containsMouse ? Matte.sample(p[0], p[1], 2) : null
            readout = s && s.ok && Matte.usingProbe() ? [s.r, s.g, s.b].map(function(v) { return Math.round(v * 255) }) : null
        }
        onPositionChanged: read()
        onExited: readout = null
        Timer { interval: 150; repeat: true; running: pointOverlay.containsMouse && pointOverlay.readout === null; onTriggered: pointOverlay.read() }
        Rectangle {                          // the tool's mark at the cross
            visible: pointOverlay.containsMouse
            x: pointOverlay.mouseX + 6; y: pointOverlay.mouseY + 6; width: 7; height: 7; radius: 3.5
            color: root.pointTool === "black" ? "#000000" : "#ffffff"; border.color: "#808080"
        }
        Rectangle {
            objectName: "pointReadout"
            visible: pointOverlay.readout !== null
            readonly property string text: pointOverlay.readout ? pointOverlay.readout.join(" ") : ""
            width: rgbRow.width + 14; height: 22; radius: 3
            x: pointOverlay.mouseX + 18 + width > pointOverlay.width ? pointOverlay.mouseX - width - 12 : pointOverlay.mouseX + 18
            y: pointOverlay.mouseY + 18 + height > pointOverlay.height ? pointOverlay.mouseY - height - 8 : pointOverlay.mouseY + 18
            color: "#e0202226"; border.color: "#5a5e64"
            Row {
                id: rgbRow
                anchors.centerIn: parent
                spacing: 8
                Repeater {
                    model: [["R", "#ff6b63"], ["G", "#5fd36f"], ["B", "#7f94ff"]]
                    delegate: Text {
                        required property var modelData
                        required property int index
                        text: modelData[0] + " " + (pointOverlay.readout ? pointOverlay.readout[index] : ""); color: modelData[1]; font.pixelSize: 12
                    }
                }
            }
        }
        onClicked: function(m) { at = inNode(m.x, m.y); tries = 0; pick() }
        // the node's input picture may still be on its way right after the tool was chosen
        function pick() {
            var s = Matte.sample(at[0], at[1], 2)
            if (s.ok && Matte.usingProbe()) {
                nodeInspector.applyPoint(root.pointTool, [s.r, s.g, s.b])
                nodeInspector.pointTool = ""
            } else if (++tries < 20) {
                waitProbe.restart()
            }
        }
        Timer { id: waitProbe; interval: 100; onTriggered: if (pointOverlay.at) pointOverlay.pick() }
        Shortcut {
            sequence: "Esc"
            enabled: pointOverlay.visible
            onActivated: nodeInspector.pointTool = ""
        }
    }

    // The A button of the Primaries: as soon as the node's input picture is here
    Timer {
        interval: 50; repeat: true
        running: root.pointTool === "auto"
        property int tries: 0
        onRunningChanged: tries = 0
        onTriggered: {
            var l = root.matteNode !== "" ? Matte.levels() : { ok: false }
            if (l.ok && Matte.usingProbe()) nodeInspector.applyAuto(l)
            else if (root.matteNode !== "" && ++tries < 40) return
            nodeInspector.pointTool = ""
        }
    }

    // Its AI modes: the picture goes to the model, the LUT it makes to a node before the selected one
    property string autoNode: ""
    Timer {
        interval: 50; repeat: true
        running: root.pointTool === "ai"
        property int tries: 0
        onRunningChanged: { tries = 0; root.autoNode = running && root.matteNode !== "" ? ops.autoNodeBefore(root.matteNode) : "" }
        onTriggered: {
            if (root.matteNode === "") { nodeInspector.pointTool = ""; return }
            if (!(Matte.sample(0.5, 0.5, 0).ok && Matte.usingProbe())) {
                if (++tries >= 100) { nodeInspector.sayAuto("There is no picture of this node."); nodeInspector.pointTool = "" }
                return
            }
            root.runAuto(nodeInspector.autoMethod, root.clipId, root.matteNode, root.autoNode)
            nodeInspector.pointTool = ""
        }
    }
    function runAuto(method, clip, node, auto) {
        AutoColour.run(method.id, root.clipName, function(r) {
            if (!r.ok) { nodeInspector.sayAuto(r.message); return }
            if (root.clipId !== clip || !ops.node(node)) { nodeInspector.sayAuto("Another clip is selected: the LUT is in the Gallery."); return }
            if (!ops.putAutoLut(node, ops.node(auto) ? auto : "", r.file, method.name)) { nodeInspector.sayAuto("The node could not be added: the LUT is in the Gallery."); return }
            nodeInspector.refresher.flush()
            if (r.note) nodeInspector.sayAuto(r.note)
        })
    }

    // The same for any clip, asked for by an AI (the tool auto_colour)
    property alias autoTask: autoTask
    AutoColourTask {
        id: autoTask
        timelinePanel: root.timelinePanel
        timelineEngine: root.timelineEngine
        onPictureTaken: if (root.probeWanted) Matte.setProbe(root.clipId, root.probeNode)
    }

    // the Tracker palette's work, for any clip (also the tool track_window)
    property alias trackTask: trackTask
    property var objectTask: null       // ObjectTask: the objects of the recordings
    signal objectEditRequested(string objectId, real seconds)       // in Logging, of the shown clip's recording
    WindowTrackTask {
        id: trackTask
        timelinePanel: root.timelinePanel
        store: staticStore
    }

    // the Object Mask palette: the mask over the picture
    property alias maskOverlay: maskOverlay
    MaskOverlay {
        id: maskOverlay
        objectName: "maskOverlay"
        readonly property var panel: curvesInspector.maskPanel
        parent: root.projectMonitor ? root.projectMonitor.overlayLayer : root
        anchors.fill: parent
        visible: root.active && root.middleShown === "mask" && curvesInspector.selects && panel.inClip && panel.object !== null
        clicks: false
        enabled: false
        mask: root.objectTask
        look: panel.m
        clipId: visible ? panel.file : ""
        nodeId: visible ? panel.object.id : ""
        clipPosition: panel.clipPosition
        shown: panel.shown
        pic: root.placedRect
        transform: Matrix4x4 { matrix: PT.matrix(PT.times(root.turn.after, PT.inverse(root.turn.before)), root.placedRect) }
    }

    // Highlight switch at the monitor's top right (Resolve: the viewer's highlight button), Colour tab only
    Row {
        objectName: "highlightButtons"
        // in the monitor header (Colour tab): always shown there, usable only with a node that selects
        // selected - they show THAT node's qualifier / window selection
        parent: root.projectMonitor ? root.projectMonitor.headerRightSlot : root
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        spacing: 2
        visible: root.active
        enabled: root.matteNode !== ""
        Repeater {
            model: [["", "Off"], ["colour", "Highlight"], ["bw", "Matte B/W"]]
            delegate: Rectangle {
                required property var modelData
                objectName: "highlight_" + (modelData[0] === "" ? "off" : modelData[0])
                readonly property bool on: root.highlightMode === modelData[0]
                width: hlText.implicitWidth + 14; height: 20; radius: 3
                color: on && enabled ? "#3a6ea5" : "#2a2c30"
                border.color: enabled ? "#4c5056" : "#383b40"
                Text { id: hlText; anchors.centerIn: parent; text: modelData[1]; color: parent.enabled ? "#e8eaed" : "#6d6f73"; font.pixelSize: 11 }
                MouseArea {
                    id: hlMa
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: root.highlightMode = modelData[0]
                }
                ToolTip.visible: hlMa.containsMouse && !parent.enabled; ToolTip.delay: 500
                ToolTip.text: "Select a corrector node: these show its qualifier / window selection"
            }
        }
    }

    GradeOps {
        id: ops
        timelinePanel: root.timelinePanel
        clipId: root.clipId
    }

    ColourClipList {
        id: clipList
        timelinePanel: root.timelinePanel
        timelineEngine: root.timelineEngine
        active: root.active
    }

    // ---- the panels of the bottom row ----
    // right: "keyframes" | "scopes"; the keyframe editor can be wide: then one panel is left beside it
    property string rightPalette: String(Backend.getSetting("colour/rightPalette", "scopes")) === "keyframes" ? "keyframes" : "scopes"
    function showRight(kind) { rightPalette = kind; Backend.setSetting("colour/rightPalette", kind) }
    property bool keyframesWide: String(Backend.getSetting("colour/keyframesWide", false)) === "true"
    function toggleKeyframesWide() { keyframesWide = !keyframesWide; Backend.setSetting("colour/keyframesWide", keyframesWide) }
    readonly property bool wideRight: rightPalette === "keyframes" && keyframesWide
    property bool wideShowsMiddle: false            // which one is left: Primaries or the middle panel
    function showMiddle(kind) { curvesInspector.paletteKind = kind; Backend.setSetting("colour/middlePalette", kind) }
    function openPalette(kind) {
        if (wideRight) wideShowsMiddle = kind !== "primaries"
        if (kind !== "primaries") showMiddle(kind)
    }
    // the middle palette on the screen ("" = none)
    readonly property string middleShown: wideRight && !wideShowsMiddle ? "" : curvesInspector.paletteKind
    Shortcut { sequence: "["; enabled: root.active && keyframePanel.keyCount > 0; onActivated: gradeKeyframes.jump(keyframePanel.mode === "color" ? nodeEditor.selectedNodeId : "", -1) }
    Shortcut { sequence: "]"; enabled: root.active && keyframePanel.keyCount > 0; onActivated: gradeKeyframes.jump(keyframePanel.mode === "color" ? nodeEditor.selectedNodeId : "", 1) }
    Shortcut { sequence: "Ctrl+["; enabled: root.active && root.lockedTrack === ""; onActivated: keyframePanel.addHere(false) }
    Shortcut { sequence: "Ctrl+]"; enabled: root.active && root.lockedTrack === ""; onActivated: keyframePanel.addHere(true) }
    Shortcut { sequence: "Alt+]"; enabled: root.active && root.lockedTrack === "" && keyframePanel.keyCount > 0; onActivated: keyframePanel.removeHere() }

    // ---- remembered splitter sizes ----
    // a number: after a restart the settings file gives text ("344" + 34 = "34434")
    function saved(key) { return Number(Backend.getSetting("colour/" + key, 0)) || 0 }
    function remember(key, v) { if (v > 0) Backend.setSetting("colour/" + key, Math.round(v)) }

    SplitView {
        id: vsplit
        anchors { left: parent.left; right: parent.right; top: parent.top; bottom: parent.bottom }
        orientation: Qt.Vertical
        onResizingChanged: if (!resizing) root.remember("paletteHeight", bottomRow.height)

        // monitor | node editor
        SplitView {
            id: topRow
            SplitView.minimumHeight: 200
            SplitView.fillHeight: true      // the monitor row takes what the rows below leave
            orientation: Qt.Horizontal
            onResizingChanged: if (!resizing) {
                root.remember("nodeEditorWidth", nodeEditor.width)
                if (root.galleryOpen) root.remember("galleryWidth", galleryPanel.width)
            }

            GalleryPanel {
                id: galleryPanel
                objectName: "galleryPanel"
                visible: root.galleryOpen
                SplitView.minimumWidth: 150
                SplitView.maximumWidth: 420
                SplitView.preferredWidth: root.saved("galleryWidth") || 170
                timelinePanel: root.timelinePanel
                gradeOps: ops
                takeInfo: root.stillInfo
                nodeEditor: nodeEditor
            }
            Item {
                SplitView.minimumWidth: 410
                SplitView.fillWidth: true
                CollapseBar {
                    id: galleryBar
                    objectName: "galleryBar"
                    anchors { left: parent.left; top: parent.top; bottom: parent.bottom }
                    what: "Gallery"
                    collapsed: !root.galleryOpen
                    onToggled: root.toggleGallery()
                }
                Item {
                    id: monitorSlot
                    objectName: "colourMonitorSlot"
                    anchors { left: galleryBar.right; right: parent.right; top: parent.top; bottom: parent.bottom }
                }
            }
            NodeEditor {
                id: nodeEditor
                objectName: "nodeEditor"
                SplitView.minimumWidth: 300
                SplitView.preferredWidth: root.saved("nodeEditorWidth") || Math.round(topRow.width / 3)
                timelinePanel: root.timelinePanel
                timelineEngine: root.timelineEngine
                active: root.active
                ops: ops
                clipId: root.clipId
                clipName: root.clipName
                wholeTimeline: root.wholeTimeline
                onWholeTimelinePicked: function(on) { staticStore.flush(); root.wholeTimeline = on }
                store: staticStore
                enabled: root.lockedTrack === ""

                Rectangle {
                    objectName: "colourLockedBanner"
                    visible: root.lockedTrack !== ""
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: 8
                    z: 100
                    width: lockedText.implicitWidth + 20; height: lockedText.implicitHeight + 8
                    radius: 4
                    color: "#d0302a24"; border.color: "#e0a040"
                    Text {
                        id: lockedText
                        anchors.centerIn: parent
                        text: "Track " + root.lockedTrack + " is locked."
                        color: "white"
                    }
                }
            }
        }

        // clip chooser: thumbnail strip over the thin mini-timeline (fixed height)
        Rectangle {
            id: chooser
            SplitView.minimumHeight: miniTimeline.height + thumbnailStrip.implicitHeight
            SplitView.maximumHeight: SplitView.minimumHeight
            SplitView.preferredHeight: SplitView.minimumHeight
            color: "#202326"
            ColumnLayout {
                anchors.fill: parent
                spacing: 0
                ThumbnailStrip {
                    id: thumbnailStrip
                    objectName: "thumbnailStripFrame"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clipList: clipList
                    timelinePanel: root.timelinePanel
                    timelineEngine: root.timelineEngine
                    formatTimecode: root.formatTimecode
                    gradeOps: ops
                }
                MiniTimeline {
                    id: miniTimeline
                    objectName: "miniTimeline"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 44
                    height: 44
                    onWheeled: function(delta) { thumbnailStrip.scrollBy(delta) }
                    clipList: clipList
                    timelineEngine: root.timelineEngine
                    timelinePanel: root.timelinePanel
                }
            }
        }

        // the palette bar over Primaries | Curves ... | Keyframes / Scopes
        Item {
          // starts as high as its content needs; a height the user drags is remembered
          SplitView.minimumHeight: Math.min(280, nodeInspector.naturalHeight) + paletteBar.height
          SplitView.preferredHeight: (root.saved("paletteHeight") || Math.ceil(nodeInspector.naturalHeight)) + paletteBar.height
          PaletteBar {
            id: paletteBar
            objectName: "paletteBar"
            width: parent.width; height: implicitHeight
            leftPanel: nodeInspector; middlePanel: curvesInspector; rightPanel: rightArea
            leftKind: root.wideRight && root.wideShowsMiddle ? curvesInspector.paletteKind : "primaries"
            middleKind: curvesInspector.paletteKind
            rightKind: root.rightPalette
            dots: {
                staticStore.revision
                var n = ops.node(nodeEditor.selectedNodeId), t = GG.tools(n), id = nodeEditor.selectedNodeId
                return { primaries: t.wheels, lut: t.lut || (!!n && n.type === "lut3d"), curves: t.curves, mixer: t.mixer,
                         qualifier: !!n && staticStore.qualifierActive(root.clipId, id), window: !!n && staticStore.windowsActive(root.clipId, id),
                         tracker: !!n && staticStore.windows(root.clipId, id).some(function(w) { return !!w.track }),
                         mask: !!n && staticStore.objectMask(root.clipId, id) !== null,
                         fx: !!n && staticStore.effectsActive(root.clipId, id),
                         key: !!n && !!n.params && !!n.params.key, keyframes: keyframePanel.keyCount > 0 }
            }
            onLeftPicked: function(kind) { root.openPalette(kind) }
            onMiddlePicked: function(kind) { root.showMiddle(kind) }
            onRightPicked: function(kind) { root.showRight(kind) }
          }
          SplitView {
            id: bottomRow
            anchors { left: parent.left; right: parent.right; top: paletteBar.bottom; bottom: parent.bottom }
            orientation: Qt.Horizontal
            onResizingChanged: if (!resizing) {
                root.remember("primariesWidth", nodeInspector.visible ? nodeInspector.width : curvesInspector.width)
                if (!root.wideRight) root.remember("curvesWidth", curvesInspector.width)
            }

            NodeInspector {
                id: nodeInspector
                objectName: "nodeInspector"
                paletteKind: "primaries"
                visible: !(root.wideRight && root.wideShowsMiddle)
                keys: gradeKeyframes
                enabled: root.lockedTrack === ""
                primariesMode: ["bars", "log"].indexOf(String(Backend.getSetting("colour/primariesMode", "wheels"))) >= 0 ? String(Backend.getSetting("colour/primariesMode", "wheels")) : "wheels"
                SplitView.minimumWidth: 420
                SplitView.preferredWidth: root.saved("primariesWidth") || Math.max(692, Math.round(bottomRow.width * 0.375))
                timelinePanel: root.timelinePanel
                timelineEngine: root.timelineEngine
                ops: ops
                clipId: root.clipId
                nodeId: nodeEditor.selectedNodeId
                selection: staticStore
                onPaletteRequested: function(kind) { root.openPalette(kind) }
            }
            NodeInspector {
                id: curvesInspector
                objectName: "curvesInspector"
                visible: !root.wideRight || root.wideShowsMiddle
                enabled: root.lockedTrack === ""
                // RGB Mixer / Curves / Qualifier / Window / Tracker / Key / LUT, the last one shown is remembered
                paletteKind: ["mixer", "curves", "qualifier", "window", "tracker", "mask", "fx", "key", "lut"].indexOf(String(Backend.getSetting("colour/middlePalette", "curves"))) >= 0
                             ? String(Backend.getSetting("colour/middlePalette", "curves")) : "curves"
                store: staticStore
                trackTask: trackTask
                objectTask: root.objectTask
                frame: gradeKeyframes.eps * 2
                onObjectEditRequested: function(id, seconds) { root.objectEditRequested(id, seconds) }
                keys: gradeKeyframes
                SplitView.minimumWidth: 260
                SplitView.preferredWidth: root.wideRight ? (root.saved("primariesWidth") || Math.round(bottomRow.width * 0.48)) : root.saved("curvesWidth") || Math.round(bottomRow.width * 0.24)
                timelinePanel: root.timelinePanel
                timelineEngine: root.timelineEngine
                ops: ops
                clipId: root.clipId
                nodeId: nodeEditor.selectedNodeId
            }
            Item {
                id: rightArea
                SplitView.minimumWidth: 240
                SplitView.fillWidth: true
                ScopePanel {
                    id: scopePanel
                    objectName: "scopePanel"
                    anchors.fill: parent
                    visible: root.rightPalette === "scopes"
                    timelineEngine: root.timelineEngine
                    timelinePanel: root.timelinePanel
                    active: root.active
                }
                KeyframePanel {
                    id: keyframePanel
                    objectName: "keyframePanel"
                    anchors.fill: parent
                    visible: root.rightPalette === "keyframes"
                    enabled: root.lockedTrack === ""
                    keyframes: gradeKeyframes
                    ops: ops
                    store: staticStore
                    clipId: root.clipId
                    nodeId: nodeEditor.selectedNodeId
                    wide: root.keyframesWide
                    onWideToggled: root.toggleKeyframesWide()
                    onNodePicked: function(id) { nodeEditor.select(id) }
                }
            }
          }
        }
    }
}
