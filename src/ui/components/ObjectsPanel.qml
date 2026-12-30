import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
import "../colour"

// The Objects tab under Logging's Clip Monitor: the objects of the recording that is loaded there.
// Click one on the monitor's picture, correct it, and follow it through the whole clip or from In to
// Out. What is tracked stays with the object; a later tracking only adds what is missing.
Item {
    id: root
    property var task: null                 // ObjectTask
    property var timelines: null            // TimelineStore
    property string file: ""                // "" = nothing that can have objects is loaded
    property string why: ""                 // then: the reason
    property string itemId: ""              // the file in the bin, whose In and Out count
    property real seconds: 0                // length of the file
    property real fps: 25
    property real milliseconds: 0           // where the monitor is
    property var tc: function(s) { return s.toFixed(1) }
    signal seekRequested(real s)
    signal modelsRequested()

    readonly property var store: task ? task.store : null
    readonly property real frame: 1 / Math.max(1, fps)
    // the picture that is shown there: its start, and a little for the rounding
    readonly property real position: Math.floor((milliseconds + 1) / 1000 / frame) * frame + 0.0005
    function settle() { seekRequested(position + frame / 2) }
    Binding { target: root.task; property: "frame"; value: root.frame; when: root.visible && root.file !== "" }
    Binding { target: root.task; property: "open"; value: root.visible && root.file !== "" }
    Binding { target: root.task; property: "shown"; value: ({ clip: root.file, node: root.objectId, t: root.position }); when: root.visible }

    // ---- which object
    readonly property var objects: store && file !== "" ? store.of(file) : []
    property var chosen: new Map()          // file -> id
    property int choices: 0
    readonly property string objectId: { choices; var id = chosen.get(file); return objects.some(function(o) { return o.id === id }) ? id : objects.length ? objects[0].id : "" }
    readonly property var object: objects.find(function(o) { return o.id === objectId }) || null
    function choose(id) { chosen.set(file, id); choices++; note = "" }
    function chooseOf(path, id) { chosen.set(path, id); choices++ }        // (its file may still be loading)
    property string tool: "add"
    property bool shown: true
    property string note: ""
    onFileChanged: { note = ""; tool = "add" }
    onPositionChanged: note = ""
    onObjectIdChanged: note = ""
    onToolChanged: note = ""
    Connections { target: root.task; ignoreUnknownSignals: true; function onDoneChanged() { if (root.task.last && root.task.last.path === root.file && root.task.last.id === root.objectId) root.note = root.task.trackNote } }
    function firstClick(x, y) {
        if (!task.modelReady) { note = "Download a model first (Models...)."; return }
        if (tool !== "add") { tool = "add" }
        var id = store.add(file)
        choose(id)
        note = task.addPoint(file, id, position, x, y, true)
        if (note !== "") store.undo(file)
    }

    // ---- the part to track
    property bool inOut: false
    property int markNotes: 0
    Connections { target: Backend; function onBinMarksChanged() { root.markNotes++ } }
    readonly property var marks: { markNotes; return itemId ? Backend.binMarks(itemId) : [-1, -1] }
    readonly property bool marked: marks[0] >= 0 || marks[1] >= 0
    readonly property real from: inOut && marks[0] >= 0 ? marks[0] * frame : 0
    readonly property real to: inOut && marks[1] >= 0 ? Math.min(seconds, (marks[1] + 1) * frame) : seconds
    readonly property var gaps: object ? store.missing(object, from, to, frame) : []
    readonly property int pictures: { var n = 0; gaps.forEach(function(g) { n += Math.max(1, Math.round((g.to - g.from) / frame)) }); return n }
    function lasts(s) { return s < 90 ? Math.max(1, Math.round(s)) + " s" : s < 5400 ? Math.round(s / 60) + " min" : (s / 3600).toFixed(1) + " h" }
    readonly property string estimate: {
        if (!object || !has) return ""
        if (inOut && !marked) return "No In or Out is set on this clip."
        if (pictures === 0) return "This part is tracked."
        var ms = task.msPerFrame
        return pictures + (pictures === 1 ? " frame" : " frames") + " to track, " + (ms > 0 ? "about " + lasts(pictures * ms / 1000) : "the time is known after the first tracking")
    }
    readonly property bool usable: !!task && task.modelReady && file !== ""
    readonly property bool has: !!object && (object.points.length > 0 || object.layers.length > 0)
    readonly property bool canTrack: usable && has && !task.working && (!inOut || marked)
    readonly property bool here: !!task && task.chain !== null && task.chain.path === file && task.chain.id === objectId
    readonly property bool busyHere: !!task && (task.chain !== null && task.chain.path === file || task.edgeJob !== null && task.edgeJob.clip === file)
    function track(direction, again) { note = task.start(file, objectId, from, to, position, direction, again) }
    readonly property var shot: has ? (task.revision, task.shotAt(file, objectId, position)) : null
    readonly property bool corrected: has && !task.working && (task.revision, task.corrected(file, objectId, position)) !== null
    readonly property bool tracked: has && (task.revision, task.trackedAt(file, objectId, position)) !== ""
    readonly property bool unfinished: has && object.fine && !task.working && (task.revision, task.rough(file, objectId)).length > 0
    readonly property string problem: has && task.trackProblem && task.trackProblem.clip === file && task.trackProblem.node === objectId ? task.trackProblem.text : ""
    function covered(o) { var s = 0; store.ranges(o).forEach(function(r) { s += Math.min(r.to, root.seconds) - r.from }); return Math.max(0, s) }
    function status(o) {
        if (task.chain !== null && task.chain.path === file && task.chain.id === o.id) return "tracking " + Math.floor(MaskTracker.progress * 100) + " %"
        if (task.edgeJob !== null && task.edgeJob.clip === file && task.edgeJob.node === o.id) return "edges " + Math.floor(MaskEdges.progress * 100) + " %"
        if (!o.points.length && !o.layers.length) return "not clicked yet"
        var s = covered(o)
        return s <= 0 ? "not tracked" : !store.missing(o, 0, seconds, frame).length ? "tracked, whole clip" : "tracked " + s.toFixed(1) + " of " + seconds.toFixed(1) + " s"
    }

    // ---- tracked masks of this file that belong to no object any more
    property var lost: []                   // ObjectMask.lost()
    function readLost() {
        if (!visible || file === "" || task.working) return
        if (timelines) timelines.captureActive()
        lost = ObjectMask.lost(file, (timelines ? JSON.stringify(timelines.getTimelinesJSONObject()) : "") + JSON.stringify(Stills.toJson()) + store.usedText())
    }
    Timer { id: lostSoon; interval: 300; onTriggered: root.readLost() }
    Connections { target: root.store; ignoreUnknownSignals: true; function onRevisionChanged() { if (root.visible) lostSoon.restart() } }
    function bringBack(row) {
        choose(store.bringBack(file, row))
        lost = lost.filter(function(r) { return r.file !== row.file })
        if (!lost.length) lostList.close()
    }

    // ---- the clips of the timelines that show a part of the file in which this object is not tracked
    property var clips: []                  // [{timeline, from, to}]
    function readClips() {
        var out = []
        if (visible && timelines && file !== "") {
            timelines.captureActive()
            timelines.order.forEach(function(id) {
                var it = timelines.items.get(id)
                ;(it && it.state && it.state.clips || []).forEach(function(c) {
                    if (c.hasVideo === false || c.clipKind || !c.itemPath || Speech.plainPath(c.itemPath) !== file) return
                    out.push({ timeline: it.name, from: c.sourceOffset || 0, to: (c.sourceOffset || 0) + c.durationSeconds * (c.speed || 1) })
                })
            })
        }
        clips = out
    }
    onVisibleChanged: { Qt.callLater(readClips); lostSoon.restart() }
    readonly property string clipsOf: file
    onClipsOfChanged: { lost = []; lostList.close(); Qt.callLater(readClips); lostSoon.restart() }
    Connections { target: root.timelines; ignoreUnknownSignals: true; function onRevisionChanged() { if (root.visible) Qt.callLater(root.readClips) } }
    readonly property var open: has ? clips.map(function(c) { return { clip: c, gaps: store.missing(object, c.from, Math.min(c.to, seconds), frame) } }).filter(function(c) { return c.gaps.length > 0 }) : []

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
    component Choice: ComboBox {
        id: box
        property var names: []
        implicitHeight: 24
        font.pixelSize: 11
        model: names
        delegate: ItemDelegate {
            required property string modelData
            required property int index
            width: ListView.view ? ListView.view.width : 200
            height: 26
            highlighted: box.highlightedIndex === index
            contentItem: Text { text: modelData; color: "white"; font.pixelSize: 11 }
        }
    }

    Text {
        objectName: "objectsWhy"
        visible: root.file === ""
        anchors.centerIn: parent
        width: parent.width - 20
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.WordWrap
        text: root.why
        color: "#8a8f96"; font.pixelSize: 12
    }

    RowLayout {
        anchors.fill: parent
        visible: root.file !== ""
        spacing: 10

        // ---- the objects of this recording
        ColumnLayout {
            Layout.fillHeight: true
            Layout.preferredWidth: Math.max(170, Math.min(270, root.width * 0.36))
            Layout.maximumWidth: Layout.preferredWidth
            spacing: 5
            RowLayout {
                spacing: 4
                Small { objectName: "objectNew"; text: "New Object"; enabled: root.file !== ""; onClicked: { root.choose(root.store.add(root.file)); root.tool = "add" }
                        ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Then click it on the monitor's picture" }
                Small {
                    objectName: "objectUndo"
                    readonly property string label: root.store && root.file !== "" ? root.store.undoLabel(root.file) : ""
                    Layout.fillWidth: true
                    Layout.maximumWidth: implicitWidth
                    visible: label !== ""
                    enabled: !root.busyHere
                    text: "Undo " + label
                    onClicked: { root.store.undo(root.file); root.note = "" }
                    ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Takes back the last change to the objects of this file"
                }
            }
            ListView {
                id: list
                objectName: "objectList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 3
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}
                // (by id: a row that is being renamed stays when its object changes)
                readonly property string ids: root.objects.map(function(o) { return o.id }).join(",")
                model: ids === "" ? [] : ids.split(",")
                delegate: Rectangle {
                    id: row
                    required property string modelData
                    readonly property var o: root.objects.find(function(x) { return x.id === row.modelData }) || ({ id: "", name: "", colour: "#28c8ff", points: [], layers: [], end: 0 })
                    readonly property bool on: modelData === root.objectId
                    property bool renaming: false
                    objectName: "objectRow"
                    width: ListView.view.width
                    height: 38
                    radius: 3
                    color: on ? "#2f4a63" : rowMouse.containsMouse ? "#33373c" : "#26292d"
                    border.color: on ? "#3daee9" : "#3a3d42"
                    MouseArea { id: rowMouse; anchors.fill: parent; hoverEnabled: true; onClicked: root.choose(row.modelData); onDoubleClicked: row.rename() }
                    function rename() { renaming = true; nameField.text = o.name; nameField.forceActiveFocus(); nameField.selectAll() }
                    Rectangle {
                        objectName: "objectColour"
                        x: 7; anchors.verticalCenter: parent.verticalCenter; width: 14; height: 14; radius: 7
                        color: row.o.colour; border.color: "#d0d3d7"
                        MouseArea { anchors.fill: parent; anchors.margins: -4; cursorShape: Qt.PointingHandCursor; onClicked: { root.choose(row.modelData); colourMenu.popup() } }
                        Menu {
                            id: colourMenu
                            objectName: "objectColours"
                            width: 116
                            padding: 6
                            contentItem: Grid {
                                columns: 4; spacing: 6
                                Repeater {
                                    model: root.store ? root.store.colours : []
                                    Rectangle {
                                        required property string modelData
                                        objectName: "objectColourChoice"
                                        width: 20; height: 20; radius: 10; color: modelData; border.width: row.o.colour === modelData ? 2 : 0; border.color: "white"
                                        MouseArea { anchors.fill: parent; onClicked: { root.store.setColour(root.file, row.o.id, modelData); colourMenu.close() } }
                                    }
                                }
                            }
                        }
                    }
                    Column {
                        x: 29; anchors.verticalCenter: parent.verticalCenter; width: parent.width - x - 28
                        Text { objectName: "objectName"; visible: !row.renaming; width: parent.width; text: row.o.name; color: "white"; font.pixelSize: 12; elide: Text.ElideRight }
                        TextField {
                            id: nameField
                            objectName: "objectNameField"
                            visible: row.renaming
                            width: parent.width; height: 20; padding: 2; font.pixelSize: 12
                            onAccepted: finish(true)
                            Keys.onEscapePressed: finish(false)
                            onActiveFocusChanged: if (!activeFocus && row.renaming) finish(true)
                            function finish(take) { if (!row.renaming) return; row.renaming = false; if (take) root.store.rename(root.file, row.o.id, text) }
                        }
                        Text { objectName: "objectStatus"; width: parent.width; color: "#aeb3b9"; font.pixelSize: 10; elide: Text.ElideRight; text: row.o.id !== "" && root.task ? (root.task.revision, root.status(row.o)) : "" }
                    }
                    Text {
                        objectName: "objectDelete"
                        anchors { right: parent.right; rightMargin: 9; verticalCenter: parent.verticalCenter }
                        visible: row.on || rowMouse.containsMouse || gone.containsMouse
                        enabled: !root.busyHere
                        opacity: enabled ? 1 : 0.35
                        text: "\u00d7"; color: gone.containsMouse ? "#ff6a5e" : "#cfd3d8"; font.pixelSize: 17
                        MouseArea { id: gone; anchors.fill: parent; anchors.margins: -5; hoverEnabled: true; onClicked: { root.choose(row.modelData); deleting.open() } }
                        ToolTip.visible: gone.containsMouse; ToolTip.delay: 500; ToolTip.text: "Delete this object"
                    }
                }
            }
            Small {
                objectName: "objectLost"
                Layout.fillWidth: true
                visible: root.lost.length > 0
                enabled: !root.busyHere
                text: "Bring Back (" + root.lost.length + ")..."
                onClicked: lostList.open()
                ToolTip.visible: hovered; ToolTip.delay: 500
                ToolTip.text: "Tracked masks of this file are still in the project's folder but belong to no object: make objects of them again"
            }
        }

        // ---- the tools
        Flickable {
            id: flick
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: width
            contentHeight: col.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            ColumnLayout {
                id: col
                width: flick.width
                spacing: 6
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 4
                    Choice {
                        id: modelBox
                        objectName: "objectModel"
                        Layout.fillWidth: true
                        enabled: count > 0
                        names: root.task ? root.task.versions.map(function(v) { return v.name }) : []
                        readonly property int chosen: root.task ? root.task.version : -1
                        currentIndex: chosen
                        displayText: chosen >= 0 && chosen < names.length ? names[chosen] : "No model is downloaded"
                        onActivated: function(i) {
                            root.task.choose(root.task.versions[i])
                            currentIndex = Qt.binding(function() { return modelBox.chosen })
                            // what was clicked here is looked for with the new one; a tracked part stays as it is
                            if (root.shot && !root.store.ranges(root.object).some(function(r) { return r.from <= root.position && r.to > root.position })) root.task.again(root.file, root.objectId, root.position)
                        }
                    }
                    Small { objectName: "objectModels"; text: "Models..."; onClicked: root.modelsRequested()
                            ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Settings > AI > Models: download, check and delete" }
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 4
                    Tool { objectName: "objectAdd"; kind: "maskPlus"; enabled: root.usable; on: root.tool === "add"; tip: "Click what belongs to the object (Shift: the other way)"; onClicked: root.tool = "add" }
                    Tool { objectName: "objectSubtract"; kind: "maskMinus"; enabled: root.usable; on: root.tool === "subtract"; tip: "Click a part that does not belong to the object (Shift: the other way)"; onClicked: root.tool = "subtract" }
                    Tool { objectName: "objectPoint"; kind: "maskDelete"; enabled: root.usable; on: root.tool === "delete"; tip: "Click a + or - point to delete it, as if it had never been clicked"; onClicked: root.tool = "delete" }
                    Tool { objectName: "objectShow"; kind: "maskEye"; on: root.shown; tip: "Show the object in its colour over the picture"; onClicked: root.shown = !root.shown }
                    Item { width: 8; height: 1 }
                    Choice {
                        objectName: "objectRange"
                        width: 104
                        names: ["Whole clip", "In\u2013Out"]
                        currentIndex: root.inOut ? 1 : 0
                        onActivated: function(i) { root.inOut = i === 1; currentIndex = Qt.binding(function() { return root.inOut ? 1 : 0 }) }
                        ToolTip.visible: hovered && !popup.visible; ToolTip.delay: 500; ToolTip.text: "What is tracked: the whole clip, or the part between the In and Out set on it"
                    }
                    Small { objectName: "objectTrack"; text: "Track"; enabled: root.canTrack; onClicked: root.track("both")
                            ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Follow the object forward and back. What is tracked already is not made again" }
                    Tool { objectName: "objectReverse"; kind: "trackReverse"; enabled: root.canTrack; tip: "Track only back from here"; onClicked: root.track("reverse") }
                    Tool { objectName: "objectForward"; kind: "trackForward"; enabled: root.canTrack; tip: "Track only forward from here"; onClicked: root.track("forward") }
                    Tool { objectName: "objectStop"; kind: "trackStop"; enabled: !!root.task && root.task.working; tip: "Stop: what is done so far stays"; onClicked: root.task.stop() }
                }
                Text {
                    objectName: "objectEstimate"
                    Layout.fillWidth: true
                    visible: text !== "" && !root.here
                    text: root.estimate
                    color: "#aeb3b9"; font.pixelSize: 11; wrapMode: Text.WordWrap
                }

                // where it is tracked; the brackets: In and Out
                Rectangle {
                    id: strip
                    objectName: "objectStrip"
                    Layout.fillWidth: true
                    implicitHeight: 26
                    color: "#1a1c1f"; border.color: "#35383d"
                    function px(s) { return 1 + Math.max(0, Math.min(1, s / Math.max(0.001, root.seconds))) * (width - 2) }
                    Rectangle { visible: root.inOut && root.marked; x: strip.px(root.from); width: Math.max(2, strip.px(root.to) - x); y: 1; height: parent.height - 2; color: "#40f0b030"; border.color: "#f0b030" }
                    Repeater {
                        model: root.here ? (MaskTracker.progress, MaskTracker.ranges(MaskTracker.track)).concat(root.store.ranges(root.object)) : root.object ? (root.task.revision, root.store.ranges(root.object)) : []
                        delegate: Rectangle {
                            required property var modelData
                            objectName: "objectTracked"
                            x: strip.px(modelData.from); y: 8; height: 10; width: Math.max(1, strip.px(modelData.to) - x)
                            color: root.object ? Qt.darker(root.object.colour, 1.7) : "transparent"
                        }
                    }
                    Repeater {
                        model: root.object ? root.object.points : []
                        delegate: Rectangle { required property var modelData; x: strip.px(modelData.t) - 3; y: 10; width: 6; height: 6; rotation: 45; color: modelData.add ? "#4cd06c" : "#ff6a5e" }
                    }
                    Rectangle { x: strip.px(root.position); y: 1; width: 1; height: parent.height - 2; color: "#ff5a4a" }
                    MouseArea {
                        anchors.fill: parent
                        function go(x) { root.seekRequested(Math.max(0, Math.min(1, x / width)) * root.seconds) }
                        onPressed: function(e) { go(e.x) }
                        onPositionChanged: function(e) { if (pressed) go(e.x) }
                    }
                }
                Text {
                    objectName: "objectNote"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    font.pixelSize: 11
                    color: root.note !== "" || root.store && root.store.problem !== "" || root.problem !== "" || root.shot && root.shot.error ? "#e8b04a" : "#aeb3b9"
                    text: !root.task ? "" : root.store.problem !== "" ? root.store.problem : root.here ? "Tracking: you can go on working meanwhile. The square button stops it, what is done stays."
                          : root.problem !== "" && root.note === root.task.trackNote ? "The tracking broke off. " + root.problem
                          : root.note !== "" ? root.note
                          : root.task.refining ? "Refining the edges: you can go on working meanwhile. The square button stops it."
                          : root.task.working ? "Another object is being tracked."
                          : !root.usable ? "Download a model first (Models...), then click the object in the picture."
                          : root.problem !== "" ? "The tracking broke off. " + root.problem
                          : root.has && root.task.edgeNote !== "" ? root.task.edgeNote
                          : root.shot && root.shot.error ? root.shot.error
                          : !root.has ? "Click the object in the monitor's picture: the whole of it is looked for."
                          : root.corrected ? "This picture was corrected after it had been tracked. The rest stays as it is, unless you track it once more from here:"
                          : root.shot ? (root.shot.note ? "It " + root.shot.note + "\n" : "") + "Is something missing? Click it. Is something too much? Click it with - (or with Shift). When it is right, click Track."
                          : root.tracked ? "Tracked. If it is wrong here, click what is missing, or with - what is too much."
                          : "The object is not tracked here."
                }
                Row {
                    visible: root.corrected
                    spacing: 4
                    Small { objectName: "objectAgainBack"; text: "Track Again Back"; enabled: root.canTrack; onClicked: root.track("reverse", true) }
                    Small { objectName: "objectAgainForward"; text: "Track Again Forward"; enabled: root.canTrack; onClicked: root.track("forward", true) }
                }
                RowLayout {
                    enabled: root.has
                    spacing: 10
                    CheckBox {
                        objectName: "objectFine"; text: "Fine edges"
                        implicitHeight: 22; font.pixelSize: 11
                        checked: !!root.object && root.object.fine
                        onToggled: { root.note = root.task.setFine(root.file, root.objectId, checked); checked = Qt.binding(function() { return !!root.object && root.object.fine }) }
                        ToolTip.visible: hovered; ToolTip.delay: 500
                        ToolTip.text: "Hair, fur and blurred edges: a second model (ViTMatte) goes along the edge of every mask, once"
                    }
                    Small { objectName: "objectFineGoOn"; text: "Go on"; visible: root.unfinished; onClicked: root.note = root.task.refine(root.file, root.objectId)
                            ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Some frames have no fine edges yet" }
                }
                Text {
                    objectName: "objectClips"
                    Layout.fillWidth: true
                    visible: root.open.length > 0
                    wrapMode: Text.WordWrap
                    color: "#ffcc66"; font.pixelSize: 11
                    text: visible ? "\u26a0 " + (root.open.length === 1 ? "A clip on a timeline shows" : root.open.length + " clips on the timelines show") + " a part where this object is not tracked: "
                                    + root.open.slice(0, 3).map(function(c) { return c.clip.timeline + ", " + root.tc(c.gaps[0].from) + "\u2013" + root.tc(c.gaps[c.gaps.length - 1].to) }).join("; ") + (root.open.length > 3 ? " ..." : "") : ""
                }
            }
        }
    }

    Popup {
        id: lostList
        objectName: "objectLostList"
        parent: root
        x: Math.round((root.width - width) / 2); y: 8
        width: Math.min(440, root.width - 20)
        height: Math.min(implicitHeight, root.height - 16)
        modal: true
        padding: 12
        background: Rectangle { radius: 4; color: "#33373c"; border.color: "#5a5e64" }
        contentItem: ColumnLayout {
            spacing: 8
            Text {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: "white"; font.pixelSize: 12
                text: "Tracked masks made of a file of this name. No object uses them any more."
            }
            ListView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredHeight: contentHeight
                clip: true
                spacing: 4
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}
                model: root.lost
                delegate: Rectangle {
                    id: lostRow
                    required property var modelData
                    width: ListView.view.width
                    height: 54
                    radius: 3
                    color: "#26292d"; border.color: "#3a3d42"
                    Rectangle {
                        x: 4; anchors.verticalCenter: parent.verticalCenter; width: 82; height: 46; color: "#101214"
                        Image { objectName: "objectLostPicture"; anchors.fill: parent; fillMode: Image.PreserveAspectFit; sourceSize.width: 164; asynchronous: true; cache: false
                                source: lostList.opened ? "image://objectmask/" + encodeURIComponent(lostRow.modelData.picture) + "/0/0/0-28c8ff" : "" }
                    }
                    Column {
                        x: 94; anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - x - backButton.width - 12
                        spacing: 2
                        Text { width: parent.width; elide: Text.ElideRight; color: "white"; font.pixelSize: 12; text: root.tc(lostRow.modelData.from) + " \u2013 " + root.tc(lostRow.modelData.to) }
                        Text { width: parent.width; elide: Text.ElideRight; color: "#aeb3b9"; font.pixelSize: 10; text: lostRow.modelData.frames + " frames, " + lostRow.modelData.when }
                    }
                    Small {
                        id: backButton
                        objectName: "objectBringBack"
                        anchors { right: parent.right; rightMargin: 6; verticalCenter: parent.verticalCenter }
                        text: "Bring Back"
                        onClicked: root.bringBack(lostRow.modelData)
                    }
                }
            }
            Small { objectName: "objectLostClose"; Layout.alignment: Qt.AlignRight; text: "Close"; onClicked: lostList.close() }
        }
    }

    Popup {
        id: deleting
        objectName: "objectDeleting"
        parent: root
        x: Math.round((root.width - width) / 2); y: 20
        width: Math.min(380, root.width - 20)
        modal: true
        padding: 12
        background: Rectangle { radius: 4; color: "#33373c"; border.color: "#5a5e64" }
        readonly property var users: opened && root.object ? root.store.usersOf(root.object.id) : []
        contentItem: ColumnLayout {
            spacing: 10
            Text {
                objectName: "objectDeletingText"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                textFormat: Text.PlainText
                color: "white"; font.pixelSize: 12
                text: !root.object ? "" : "Delete \"" + root.object.name + "\"?"
                      + (root.covered(root.object) > 0 ? " " + root.covered(root.object).toFixed(1) + " s of it are tracked." : "")
                      + (deleting.users.length ? "\nIt is used here: " + deleting.users.join(", ") : "\nNo clip uses it.") + "\nUndo on this tab brings it back."
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                Small { objectName: "objectDeletingNo"; text: "Cancel"; onClicked: deleting.close() }
                Small { objectName: "objectDeletingYes"; text: "Delete"; onClicked: { root.store.remove(root.file, root.objectId); deleting.close() } }
            }
        }
    }
}
