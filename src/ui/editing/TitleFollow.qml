import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
import "FollowMath.js" as FM

// "Follow object" of a title clip: the title moves with an object that was tracked with the
// Object Mask palette on a clip under it. Its movement becomes the keyframes of the title's
// Position and Zoom, so preview, render and the keyframe editor need nothing new. On the frame
// at the playhead the title stays exactly where it is; from there it goes with the object.
// The effect entry also has follow: {clip, node, at, size, even, base}: what it was made from
// (at = media time of the followed clip; base = the position before, with the canvas it is for).
ColumnLayout {
    id: root
    property string titleId: ""
    property var timelinePanel: null
    property var timelineEngine: null
    property string note: ""
    property bool wantSize: false       // chosen before it follows
    property real wantEven: 20
    onTitleIdChanged: note = ""
    spacing: 6

    readonly property int revision: timelinePanel ? timelinePanel.effectsRevision + timelinePanel.titleParamsRevision : 0
    readonly property var objects: visible && titleId !== "" ? (revision, tracked()) : []
    readonly property var entry: titleId !== "" && timelinePanel ? (revision, timelinePanel.clipEffects(titleId).find(function(e) { return e.type === "transform" }) || null) : null
    readonly property var now: entry && entry.follow ? entry.follow : null

    // every tracked object on a clip that is there together with the title
    function tracked() {
        var out = [], me = timelinePanel.clipTiming(titleId), model = timelinePanel.clipsModel
        if (!me) return out
        for (var i = 0; i < model.count; i++) {
            var c = model.get(i)
            if (c.clipKind || !c.hasVideo || c.startTime >= me.startTime + me.durationSeconds || c.startTime + c.durationSeconds <= me.startTime) continue
            var g = timelinePanel.clipGrade(c.clipId)
            ;(g ? g.nodes : []).forEach(function(n, k) {
                var m = n.params ? n.params.objectMask : null
                if (m && m.layers.some(function(l) { return l.t === undefined }))
                    out.push({ clip: c.clipId, node: n.id, name: c.itemName + ", " + (n.label || "node " + (k + 1)) })
            })
        }
        return out
    }

    // Why not, or "" = done, one undo step. o: {clip, node, at, size, even}; at null = the playhead
    function follow(o) {
        var tp = timelinePanel, me = tp.clipTiming(titleId), on = tp.clipTiming(o.clip)
        if (tp.isClipLocked(titleId)) return "The title is on a locked track."
        var g = on ? tp.clipGrade(o.clip) : null, n = g ? g.nodes.find(function(x) { return x.id === o.node }) : null
        var m = n && n.params ? n.params.objectMask : null
        if (!me || !m) return "The tracked object is not there any more."
        function media(t) { return on.sourceOffset + (t - on.startTime) * on.speed }
        var from = Math.max(me.startTime, on.startTime), to = Math.min(me.startTime + me.durationSeconds, on.startTime + on.durationSeconds)
        if (to <= from) return "The title and the tracked clip are not there at the same time."
        var files = m.layers.map(function(l) { return l.file })
        var way = ObjectMask.motion(files, media(from), media(to))
        if (way.length < 2) return "The object is not tracked where the title is: track the clip first (Colour, Object Mask)."

        // project pixels; the engine's own may be fewer (Preview Scale)
        var place = timelineEngine.clipPlacement(o.clip)
        if (!(place.canvasWidth > 0 && place.canvasHeight > 0)) return "The picture is not ready yet, try again."
        var size = tp.projectCanvasSize() || { w: place.canvasWidth, h: place.canvasHeight }
        if (!place.ok) {        // nobody has placed it: fitted into the frame
            var src = tp.clipSourceSize(o.clip) || { w: place.canvasWidth, h: place.canvasHeight }
            var fit = tp.computeFitRect(src.w, src.h, place.canvasWidth, place.canvasHeight, "fit", "center", "center")
            place = { x: fit.fposx, y: fit.fposy, width: fit.fwidth, height: fit.fheight, canvasWidth: place.canvasWidth }
        }
        var fx = tp.clipEffects(o.clip).find(function(e) { return e.type === "transform" && e.enabled !== false && !tp.transformIsPlaceholder(e.params) })
        var scale = size.w / place.canvasWidth
        function side(param, plain, t) { return fx && fx.params[param] !== undefined ? FM.at(fx.params[param], t) : plain * scale }
        way.forEach(function(s) {
            var w = side("fwidth", place.width, s.t), h = side("fheight", place.height, s.t)
            s.px = side("fposx", place.x, s.t) + s.x * w
            s.py = side("fposy", place.y, s.t) + s.y * h
            s.big = Math.log(s.size * Math.sqrt(w * h))
        })
        var soft = o.even / 100 * 0.5
        var xs = FM.even(way, "px", soft * on.speed), ys = FM.even(way, "py", soft * on.speed), bigs = FM.even(way, "big", soft * 2 * on.speed)

        // the title's picture before: the whole canvas, or what Position and Zoom had been set to
        var list = tp.clipEffects(titleId), e = list.find(function(x) { return x.type === "transform" }), base = null
        if (e && e.follow) base = e.follow.base
        else if (e && !tp.transformIsPlaceholder(e.params)) {
            if (["fposx", "fposy", "fwidth", "fheight"].some(function(k) { return typeof e.params[k] === "object" })) return "The title has position keyframes of its own: remove those first."
            base = Object.assign({ w: size.w, h: size.h }, e.params)
        }
        var b = { fposx: 0, fposy: 0, fwidth: size.w, fheight: size.h }
        if (base) Object.keys(b).forEach(function(k) { b[k] = tp.rescaleTransformValue(k, Number(base[k]), base.w, base.h, size.w, size.h) })

        var ref = o.at
        if (ref === null) {
            var p = timelineEngine.position / 1000
            ref = media(p >= from && p < to ? p : from)
        }
        var r = 0
        way.forEach(function(s, i) { if (Math.abs(s.t - ref) < Math.abs(way[r].t - ref)) r = i })
        var kf = { fposx: [], fposy: [], fwidth: [], fheight: [] }
        way.forEach(function(s, i) {
            var t = me.sourceOffset + on.startTime + (s.t - on.sourceOffset) / on.speed - me.startTime
            var z = o.size ? Math.max(0.1, Math.min(10, Math.exp(bigs[i] - bigs[r]))) : 1
            kf.fposx.push({ t: t, v: xs[i] + z * (b.fposx - xs[r]) })
            kf.fposy.push({ t: t, v: ys[i] + z * (b.fposy - ys[r]) })
            kf.fwidth.push({ t: t, v: z * b.fwidth })
            kf.fheight.push({ t: t, v: z * b.fheight })
        })
        var params = {}
        Object.keys(kf).forEach(function(k) {
            if (!o.size && k !== "fposx" && k !== "fposy") { params[k] = b[k]; return }
            params[k] = { kf: FM.thin(kf[k], 0.2).map(function(q) { return { t: Math.round(Math.max(0, q.t) * 1e6) / 1e6, v: Math.round(q.v * 100) / 100 } }) }
        })
        if (!e) { e = { id: "fx_" + Date.now() + "_" + Math.floor(Math.random() * 10000), type: "transform", name: "Position and Zoom" }; list.push(e) }
        e.enabled = true
        e.params = params
        e.follow = { clip: o.clip, node: o.node, at: way[r].t, size: o.size, even: o.even, base: base }
        write(list, "Follow object")
        return ""
    }
    function stop() {
        var tp = timelinePanel, list = tp.clipEffects(titleId), i = list.findIndex(function(x) { return x.type === "transform" && x.follow })
        if (i < 0 || tp.refuseLockedClip(titleId)) return
        var base = list[i].follow.base, size = tp.projectCanvasSize() || base
        if (base) {
            ;["fposx", "fposy", "fwidth", "fheight"].forEach(function(k) { list[i].params[k] = tp.rescaleTransformValue(k, Number(base[k]), base.w, base.h, size.w, size.h) })
            delete list[i].follow
        } else list.splice(i, 1)
        write(list, "Stop following the object")
    }
    function write(list, label) {
        timelinePanel.beginUndoableEdit()
        timelinePanel.setClipEffects(titleId, list, true)
        timelinePanel.commitUndoableEdit(label)
    }
    function change(name, value) {              // of one that follows already
        if (!now) return
        var o = Object.assign({}, now)
        o[name] = value
        note = follow(o)
    }

    Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: "#444444" }
    Text { text: "Follow an object"; color: "#cccccc"; font.pixelSize: 11; font.bold: true }
    ComboBox {
        id: box
        objectName: "followObject"
        Layout.fillWidth: true
        implicitHeight: 26
        font.pixelSize: 11
        visible: root.objects.length > 0
        model: root.objects
        textRole: "name"
        currentIndex: Math.max(0, root.now ? root.objects.findIndex(function(o) { return o.clip === root.now.clip && o.node === root.now.node }) : 0)
    }
    RowLayout {
        Layout.fillWidth: true
        visible: root.objects.length > 0 || root.now !== null
        spacing: 6
        Button {
            objectName: "followGo"
            implicitHeight: 26; font.pixelSize: 11
            enabled: root.objects.length > 0
            text: root.now ? "Follow again from here" : "Follow object"
            onClicked: {
                var o = root.objects[box.currentIndex]
                root.note = root.follow({ clip: o.clip, node: o.node, at: null, size: sizeBox.checked, even: evenSlider.value })
            }
            ToolTip.visible: hovered; ToolTip.delay: 500
            ToolTip.text: "On this frame the title stays where it is, and moves with the object from there. Put it in its place first."
        }
        Button {
            objectName: "followStop"
            implicitHeight: 26; font.pixelSize: 11
            visible: root.now !== null
            text: "Stop following"
            onClicked: { root.note = ""; root.stop() }
        }
        Item { Layout.fillWidth: true }
    }
    CheckBox {
        id: sizeBox
        objectName: "followSize"
        visible: root.objects.length > 0
        text: "Grow and shrink with it"
        checked: root.now ? root.now.size : root.wantSize
        onToggled: { root.wantSize = checked; root.change("size", checked); checked = Qt.binding(function() { return root.now ? root.now.size : root.wantSize }) }
        contentItem: Text { text: parent.text; color: "#cccccc"; font.pixelSize: 11; leftPadding: parent.indicator.width + 4; verticalAlignment: Text.AlignVCenter }
    }
    RowLayout {
        Layout.fillWidth: true
        visible: root.objects.length > 0
        Text { text: "Smoothness"; color: "#cccccc"; font.pixelSize: 11; Layout.preferredWidth: 84 }
        Slider {
            id: evenSlider
            objectName: "followEven"
            Layout.fillWidth: true
            implicitHeight: 20
            from: 0; to: 100; stepSize: 1
            value: root.now ? root.now.even : root.wantEven
            onPressedChanged: {
                if (pressed) return
                root.wantEven = value
                if (root.now && value !== root.now.even) root.change("even", value)
                value = Qt.binding(function() { return root.now ? root.now.even : root.wantEven })
            }
        }
        Text { text: Math.round(evenSlider.value); color: "#888888"; font.pixelSize: 11; Layout.preferredWidth: 24 }
    }
    Text {
        objectName: "followNote"
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        font.pixelSize: 11
        color: root.note !== "" ? "#e8b04a" : "#888888"
        text: root.note !== "" ? root.note
            : root.now ? "The title moves with the object. X and Y position still move it, against the object. When the clip was moved, trimmed or tracked again, press Follow again."
            : root.objects.length ? "Go to a frame where the object is seen, put the title in its place, then press Follow object."
            : "Track an object on a clip under this title first: Colour page, Object Mask palette. Then it can be chosen here."
    }
}
