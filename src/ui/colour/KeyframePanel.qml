import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
import "GradeKeys.js" as GK

// The keyframe editor of the Colour tab, in the place of the scopes (DaVinci
// Resolve's): a ruler with the timeline's timecode, the Master track, a track per
// node ("Corrector 1") and, opened with its arrow, one per tool of the node.
// Diamond = dynamic (the values run linearly to the next one), circle = static (they
// jump there). Click = select, Ctrl adds, a box selects several, drag = move, right
// click = menu; the ruler moves the playhead. A keyframe of the Master / a node's
// track stands for all of them at that moment.
Rectangle {
    id: root
    property var keyframes: null           // GradeKeyframes
    property var ops: null                 // GradeOps
    property var store: null               // ColourStaticStore
    property string clipId: ""
    property string nodeId: ""             // selected in the node editor
    property bool wide: false
    signal wideToggled()
    signal nodePicked(string nodeId)

    readonly property int rowH: 22
    readonly property int labelW: 174
    readonly property int pad: 8
    color: "#202226"
    border.color: "#1d1d1d"
    clip: true

    // what "add a keyframe" means: "all" nodes or the selected one ("color")
    property string mode: String(Backend.getSetting("colour/keyframeMode", "all")) === "color" ? "color" : "all"
    function setMode(m) { mode = m; Backend.setSetting("colour/keyframeMode", m) }
    function addHere(hold) { return mode === "color" ? nodeId !== "" && keyframes.add(nodeId, "", hold) : keyframes.add("", "", hold) }
    function removeHere() {
        keyframes.refresh()
        return keyframes.remove([{ node: mode === "color" ? nodeId : "", track: "", t: keyframes.time }])
    }

    // ---- rows ----
    property var opened: ({})              // clip/node -> true
    function toggleOpen(id) {
        var o = {}, k = clipId + "/" + id
        for (var a in opened) o[a] = opened[a]
        o[k] = !o[k]
        opened = o
    }
    readonly property var rows: {
        if (!keyframes || clipId === "") return []
        var out = [{ node: "", track: "", name: "Master", level: 0 }]
        keyframes.nodes().forEach(function(n, i) {
            var tracks = GK.tracks(n)
            if (!tracks.length) return
            var parts = n.type === "corrector" || n.type === "between", open = opened[clipId + "/" + n.id] === true && parts
            out.push({ node: n.id, track: "", level: 1, open: open, opens: parts, on: n.enabled !== false, locked: n.locked === true,
                       name: (n.type === "corrector" ? "Corrector " : n.type === "between" ? "Track Between " : tracks[0].name + " ") + (i + 1), label: n.label || "" })
            if (open) tracks.forEach(function(t) {
                var w = t.id.indexOf("window:") === 0 ? parseInt(t.id.slice(7)) : -1
                var fx = t.id.indexOf("fx:") === 0 ? parseInt(t.id.slice(3)) : -1
                out.push({ node: n.id, track: t.id, level: 2, name: t.name, locked: n.locked === true, window: w, fx: fx,
                           on: fx >= 0 ? n.params.fx[fx].enabled !== false : w < 0 || n.params.windows[w].on !== false })
            })
        })
        return out
    }
    readonly property int keyCount: keyframes ? keyframes.keysOf("", "").length : 0

    // ---- the stretch of the clip that is shown ----
    readonly property real frame: keyframes ? keyframes.speed / keyframes.fps : 1     // of the timeline, in media time
    readonly property real clipStart: keyframes ? keyframes.mediaStart : 0
    readonly property real span: Math.max(frame, keyframes ? keyframes.duration : 1)
    readonly property real maxZoom: Math.max(1, span / (12 * frame))
    property real zoom: 1
    property real wanted: 0                // where it was scrolled to; offset = that, inside the clip
    readonly property real offset: Math.max(0, Math.min(span - viewSpan, wanted))   // s from the clip's start
    readonly property real viewSpan: span / Math.min(zoom, maxZoom)
    readonly property real railW: Math.max(1, body.width - labelW - 2 * pad)
    onClipIdChanged: { picked = []; zoom = 1; wanted = 0 }
    function setZoom(z, at) {              // `at` (media time) stays where it is
        if (at === undefined) at = keyframes ? keyframes.time : clipStart
        var f = (at - clipStart - offset) / viewSpan
        if (f < 0 || f > 1) f = 0.5
        zoom = Math.max(1, Math.min(maxZoom, z))
        wanted = at - clipStart - f * span / zoom
    }
    function scrollTo(o) { wanted = Math.max(0, Math.min(span - viewSpan, o)) }
    function xOf(t) { return pad + (t - clipStart - offset) / viewSpan * railW }
    function tOf(x) {                      // on the clip's frames
        var t = clipStart + offset + (x - pad) / railW * viewSpan
        return keyframes.mediaAt(keyframes.timelineAt(t))
    }
    Connections {                          // a zoomed editor follows the playhead
        target: root.visible ? root.keyframes : null
        function onTimeChanged() {
            if (root.zoom <= 1 || ruler.scrubbing) return
            var o = root.keyframes.time - root.clipStart
            if (o < root.offset || o > root.offset + root.viewSpan) root.scrollTo(o - (root.keyframes.timelineEngine.playing ? 0 : root.viewSpan / 2))
        }
    }
    function timecode(media) {
        if (!keyframes) return ""
        var fps = Math.max(1, Math.round(keyframes.fps)), n = Math.round(keyframes.timelineAt(media) * keyframes.fps)
        function two(v) { return String(v).padStart(2, "0") }
        var s = Math.floor(n / fps)
        return two(Math.floor(s / 3600)) + ":" + two(Math.floor(s / 60) % 60) + ":" + two(s % 60) + ":" + two(n % fps)
    }

    // ---- selected keyframes: [{node, track, t}] ----
    property var picked: []
    property real dragDt: 0
    function same(a, b) { return a.node === b.node && a.track === b.track && Math.abs(a.t - b.t) < keyframes.eps }
    function isPicked(k) { return picked.some(function(p) { return same(p, k) }) }
    function dropDrag() {
        var dt = dragDt, list = picked
        dragDt = 0
        if (Math.abs(dt) < 1e-6) return
        picked = list.map(function(k) { return { node: k.node, track: k.track, t: k.t + dt } })
        keyframes.move(list, dt)           // last: the edit makes the rows again
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 1
        spacing: 0

        // ---- header ----
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 30
            color: "#2b2d32"
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 6
                spacing: 6
                Text { objectName: "keyframesTitle"; text: "Keyframes"; color: "white"; font.pixelSize: 13; font.bold: true; Layout.fillWidth: true; elide: Text.ElideRight }
                ComboBox {
                    objectName: "keyframeModeBox"
                    Layout.preferredWidth: 74
                    implicitHeight: 22
                    font.pixelSize: 11
                    model: ["All", "Color"]
                    currentIndex: root.mode === "color" ? 1 : 0
                    onActivated: function(i) { root.setMode(i === 1 ? "color" : "all") }
                    ToolTip.visible: hovered && !popup.visible; ToolTip.delay: 600
                    ToolTip.text: "Where Add Keyframe (Ctrl+[ dynamic, Ctrl+] static) puts keyframes: in all nodes or only in the selected one"
                }
                Slider {
                    objectName: "keyframeZoom"
                    Layout.preferredWidth: 80
                    Layout.preferredHeight: 20
                    from: 0; to: 1
                    enabled: root.maxZoom > 1
                    value: root.maxZoom > 1 ? Math.log(root.zoom) / Math.log(root.maxZoom) : 0
                    onMoved: root.setZoom(Math.pow(root.maxZoom, value))
                    ToolTip.visible: hovered; ToolTip.delay: 600; ToolTip.text: "Zoom"
                }
                Item {
                    objectName: "keyframeWideButton"
                    implicitWidth: 22; implicitHeight: 22
                    ToolGlyph { anchors.centerIn: parent; width: 14; height: 14; kind: root.wide ? "collapse" : "expand"; tint: wideMa.containsMouse ? "#ffffff" : "#aeb3b9" }
                    MouseArea {
                        id: wideMa; anchors.fill: parent; hoverEnabled: true
                        Accessible.role: Accessible.Button; Accessible.name: "Keyframe editor width"
                        Accessible.onPressAction: root.wideToggled()
                        onClicked: root.wideToggled()
                    }
                    ToolTip.visible: wideMa.containsMouse; ToolTip.delay: 600; ToolTip.text: root.wide ? "Narrow keyframe editor" : "Wide keyframe editor"
                }
            }
        }

        Item {
            id: body
            Layout.fillWidth: true
            Layout.fillHeight: true

            // ---- timecode | ruler ----
            Rectangle {
                width: root.labelW; height: root.rowH; color: "#1b1c1f"
                Text { objectName: "keyframeTimecode"; anchors.centerIn: parent; text: root.keyframes && root.clipId !== "" ? root.timecode(root.keyframes.time) : ""
                       color: "#c4c8ce"; font.pixelSize: 12; font.bold: true }
            }
            Rectangle {
                id: ruler
                objectName: "keyframeRuler"
                readonly property bool scrubbing: rulerMa.pressed
                x: root.labelW; width: parent.width - x; height: root.rowH
                color: "#282b2f"
                clip: true
                // a tick every 1, 2, 5 ... frames, then whole seconds: at least 84 px apart
                readonly property int step: {
                    var fps = Math.max(1, Math.round(root.keyframes ? root.keyframes.fps : 1)), px = root.railW * root.frame / root.viewSpan
                    var steps = [1, 2, 3, 5, 10, fps, 2 * fps, 5 * fps, 10 * fps, 30 * fps, 60 * fps, 300 * fps, 600 * fps, 3600 * fps]
                    for (var i = 0; i < steps.length; i++) if (steps[i] * px >= 84) return steps[i]
                    return steps[steps.length - 1]
                }
                readonly property int first: Math.ceil(root.offset / root.frame / step - 1e-6)
                Repeater {
                    model: root.clipId === "" ? 0 : Math.max(0, Math.floor((root.offset + root.viewSpan) / root.frame / ruler.step - 1e-6) - ruler.first + 1)
                    delegate: Item {
                        required property int index
                        readonly property real t: root.clipStart + (ruler.first + index) * ruler.step * root.frame
                        x: Math.round(root.xOf(t)); height: ruler.height
                        Rectangle { y: 3; width: 1; height: parent.height - 3; color: "#5a5e64" }
                        Text { x: 5; anchors.verticalCenter: parent.verticalCenter; text: root.timecode(parent.t); color: "#9a9ea4"; font.pixelSize: 10 }
                    }
                }
                MouseArea {
                    id: rulerMa
                    anchors.fill: parent
                    enabled: root.clipId !== ""
                    onPressed: function(m) { root.keyframes.seekTo(root.tOf(m.x)) }
                    onPositionChanged: function(m) { if (pressed) root.keyframes.seekTo(root.tOf(m.x)) }
                }
            }

            Text {
                visible: root.rows.length < 2
                x: 8; y: root.rowH * 2 + 6; width: parent.width - 16
                text: root.clipId === "" ? "Select a clip to see its keyframes." : "The clip has no nodes yet."
                color: "#888888"; font.pixelSize: 11; wrapMode: Text.WordWrap
                z: 2
            }

            // ---- tracks ----
            Flickable {
                id: flick
                objectName: "keyframeTracks"
                anchors { left: parent.left; right: parent.right; top: ruler.bottom; bottom: hbar.visible ? hbar.top : parent.bottom }
                clip: true
                contentHeight: Math.max(height, root.rows.length * root.rowH)
                boundsBehavior: Flickable.StopAtBounds
                interactive: false
                ScrollBar.vertical: ScrollBar { policy: flick.contentHeight > flick.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }

                Rectangle { width: root.labelW; height: flick.contentHeight; color: "#1e1f22" }

                Repeater {
                    id: rowRepeater
                    model: root.rows
                    delegate: Item {
                        id: row
                        required property var modelData
                        required property int index
                        readonly property string key: modelData.node === "" ? "master" : modelData.node + (modelData.track !== "" ? "_" + modelData.track : "")
                        readonly property var keys: root.keyframes ? root.keyframes.keysOf(modelData.node, modelData.track) : []
                        readonly property bool target: root.mode === "all" ? modelData.level === 0 : modelData.level === 1 && modelData.node === root.nodeId
                        readonly property bool auto: modelData.node !== "" && !!root.keyframes && root.keyframes.isAuto(modelData.node, modelData.track)
                        objectName: "keyframeRow_" + key
                        y: index * root.rowH
                        width: flick.width; height: root.rowH

                        // header: on / off, lock, Auto-Keyframe, arrow, name
                        Rectangle { width: root.labelW; height: parent.height - 1; color: row.modelData.level === 1 ? "#26282d" : "transparent" }
                        component HeadButton: Item {
                            id: hb
                            property string tip: ""
                            signal clicked()
                            width: 18; height: root.rowH
                            readonly property alias hovered: hbMa.containsMouse
                            MouseArea {
                                id: hbMa; anchors.fill: parent; hoverEnabled: true
                                Accessible.role: Accessible.Button; Accessible.name: hb.tip
                                Accessible.onPressAction: hb.clicked()
                                onClicked: hb.clicked()
                            }
                            ToolTip.visible: hbMa.containsMouse; ToolTip.delay: 600; ToolTip.text: hb.tip
                        }
                        HeadButton {
                            objectName: "keyframeEnable_" + row.key
                            visible: row.modelData.level === 1 || row.modelData.window >= 0 || row.modelData.fx >= 0
                            x: 4
                            tip: row.modelData.on ? "Turn off" : "Turn on"
                            Rectangle { anchors.centerIn: parent; width: 8; height: 8; radius: 4; color: row.modelData.on ? "#ffffff" : "transparent"; border.color: row.modelData.on ? "#ffffff" : "#777b81" }
                            onClicked: if (row.modelData.level === 1) root.ops.toggleNode(row.modelData.node)
                                       else if (row.modelData.fx >= 0) root.store.toggleEffect(root.clipId, row.modelData.node, row.modelData.fx)
                                       else root.store.setWindow(root.clipId, row.modelData.node, row.modelData.window, "on", !row.modelData.on)
                        }
                        HeadButton {
                            objectName: "keyframeLock_" + row.key
                            visible: row.modelData.level === 1
                            x: 22
                            tip: row.modelData.locked ? "Unlock node" : "Lock node"
                            ToolGlyph { anchors.centerIn: parent; kind: row.modelData.locked ? "lock" : "unlock"; tint: row.modelData.locked ? "#ffffff" : "#777b81" }
                            onClicked: root.ops.setNodeField(row.modelData.node, "locked", !row.modelData.locked, tip)
                        }
                        HeadButton {
                            objectName: "keyframeAuto_" + row.key
                            visible: row.modelData.level > 0
                            x: 40
                            tip: row.auto ? "Auto-Keyframe is on: every change makes a dynamic keyframe at the playhead"
                                          : "Auto-Keyframe is off: a change alters the keyframe left of the playhead"
                            Rectangle { anchors.centerIn: parent; width: 7; height: 7; rotation: 45; antialiasing: true; color: row.auto ? "#ff3b30" : parent.hovered ? "#d0d3d7" : "#8a8f96" }
                            onClicked: root.keyframes.setAuto(row.modelData.node, row.modelData.track, !row.auto)
                        }
                        HeadButton {
                            objectName: "keyframeOpen_" + row.key
                            visible: row.modelData.opens === true
                            x: 57
                            tip: row.modelData.open ? "Hide the tracks of the node" : "Show the tracks of the node"
                            Text { anchors.centerIn: parent; text: "\u203a"; rotation: row.modelData.open ? 90 : 0; color: "#b4b8be"; font.pixelSize: 15 }
                            onClicked: root.toggleOpen(row.modelData.node)
                        }
                        Text {
                            x: 76; width: root.labelW - x - 4
                            anchors.verticalCenter: parent.verticalCenter
                            text: row.modelData.name; elide: Text.ElideRight
                            color: row.modelData.level === 0 || row.modelData.node === root.nodeId ? "#ffffff" : "#b4b8be"
                            font.pixelSize: 11
                            font.bold: row.modelData.level === 0
                            MouseArea {
                                id: nameMa
                                objectName: "keyframeName_" + row.key
                                anchors.fill: parent; hoverEnabled: true
                                enabled: row.modelData.level > 0
                                onClicked: root.nodePicked(row.modelData.node)
                            }
                            ToolTip.visible: nameMa.containsMouse && !!row.modelData.label; ToolTip.delay: 600; ToolTip.text: row.modelData.label || ""
                        }

                        // the track
                        Item {
                            id: rail
                            objectName: "keyframeRail_" + row.key
                            x: root.labelW; width: parent.width - x; height: parent.height
                            clip: true
                            Rectangle { width: parent.width; height: parent.height - 1; color: !row.target ? "#26282d" : root.mode === "all" ? "#5d6470" : "#4a7a6e" }
                            Rectangle { y: parent.height - 1; width: parent.width; height: 1; color: "#17181a" }
                            Canvas {                     // dynamic: a wedge from each side to the middle
                                id: wedges
                                anchors.fill: parent
                                readonly property string shape: [root.zoom, root.offset, root.clipStart, root.span, width].join() + JSON.stringify(row.keys)
                                onShapeChanged: requestPaint()
                                onPaint: {
                                    var c = getContext("2d"); c.reset()
                                    c.fillStyle = "rgba(255,255,255,0.28)"
                                    for (var i = 0; i + 1 < row.keys.length; i++) {
                                        if (row.keys[i].hold) continue
                                        var a = root.xOf(row.keys[i].t), b = root.xOf(row.keys[i + 1].t), m = (a + b) / 2, y = height / 2
                                        c.beginPath(); c.moveTo(a, y - 5); c.lineTo(m, y); c.lineTo(a, y + 5); c.closePath(); c.fill()
                                        c.beginPath(); c.moveTo(b, y - 5); c.lineTo(m, y); c.lineTo(b, y + 5); c.closePath(); c.fill()
                                    }
                                }
                            }
                            Rectangle {                  // the default static keyframe of a track without any
                                visible: row.keys.length === 0
                                x: root.xOf(root.clipStart) - width / 2; anchors.verticalCenter: parent.verticalCenter
                                width: 7; height: 7; radius: 3.5; color: "#c4c8ce"
                            }
                        }
                    }
                }

                // Empty track: a box selects, right click = menu
                MouseArea {
                    id: boxMa
                    objectName: "keyframeArea"
                    x: root.labelW; width: flick.width - x; height: flick.contentHeight
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    property point from: Qt.point(0, 0)
                    property bool boxing: false
                    property var kept: []
                    onPressed: function(m) { from = Qt.point(m.x, m.y); boxing = false; kept = m.modifiers & (Qt.ControlModifier | Qt.ShiftModifier) ? root.picked : [] }
                    onPositionChanged: function(m) {
                        if (!(pressedButtons & Qt.LeftButton) || (!boxing && Math.abs(m.x - from.x) + Math.abs(m.y - from.y) < 5)) return
                        boxing = true
                        box.x = x + Math.min(m.x, from.x); box.width = Math.abs(m.x - from.x)
                        box.y = Math.min(m.y, from.y); box.height = Math.abs(m.y - from.y)
                        var list = kept.slice()
                        root.rows.forEach(function(r, i) {
                            var mid = (i + 0.5) * root.rowH
                            if (mid < box.y || mid > box.y + box.height) return
                            root.keyframes.keysOf(r.node, r.track).forEach(function(k) {
                                var kx = root.xOf(k.t) + x, e = { node: r.node, track: r.track, t: k.t }
                                if (kx >= box.x && kx <= box.x + box.width && !kept.some(function(o) { return root.same(o, e) })) list.push(e)
                            })
                        })
                        root.picked = list
                    }
                    onReleased: function(m) { if (m.button === Qt.LeftButton && !boxing) root.picked = kept; boxing = false }
                    onCanceled: boxing = false
                    onClicked: function(m) {
                        var r = root.rows[Math.floor(m.y / root.rowH)]
                        if (m.button === Qt.RightButton && r) railMenu.show(r)
                    }
                    onWheel: function(w) {
                        if (w.modifiers & Qt.ControlModifier) root.setZoom(root.zoom * Math.pow(1.25, w.angleDelta.y / 120), root.clipStart + root.offset + (w.x - root.pad) / root.railW * root.viewSpan)
                        else if ((w.modifiers & Qt.ShiftModifier) || w.angleDelta.x !== 0) root.scrollTo(root.offset - (w.angleDelta.x || w.angleDelta.y) / 120 * root.viewSpan / 10)
                        else flick.contentY = Math.max(0, Math.min(flick.contentHeight - flick.height, flick.contentY - w.angleDelta.y / 120 * root.rowH))
                    }
                }

                // the keyframes, over the tracks
                Item {
                    x: root.labelW; width: flick.width - x; height: flick.contentHeight
                    clip: true
                    Repeater {
                        model: root.rows
                        delegate: Item {
                            id: marks
                            required property var modelData
                            required property int index
                            readonly property string key: modelData.node === "" ? "master" : modelData.node + (modelData.track !== "" ? "_" + modelData.track : "")
                            readonly property var keys: root.keyframes ? root.keyframes.keysOf(modelData.node, modelData.track) : []
                            y: index * root.rowH; height: root.rowH
                            Repeater {
                                model: marks.keys
                                delegate: Item {
                                    id: mark
                                    required property var modelData
                                    required property int index
                                    readonly property var entry: ({ node: marks.modelData.node, track: marks.modelData.track, t: modelData.t })
                                    readonly property bool sel: (root.picked, root.isPicked(entry))
                                    objectName: "keyframe_" + marks.key + "_" + index
                                    // a keyframe outside the clip (trimmed away) still works, it is only not shown
                                    visible: modelData.t > root.clipStart - root.keyframes.eps && modelData.t < root.clipStart + root.span + root.keyframes.eps
                                    x: root.xOf(modelData.t + (sel ? root.dragDt : 0)) - width / 2
                                    width: 13; height: root.rowH
                                    Rectangle {
                                        anchors.centerIn: parent
                                        width: 8; height: 8
                                        radius: mark.modelData.hold ? 4 : 0
                                        rotation: mark.modelData.hold ? 0 : 45
                                        antialiasing: true
                                        color: mark.sel ? "#ff4a3d" : "#ffffff"
                                        border.color: "#1a1a1a"
                                    }
                                    MouseArea {
                                        id: markMa
                                        anchors.fill: parent
                                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                                        hoverEnabled: true
                                        preventStealing: true
                                        property real pressX: 0
                                        property bool moved: false
                                        onPressed: function(m) {
                                            pressX = mapToItem(boxMa, m.x, 0).x; moved = false
                                            if (m.button === Qt.LeftButton && (m.modifiers & Qt.ControlModifier))
                                                root.picked = mark.sel ? root.picked.filter(function(p) { return !root.same(p, mark.entry) }) : root.picked.concat([mark.entry])
                                            else if (!mark.sel) root.picked = [mark.entry]
                                        }
                                        onPositionChanged: function(m) {
                                            if (!(pressedButtons & Qt.LeftButton) || !mark.sel || marks.modelData.locked) return
                                            var dx = mapToItem(boxMa, m.x, 0).x - pressX
                                            if (!moved && Math.abs(dx) < 4) return
                                            moved = true
                                            var ts = root.picked.map(function(k) { return k.t }), f = root.frame
                                            var lo = root.clipStart - Math.min.apply(null, ts), hi = root.clipStart + root.span - f - Math.max.apply(null, ts)
                                            var dt = Math.round(dx / root.railW * root.viewSpan / f) * f
                                            root.dragDt = Math.max(Math.min(lo, 0), Math.min(Math.max(hi, 0), dt))
                                        }
                                        onReleased: function(m) { if (moved) root.dropDrag() }
                                        onCanceled: root.dragDt = 0
                                        onClicked: function(m) { if (m.button === Qt.RightButton) keyMenu.popup() }
                                    }
                                    ToolTip.visible: markMa.containsMouse && !markMa.pressed
                                    ToolTip.delay: 500
                                    ToolTip.text: root.timecode(modelData.t) + (modelData.hold ? "  static" : "  dynamic")
                                }
                            }
                        }
                    }
                }
                Rectangle { id: box; visible: boxMa.boxing; color: "#30ffffff"; border.color: "#c0c4ca" }
            }

            // ---- playhead ----
            Item {
                x: root.labelW; width: parent.width - x; height: flick.y + flick.height
                clip: true
                visible: root.clipId !== ""
                Rectangle { x: Math.floor(playMark.x + playMark.width / 2); y: 4; width: 1; height: parent.height; color: "#e5352b" }
                Canvas {
                    id: playMark
                    objectName: "keyframePlayhead"
                    x: root.keyframes ? root.xOf(root.keyframes.time) - width / 2 : 0
                    y: 1; width: 13; height: 12
                    onPaint: { var c = getContext("2d"); c.reset(); c.fillStyle = "#ff3b30"; c.beginPath(); c.moveTo(0.5, 0); c.lineTo(12.5, 0); c.lineTo(12.5, 6); c.lineTo(6.5, 12); c.lineTo(0.5, 6); c.closePath(); c.fill() }
                }
            }

            ScrollBar {
                id: hbar
                objectName: "keyframeScroll"
                orientation: Qt.Horizontal
                visible: root.zoom > 1.001
                policy: ScrollBar.AlwaysOn
                x: root.labelW; width: parent.width - x; anchors.bottom: parent.bottom
                size: root.viewSpan / root.span
                position: root.offset / root.span
                onPositionChanged: if (pressed) root.scrollTo(position * root.span)
            }
        }
    }

    Menu {
        id: railMenu
        objectName: "keyframeRailMenu"
        property var row: null
        readonly property bool editable: !!row && !row.locked && root.rows.length > 1
        function show(r) { row = r; popup() }
        MenuItem { objectName: "keyframeMenuStatic"; text: "Add Static Keyframe"; enabled: railMenu.editable; onTriggered: root.keyframes.add(railMenu.row.node, railMenu.row.track, true) }
        MenuItem { objectName: "keyframeMenuDynamic"; text: "Add Dynamic Keyframe"; enabled: railMenu.editable; onTriggered: root.keyframes.add(railMenu.row.node, railMenu.row.track, false) }
        MenuSeparator {}
        MenuItem { objectName: "keyframeMenuMaxZoom"; text: "Maximum Zoom"; enabled: root.maxZoom > 1; onTriggered: root.setZoom(root.maxZoom) }
        MenuItem { objectName: "keyframeMenuResetZoom"; text: "Reset Zoom"; enabled: root.zoom > 1; onTriggered: root.setZoom(1) }
        MenuSeparator {}
        MenuItem {
            objectName: "keyframeMenuDeleteAll"
            text: !railMenu.row || railMenu.row.node === "" ? "Delete All Keyframes" : "Delete All Keyframes of " + railMenu.row.name
            enabled: railMenu.editable && root.keyframes.keysOf(railMenu.row.node, railMenu.row.track).length > 0
            onTriggered: root.keyframes.removeAll(railMenu.row.node, railMenu.row.track)
        }
    }
    Menu {
        id: keyMenu
        objectName: "keyframeMenu"
        // the selected keyframes as they are now
        readonly property var states: !root.keyframes ? [] : root.picked.map(function(p) {
            var ks = root.keyframes.keysOf(p.node, p.track), i = GK.keyAt(ks, p.t, root.keyframes.eps)
            return i < 0 ? null : ks[i].hold
        })
        MenuItem { objectName: "keyframeMenuToDynamic"; text: "Change to Dynamic Keyframe"; enabled: keyMenu.states.indexOf(true) >= 0; onTriggered: root.keyframes.setHold(root.picked, false) }
        MenuItem { objectName: "keyframeMenuToStatic"; text: "Change to Static Keyframe"; enabled: keyMenu.states.indexOf(false) >= 0; onTriggered: root.keyframes.setHold(root.picked, true) }
        MenuSeparator {}
        MenuItem {
            objectName: "keyframeMenuDelete"
            text: root.picked.length > 1 ? "Delete Selected Keyframes" : "Delete Selected Keyframe"
            enabled: root.picked.length > 0
            onTriggered: { var l = root.picked; root.picked = []; root.keyframes.remove(l) }
        }
    }
}
