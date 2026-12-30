import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// Object Mask palette: which object of the recording the node changes, and how its edge is. The
// objects are made, tracked and corrected in Logging (Objects tab); a node only names one:
// params.objectMask = {object, grow, soft, invert, fine}, so a correction there is here at once.
Item {
    id: root
    property var task: null              // ObjectTask
    property var store: null             // ColourStaticStore
    property var timelinePanel: null
    property var media: ({ why: "" })    // WindowTrackTask.media()
    property var timelineEngine: null
    property string clipId: ""
    property string nodeId: ""
    property real clipPosition: 0        // seconds in the media
    property bool inClip: false
    property bool shown: true
    property bool between: false         // of a Track Between node
    // what the node does where the object has no mask
    readonly property string without: between ? "the tracks above cover it" : "the node does nothing"
    signal editRequested(string objectId, real seconds)

    readonly property string file: media.path ? Speech.plainPath(media.path) : ""
    readonly property var objects: task && file !== "" ? task.store.of(file) : []
    readonly property var saved: store && nodeId !== "" ? (store.revision, store.objectMask(clipId, nodeId)) : null
    readonly property var m: Object.assign({ object: "", grow: 0, soft: 0, invert: false, fine: true }, saved)
    readonly property bool has: saved !== null
    readonly property var object: objects.find(function(o) { return o.id === m.object }) || null
    readonly property var ranges: object ? task.store.ranges(object) : []
    // parts of the clip where the object has no mask: the node does nothing there
    readonly property var gaps: object ? task.store.missing(object, media.from, media.to, task.frame) : []
    readonly property bool working: object !== null && task.chain !== null && task.chain.id === object.id
    readonly property bool fineThere: object !== null && object.fine === true
    property string note: ""
    onClipIdChanged: note = ""
    onNodeIdChanged: note = ""

    // Writes the node's mask: one undo step (later: a slider that is still moving). null = none
    function put(changes, label, later) {
        if (timelinePanel.isClipLocked(clipId)) { note = "The clip is on a locked track."; return }
        var n = store.gradeNode(clipId, nodeId)
        if (!n || n.locked) { note = n ? "The node is locked." : "Select a node."; return }
        note = ""
        var o = changes ? Object.assign({}, m, changes) : null
        if (o) { delete o.points; delete o.layers; delete o.media; delete o.model }     // (of the form before the objects)
        store.stage(clipId, nodeId, { objectMask: o }, label, !later)
    }
    function set(name, value, later) { var o = {}; o[name] = value; put(o, "Adjust object mask", later) }
    function choose(id) { if (id !== m.object || !has) put(id ? { object: id } : null, id ? "Object mask" : "Remove object mask") }
    function time(s) { return (media.start + (s - media.from) / media.speed).toFixed(1) }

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
            spacing: 6

            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                ComboBox {
                    id: box
                    objectName: "maskObject"
                    Layout.fillWidth: true
                    implicitHeight: 24
                    font.pixelSize: 11
                    enabled: root.nodeId !== "" && (root.objects.length > 0 || root.has)
                    readonly property var rows: [{ id: "", name: root.between ? "No object" : "No object: the node changes the whole picture", colour: "" }].concat(root.objects)
                    readonly property int chosen: root.has ? rows.findIndex(function(o) { return o.id === root.m.object && o.id !== "" }) : 0
                    model: rows
                    currentIndex: chosen
                    displayText: rows[chosen] ? rows[chosen].name : "The object is not in this project"
                    leftPadding: dot.visible ? 24 : 8
                    onActivated: function(i) { root.choose(rows[i].id); currentIndex = Qt.binding(function() { return box.chosen }) }
                    Rectangle { id: dot; visible: root.object !== null; x: 9; anchors.verticalCenter: parent.verticalCenter; width: 9; height: 9; radius: 4.5; color: root.object ? root.object.colour : "transparent" }
                    delegate: ItemDelegate {
                        required property var modelData
                        required property int index
                        width: ListView.view ? ListView.view.width : 200
                        height: 26
                        highlighted: box.highlightedIndex === index
                        contentItem: Row {
                            spacing: 7
                            Rectangle { visible: modelData.colour !== ""; width: 9; height: 9; radius: 4.5; color: modelData.colour || "transparent"; anchors.verticalCenter: parent.verticalCenter }
                            Text { text: modelData.name; color: "white"; font.pixelSize: 11; textFormat: Text.PlainText; anchors.verticalCenter: parent.verticalCenter }
                        }
                    }
                }
                Small {
                    objectName: "maskEdit"
                    text: root.objects.length ? "Edit in Logging" : "New Object in Logging"
                    enabled: root.file !== ""
                    onClicked: root.editRequested(root.m.object || "", root.inClip ? root.clipPosition : root.media.from)
                    ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Objects are clicked, tracked and corrected in the Logging workspace, on the same picture"
                }
            }
            Text {
                objectName: "maskNote"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                font.pixelSize: 11
                color: root.note !== "" || root.has && !root.object || root.gaps.length > 0 ? "#e8b04a" : "#aeb3b9"
                text: root.note !== "" ? root.note
                      : root.nodeId === "" ? "Select a node."
                      : root.media.why ? root.media.why
                      : root.has && root.m.object === "" ? "This mask was made in the node by an earlier version. It still works; choose an object to replace it."
                      : root.has && !root.object ? "Now " + root.without + ": the object is not among those of this recording. Choose another one."
                      : root.working ? "The object is being tracked: the mask comes when that is done."
                      : !root.objects.length ? "This recording has no objects yet. Click one and track it in Logging, then choose it here."
                      : !root.has ? (root.between ? "Choose an object: it stays in front of the title." : "Choose an object: then the node changes only that.")
                      : !root.ranges.length ? "The object is not tracked yet, so " + root.without + ". Track it in Logging."
                      : root.gaps.length ? "Not tracked in this clip: " + root.gaps.slice(0, 3).map(function(g) { return root.time(g.from) + " - " + root.time(g.to) + " s" }).join(", ")
                                           + (root.gaps.length > 3 ? ", ..." : "") + (root.between ? ". The tracks above cover it there." : ". The node does nothing there.")
                      : "The object is tracked in the whole clip."
            }

            // ---- where the clip has a mask
            Rectangle {
                id: strip
                objectName: "maskStrip"
                Layout.fillWidth: true
                implicitHeight: 22
                color: "#1a1c1f"; border.color: "#35383d"
                readonly property real a: root.media.path ? root.media.from : 0
                readonly property real b: root.media.path ? root.media.to : 1
                function px(s) { return 1 + (s - a) / Math.max(0.001, b - a) * (width - 2) }
                Repeater {
                    model: root.ranges
                    delegate: Rectangle {
                        required property var modelData
                        objectName: "maskRange"
                        x: strip.px(Math.max(strip.a, modelData.from)); y: 6; height: 10; color: root.object ? root.object.colour : "#1f5f78"; opacity: 0.6
                        width: Math.max(1, strip.px(Math.min(strip.b, modelData.to)) - x)
                        visible: modelData.to > strip.a && modelData.from < strip.b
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

            // ---- how this node uses it
            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                enabled: root.object !== null
                opacity: enabled ? 1 : 0.45
                ColourSlider {
                    objectName: "maskGrow"; Layout.fillWidth: true
                    label: "Shrink / Grow"; from: -50; to: 50; decimals: 0; value: root.m.grow; defaultValue: 0
                    onMoved: function(v) { root.set("grow", Math.round(v), true) }
                    onTyped: function(v) { root.set("grow", Math.round(v)) }
                    onResetRequested: root.set("grow", 0)
                }
                ColourSlider {
                    objectName: "maskSoft"; Layout.fillWidth: true
                    label: "Softness"; from: 0; to: 100; decimals: 0; value: root.m.soft; defaultValue: 0
                    onMoved: function(v) { root.set("soft", Math.round(v), true) }
                    onTyped: function(v) { root.set("soft", Math.round(v)) }
                    onResetRequested: root.set("soft", 0)
                }
            }
            RowLayout {
                enabled: root.object !== null
                spacing: 10
                Check { objectName: "maskInvert"; text: "Invert"; checked: root.m.invert; onToggled: { root.set("invert", checked); checked = Qt.binding(function() { return root.m.invert }) }
                        ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: root.between ? "Everything but the object stays in front" : "The node changes everything but the object" }
                Check {
                    objectName: "maskFine"; text: "Fine edges"; enabled: root.fineThere
                    checked: root.fineThere && root.m.fine
                    onToggled: { root.set("fine", checked); checked = Qt.binding(function() { return root.fineThere && root.m.fine }) }
                    ToolTip.visible: hovered; ToolTip.delay: 500
                    ToolTip.text: root.fineThere ? "Use the fine edges the object has" : "The object has no fine edges: switch them on in Logging"
                }
                Check { objectName: "maskShow"; text: "Show the mask"; checked: root.shown; onToggled: root.shown = checked
                        ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "In the object's colour over the picture, while this palette is open" }
            }
        }
    }
}
