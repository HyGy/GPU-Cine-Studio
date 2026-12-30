import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// "Follow object" of a title clip: the title moves with an object of the recording that is under it
// (Logging, Objects tab). Only the link is kept, in the title's Position and Zoom effect:
//   follow: {object, at, size, even}    at: the picture (media time) on which the title stands where
//                                       the effect's own values put it
// The movement is worked out from it whenever the clips go to an engine (ObjectLinks.h), so it is
// right again by itself when a clip is moved or trimmed or the object is corrected.
ColumnLayout {
    id: root
    property string selected: ""        // the title that is chosen on the timeline
    property string titleId: selected
    property var timelinePanel: null
    property var timelineEngine: null
    property var objectStore: null      // ObjectStore
    signal editRequested(string file, string objectId, real seconds)
    property string note: ""
    property bool wantSize: false       // chosen before it follows
    property real wantEven: 20
    onTitleIdChanged: note = ""
    spacing: 6

    readonly property int revision: (timelinePanel ? timelinePanel.effectsRevision + timelinePanel.titleParamsRevision : 0) + (objectStore ? objectStore.revision : 0)
    readonly property var objects: visible && titleId !== "" && objectStore ? (revision, there()) : []
    readonly property var entry: titleId !== "" && timelinePanel ? (revision, transformOf(timelinePanel.clipEffects(titleId))) : null
    readonly property var now: entry && entry.follow && entry.follow.object ? entry.follow : null
    // why it cannot follow as things are, "" = it does
    readonly property string problem: visible && now ? (revision, moves(now).why || "") : ""

    function transformOf(list) { return list.find(function(e) { return e.type === "transform" }) || null }
    // the tracked objects of the recordings under the title
    function there() {
        var out = [], seen = new Set(), me = timelinePanel.clipTiming(titleId), model = timelinePanel.clipsModel
        if (!me) return out
        for (var i = 0; i < model.count; i++) {
            var c = model.get(i)
            if (c.clipKind || !c.hasVideo || c.startTime >= me.startTime + me.durationSeconds || c.startTime + c.durationSeconds <= me.startTime) continue
            var file = Speech.plainPath(c.itemPath)
            if (seen.has(file)) continue
            seen.add(file)
            objectStore.of(file).forEach(function(o) { if (objectStore.tracks(o).length) out.push({ id: o.id, file: file, name: o.name + "  (" + c.itemName + ")" }) })
        }
        return out
    }
    function canvas() {
        var s = timelinePanel.projectCanvasSize()
        if (s) return s
        var p = timelineEngine.clipPlacement(timelinePanel.timelineGradeId)
        return p.canvasWidth > 0 ? { w: p.canvasWidth, h: p.canvasHeight } : { w: 1920, h: 1080 }
    }
    // {params, at} or {why}: what the engines make of it
    function moves(o) {
        var all = timelinePanel.clipsArray(), me = all.find(function(c) { return c.clipId === titleId }), c = canvas(), e = transformOf(timelinePanel.clipEffects(titleId))
        return me ? ObjectLinks.follow(me, all, o, e ? e.params : {}, o.now !== undefined ? o.now : timelineEngine.position / 1000, c.w, c.h, String(Backend.getSetting("project/location", ""))) : { why: "" }
    }

    // Why not, or "" = done, one undo step. o: {object, size, even}; at: left out = the picture at the playhead
    function follow(o) {
        var tp = timelinePanel
        if (tp.isClipLocked(titleId)) return "The title is on a locked track."
        var list = tp.clipEffects(titleId), e = transformOf(list)
        if (e && ["fposx", "fposy", "fwidth", "fheight"].some(function(k) { return typeof e.params[k] === "object" })) return "The title has position keyframes of its own: remove those first (Effects, Position and Zoom)."
        var r = moves(o)
        if (r.why !== undefined) return r.why
        if (!e) { e = { id: "fx_" + Date.now() + "_" + Math.floor(Math.random() * 10000), type: "transform", name: "Position and Zoom", params: { fposx: 0, fposy: 0, fwidth: 0, fheight: 0 } }; list.push(e) }
        e.enabled = true
        e.follow = { object: o.object, at: r.at, size: o.size === true, even: o.even }
        write(list, "Follow object")
        return ""
    }
    function stop() {
        var tp = timelinePanel, list = tp.clipEffects(titleId), i = list.findIndex(function(x) { return x.type === "transform" && x.follow })
        if (i < 0 || tp.refuseLockedClip(titleId)) return
        if (tp.transformIsPlaceholder(list[i].params)) list.splice(i, 1)
        else delete list[i].follow
        write(list, "Stop following the object")
    }
    // The movement as keyframes of its own; from then on nothing changes them but the user.
    function convert() {
        var tp = timelinePanel, list = tp.clipEffects(titleId), e = transformOf(list), r = now ? moves(now) : { why: "It does not follow anything." }
        if (tp.isClipLocked(titleId)) return "The title is on a locked track."
        if (r.why !== undefined) return r.why
        e.params = r.params
        delete e.follow
        write(list, "Convert to keyframes")
        return ""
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

    // follow_object (ObjectCommands.qml): any title of the timeline. {why} or how it is now
    function command(o) {
        var was = titleId, why = ""
        titleId = Qt.binding(function() { return o.clipId })
        if (o.stop) { if (now) stop(); else why = "It does not follow anything." }
        else if (o.convert) why = convert()
        else {
            var n = now || {}, id = o.objectId || n.object
            why = !id ? "objectId is needed." : follow({ object: id, size: o.size !== undefined ? o.size : n.size === true, even: o.even !== undefined ? o.even : n.even !== undefined ? n.even : 20,
                                                        now: o.time_s, at: o.time_s === undefined && n.object === id ? n.at : undefined })
        }
        var out = why ? { why: why } : now ? { objectId: now.object, at_s: now.at, size: now.size, even: now.even } : { objectId: "" }
        titleId = Qt.binding(function() { return root.selected })
        return out
    }

    component Small: Button { implicitHeight: 26; font.pixelSize: 11 }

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
        currentIndex: Math.max(0, root.now ? root.objects.findIndex(function(o) { return o.id === root.now.object }) : 0)
        onActivated: function(i) { if (root.now && root.objects[i].id !== root.now.object) root.note = root.follow({ object: root.objects[i].id, size: root.now.size, even: root.now.even }) }
    }
    Flow {
        Layout.fillWidth: true
        visible: root.objects.length > 0 || root.now !== null
        spacing: 6
        Small {
            objectName: "followGo"
            enabled: root.objects.length > 0
            text: root.now ? "From this frame" : "Follow object"
            onClicked: root.note = root.follow({ object: root.objects[box.currentIndex].id, size: sizeBox.checked, even: evenSlider.value })
            ToolTip.visible: hovered; ToolTip.delay: 500
            ToolTip.text: "On this frame the title stands in its own place, and it moves with the object before and after that. Put it in its place first."
        }
        Small { objectName: "followStop"; visible: root.now !== null; text: "Stop following"; onClicked: { root.note = ""; root.stop() } }
        Small {
            objectName: "followKeys"; visible: root.now !== null; enabled: root.problem === ""
            text: "Convert to keyframes"
            onClicked: root.note = root.convert()
            ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "To change the movement by hand (Effects, Position and Zoom). It does not follow the object any more then."
        }
        Small {
            objectName: "followEdit"; visible: root.now !== null && root.objects.length > 0
            text: "Edit in Logging"
            onClicked: { var o = root.objects[box.currentIndex]; root.editRequested(o.file, o.id, root.now.at) }
            ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Correct or track the object there: the title follows the new one at once"
        }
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
        color: root.note !== "" || root.problem !== "" ? "#e8b04a" : "#888888"
        text: root.note !== "" ? root.note
            : root.problem !== "" ? root.problem + " The title stands still."
            : root.now ? "The title moves with the object, also when a clip is moved or trimmed or the object is corrected. X and Y position still move it, against the object. Where the object is not seen it stays where it was last."
            : root.objects.length ? "Go to a frame where the object is seen, put the title in its place, then press Follow object."
            : "Track an object on the recording under this title first: Logging workspace, Objects tab. Then it can be chosen here."
    }
}
