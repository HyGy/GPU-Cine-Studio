import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// The Stabilisation tab under Logging's Clip Monitor: the recording that is loaded there, made steady
// as a whole or from In to Out (Stabiliser.h). Every try is a version of its own, so a worse one can be left.
// A version is a small video first; the one that is good is made in full size from the same movement.
// The parts of the picture are found and shown (StabiliseMonitor.qml); nothing is done with them yet.
Item {
    id: root
    // What the monitor shows: a recording, or a version of one; the tab always belongs to the recording.
    property string monitorFile: ""
    property int monitorWidth: 0
    property int monitorHeight: 0
    property real monitorFps: 25
    property real monitorSeconds: 0
    property real monitorMs: 0
    signal showRequested(string path, real s)
    readonly property var version: { Stabiliser.revision; return monitorFile !== "" ? Stabiliser.versionOf(monitorFile) : ({}) }      // that is shown, {} = the recording
    readonly property string nowFile: version.media || monitorFile
    property string changing: ""            // from one to the other: the monitor does not know the size for a moment
    onNowFileChanged: if (nowFile !== "") changing = ""
    Timer { running: root.changing !== ""; interval: 5000; onTriggered: root.changing = "" }
    readonly property string file: nowFile || changing      // "" = nothing that can be made steady is loaded
    property string why: ""                 // then: the reason
    readonly property string itemId: { binNotes; return file !== "" ? Backend.projectBinModel.itemIdForPath(file) : "" }      // the file in the bin, whose In and Out count
    property var length: ({ file: "", s: 0 })       // of the recording, for when a version is in the monitor
    onMonitorSecondsChanged: noteLength()
    onMonitorFileChanged: noteLength()
    function noteLength() { if (monitorFile !== "" && !version.id && monitorSeconds > 0) length = { file: monitorFile, s: monitorSeconds } }
    readonly property real seconds: length.file === file ? length.s : version.to || 0
    readonly property int pictureWidth: version.width || monitorWidth
    readonly property int pictureHeight: version.height || monitorHeight
    // The camera: what the file says; one chosen by hand counts for all recordings of the same camera and size.
    property int cameraNotes: 0
    readonly property string cameraModel: { cameraNotes; return file !== "" ? Cameras.modelOf(file) : "" }
    readonly property string cameraKey: "stabilise/cameras/" + (cameraModel || "unknown").replace(/[^A-Za-z0-9]+/g, "-") + "-" + pictureWidth + "x" + pictureHeight
    readonly property string pickedCamera: { cameraNotes; return String(Backend.getSetting(cameraKey, "")) }
    readonly property string foundCamera: cameraModel !== "" ? Cameras.match(cameraModel, pictureWidth, pictureHeight, fps).id || "" : ""
    readonly property string camera: pickedCamera || foundCamera        // Cameras.camera(), "" = not known
    Connections { target: Cameras; function onModelRead(path) { if (path === root.file) root.cameraNotes++ } }
    property var task: null                 // ObjectTask: a click that corrects a part is an object of its own
    readonly property real fps: version.fps || monitorFps
    readonly property real milliseconds: monitorMs + (version.from || 0) * 1000      // where the monitor is, in the recording
    signal seekRequested(real s)
    signal modelsRequested()

    readonly property real frame: 1 / Math.max(1, fps)
    // what is stabilised: "" = the whole clip, else one of its parts kept from In to Out
    property string range: ""
    property int binNotes: 0
    Connections { target: Backend.projectBinModel; function onTimelineClipsSynced() { root.binNotes++ } }
    readonly property var kept: { binNotes; return itemId ? Backend.projectBinModel.keptParts(itemId) : [] }
    readonly property var ranges: [""].concat(kept.map(function(p) { return p.id }))
    readonly property var part: kept.filter(function(p) { return p.id === range })[0] || null
    function clock(s) { return Math.floor(s / 60) + ":" + (s % 60 < 9.95 ? "0" : "") + (s % 60).toFixed(1) }
    readonly property real from: part ? part.off : 0
    readonly property real to: part ? part.off + part.len : seconds

    // ---- what can be set: first what works on every recording, then what needs something to hold on to
    readonly property var always: [
        { id: "smoothing", name: "Smoothing", from: 0.1, to: 3, start: 0.8, unit: "s", tip: "How long a movement of the camera must last to stay. More: calmer, but curves are followed later" },
        { id: "zoom", name: "Zoom", from: 1, to: 2, start: 1.4, unit: "x", tip: "How much of the edge may be cut off to have room for the correction.\nWhere it is not enough the picture is less calm for a moment" }
    ]
    readonly property var extras: [
        { id: "bounce", name: "Road bounce", from: 0, to: 100, start: 50, unit: "%", tip: "Takes out how much the camera itself is thrown up and down" },
        { id: "near", name: "Near things", from: 0, to: 100, start: 50, unit: "%", later: true, tip: "Near things are moved on their own. Too much bends bushes and slopes" },
        { id: "hills", name: "Hold the hills", from: 0, to: 100, start: 100, unit: "%", later: true, tip: "Keeps the far hills still. Does nothing where there are none" },
        { id: "sky", name: "Calm the sky", from: 0, to: 100, start: 100, unit: "%", later: true, tip: "Takes out the flicker of clouds and far hills" }
    ]

    // ---- the parts of the picture (PictureParts.h): found by a model wherever the monitor stands
    readonly property real position: Math.floor((milliseconds + 1) / 1000 / frame) * frame + 0.0005       // the picture that is shown: its start, and a little for the rounding
    property bool playing: false
    readonly property var partsModels: AiModels.models.filter(function(m) { return m.info.task === "picture-parts" && m.state === "ready" })
    readonly property var depthModels: AiModels.models.filter(function(m) { return m.info.task === "depth" && m.state === "ready" })
    property string wantedParts: String(Backend.getSetting("stabilise/partsModel", ""))
    property string wantedDepth: String(Backend.getSetting("stabilise/depthModel", ""))
    function pick(list, id) { return list.find(function(m) { return m.modelId === id }) || list[list.length - 1] || null }     // (the list goes from fast to accurate)
    readonly property var partsModel: pick(partsModels, wantedParts)
    readonly property var depthModel: pick(depthModels, wantedDepth)
    readonly property string partsId: partsModel ? partsModel.modelId : ""
    readonly property string depthId: depthModel ? depthModel.modelId : ""
    property int hiddenParts: Number(Backend.getSetting("stabilise/hiddenParts", 0))       // one bit each
    readonly property int shownParts: 1023 & ~hiddenParts
    property bool colours: String(Backend.getSetting("stabilise/colours", true)) !== "false"     // the parts in their colours
    property bool grid: String(Backend.getSetting("stabilise/grid", false)) === "true"           // a grid on the surfaces
    function showColours(on) { colours = on; Backend.setSetting("stabilise/colours", on) }
    function showGrid(on) { grid = on; Backend.setSetting("stabilise/grid", on) }
    function showPart(i, on) { hiddenParts = on ? hiddenParts & ~(1 << i) : hiddenParts | 1 << i; Backend.setSetting("stabilise/hiddenParts", hiddenParts) }
    readonly property bool looking: visible && file !== "" && !version.id && changing === "" && !playing && partsId !== "" && shownParts !== 0
    readonly property var look: looking ? [file, position, partsId, depthId] : null
    onLookChanged: if (look) soon.restart(); else { soon.stop(); PictureParts.look("", 0, "", "") }
    Timer { id: soon; interval: 200; onTriggered: if (root.look) PictureParts.look(root.look[0], root.look[1], root.look[2], root.look[3]) }
    readonly property var found: look ? (PictureParts.revision, PictureParts.at(look[0], look[1], look[2], look[3])) : ({})
    // The kinds that are listed: what was found in this picture (until the next is known: in the one before), what was corrected, what clicks make.
    property var seen: []
    function isThere(share, part) { return share >= (part === 2 ? 0.0001 : 0.002) }       // (a far motorcycle is small, and it matters)
    onFoundChanged: if (found.share) seen = found.share
    readonly property var allKinds: PictureParts.kinds.map(function(k) { return { part: k.part, name: k.name, colour: k.colour } })
    readonly property var kinds: allKinds.filter(function(k) { return isThere(seen[k.part], k.part) || k.part === clickPart || corrections.some(function(c) { return c.part === k.part }) })
    readonly property var otherKinds: allKinds.filter(function(k) { return kinds.indexOf(k) < 0 })
    // What is known of the picture that is shown, for the AI tool get_clip_monitor.
    function partsState() {
        var o = { note: partsNote, view: (colours ? ["parts"] : []).concat(grid && found.depth ? ["depth grid"] : []).join(", ") }
        if (partsId !== "") o.model = partsId
        if (found.depth) o.depthModel = depthId
        if (found.share) o.parts = allKinds.filter(function(k) { return isThere(found.share[k.part], k.part) }).map(function(k) { return { name: k.name, share: Math.round(found.share[k.part] * 1000) / 1000, shown: (shownParts >> k.part & 1) === 1 } })
        if (corrections.length) o.corrected = corrections.map(function(c) { return allKinds.find(function(k) { return k.part === c.part }).name })
        return o
    }
    function share(i) { return found.share && corrections.length === 0 ? "  " + (found.share[i] < 0.005 ? (found.share[i] > 0 ? "<1" : "0") : Math.round(found.share[i] * 100)) + " %" : "" }

    // ... and what the user says it is: a click, and SAM finds the thing there
    property int clickPart: -1              // what a click makes of the thing, -1 = not chosen yet
    property string clickNote: ""
    readonly property var store: task ? task.store : null
    Binding { target: root.task; property: "frame"; value: root.frame; when: root.visible && root.file !== "" }
    readonly property var corrections: store && task && file !== "" && visible
        ? (task.revision, store.partsOf(file).map(function(o) { return { id: o.id, part: o.part, mask: task.nameAt(file, o.id, position), shot: task.shotAt(file, o.id, position) } }).filter(function(c) { return c.mask !== "" || c.shot }))
        : []
    readonly property bool correcting: corrections.some(function(c) { return c.shot && !c.shot.error && !c.shot.look && c.mask === "" || root.task.busy(root.file, c.id, root.position) })
    readonly property string picture: found.id ? "image://pictureparts/" + encodeURIComponent(found.id + "/" + (shownParts + (grid ? 1024 : 0) + (colours ? 0 : 2048)) + "/" + corrections.filter(function(c) { return c.mask !== "" }).map(function(c) { return c.part + "=" + c.mask }).join("|")) : ""
    function click(x, y) {
        if (!found.id) return
        if (clickPart < 0) { clickNote = "First choose what the thing is: the round button behind a part, or Other..."; return }
        if (!task.modelReady) { clickNote = "To correct a part by a click, download a SAM model (Models..., Object Mask)."; return }
        var id = store.addPart(file, clickPart)
        clickNote = task.addPoint(file, id, position, x, y, true)
        if (clickNote !== "") store.removePart(file, id)
    }
    function takeBack() { if (corrections.length) { clickNote = ""; store.removePart(file, corrections[corrections.length - 1].id) } }
    readonly property var wrong: corrections.find(function(c) { return c.shot && c.shot.error }) || null
    onWrongChanged: if (wrong) Qt.callLater(function() { if (root.wrong) { root.clickNote = root.wrong.shot.error; root.store.removePart(root.file, root.wrong.id) } })
    onPositionChanged: clickNote = ""
    onFileChanged: { clickNote = ""; clickPart = -1; seen = [] }
    readonly property string partsNote: partsId === "" ? "Download a model for the parts of the picture first (Models...)."
        : clickNote !== "" ? clickNote : version.id ? "The parts are shown on the recording itself (Original)." : shownParts === 0 ? "No part is switched on." : playing ? "The parts are shown when the picture stands."
        : found.error ? found.error : !found.id ? "Looking at the picture... (the first time the model is loaded too)" : correcting ? "Finding what was clicked..."
        : depthId === "" ? "For the distances download a distance model too (Models...)." : !found.depth ? "Measuring the distances..." : grid ? "The grid lies on the ground and the walls as the model sees them: farther away only every second, fourth... line is drawn. On an even road the lines are straight; where they bend without a reason, the distance is wrong there."
        : "Mountains, plants and other still things: near ones are lighter, far ones darker."

    property var values: start()
    property var off: ({})                  // extras that are switched off
    function start() { var v = {}; always.concat(extras).forEach(function(s) { v[s.id] = s.start }); return v }
    function set(id, v) { var n = Object.assign({}, values); n[id] = v; values = n }
    function turn(id, on) { var n = Object.assign({}, off); n[id] = !on; off = n }

    // ---- the stabilising
    readonly property var flowModels: AiModels.models.filter(function(m) { return m.info.task === "motion" && m.state === "ready" })
    property string wantedFlow: String(Backend.getSetting("stabilise/flowModel", ""))
    readonly property var flowModel: pick(flowModels, wantedFlow)
    property bool wide: String(Backend.getSetting("stabilise/wide", true)) !== "false"       // 16:9 whatever the recording is
    readonly property bool squarish: pictureWidth > 0 && Math.abs(pictureWidth / pictureHeight - 16 / 9) > 0.02 && pictureWidth > pictureHeight
    readonly property var versions: { Stabiliser.revision; return file !== "" ? Stabiliser.versions(file) : [] }
    property string versionNote: ""
    property string asking: ""              // id of the version that is to be deleted, if the second click comes
    function make() {
        versionNote = Stabiliser.start({ media: file, from: from, to: to, fps: fps, width: pictureWidth, height: pictureHeight, flow: flowModel ? flowModel.modelId : "", depth: depthId, camera: camera,
                                         smoothing: values.smoothing, zoom: values.zoom, bounce: off.bounce ? 0 : values.bounce / 100, aspect: squarish && wide ? "16:9" : "" })
    }
    function show(v) {                      // null = the recording
        var path = v ? v.full || v.small : file, at = milliseconds / 1000
        versionNote = ""; asking = ""
        if (path === "") { versionNote = "The video of this version is not there any more."; return }
        if (v) values = Object.assign({}, values, { smoothing: v.smoothing, zoom: v.zoom, bounce: v.bounce * 100 })
        if (path === monitorFile) return
        changing = file
        showRequested(path, v ? Math.max(0, Math.min(v.to - v.from - frame, at - v.from)) : at)
    }
    function inBin(v) { binNotes; return Backend.projectBinModel.itemIdForPath(v.small) !== "" && v.small !== "" || v.full !== "" && Backend.projectBinModel.itemIdForPath(v.full) !== "" }
    function remove(v) {
        if (inBin(v)) { versionNote = "\"" + v.name + "\" is in the Project Bin: take it out there first."; return }
        if (asking !== v.id) { asking = v.id; return }
        if (version.id === v.id) show(null)
        asking = ""
        Stabiliser.remove(v.id)
    }
    function toBin(v) { var path = v.full || v.small; if (path !== "") { Backend.projectBinModel.addFile(path); binNotes++ } }
    Connections {
        target: Stabiliser
        // the new one is shown, if the user is still here
        function onMade(id, path) { if (!root.visible || root.playing) return; var v = root.versions.find(function(x) { return x.id === id }); if (v) root.show(v) }
    }
    readonly property string note: versionNote !== "" ? versionNote : Stabiliser.error !== "" ? Stabiliser.error
        : !flowModel ? "Download a model for the motion first: SEA-RAFT (Models...)." : depthId === "" ? "Download a distance model first (Models...)."
        : version.id && version.empty > 0 ? "In " + version.empty + " frames the edge of the recording is seen: more zoom or less smoothing helps."
        : version.id && version.tight > 0 ? "In " + version.tight + " of " + version.pictures + " frames the picture is less calm, or the edge of the recording would be seen: more zoom helps."
        : camera === "" ? "The camera is not known: its lens is estimated from the recording." : ""

    component Small: Button { implicitHeight: 24; font.pixelSize: 11 }
    component Choice: ComboBox {
        id: box
        property var names: []
        property int at: -1         // the chosen one, for a list that changes: a ComboBox goes to its first entry then
        function settleAt() { if (at >= 0) currentIndex = at }
        onAtChanged: Qt.callLater(settleAt)
        onCountChanged: Qt.callLater(settleAt)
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
    // one value with its slider; always two beside each other, where they do not fit even at their shortest the field scrolls
    readonly property int shortest: 2 * 250 + 6
    readonly property int valueWidth: Math.max(250, Math.min(330, Math.floor((col.width - 6) / 2)))
    component Head: Text { color: "#8a8f96"; font.pixelSize: 11; font.bold: true }
    component Value: RowLayout {
        id: line
        property var setting: ({ id: "", name: "", from: 0, to: 1, start: 0, unit: "", tip: "" })
        property bool extra: false
        readonly property bool on: !root.off[setting.id] && !setting.later
        readonly property int decimals: setting.to > 10 ? 0 : 2
        readonly property real value: root.values[setting.id]
        function put(v) { if (!isNaN(v)) root.set(setting.id, Math.max(setting.from, Math.min(setting.to, v))) }
        width: root.valueWidth
        spacing: 6
        CheckBox {
            visible: line.extra
            objectName: "stabOn_" + line.setting.id
            implicitHeight: 20; implicitWidth: 20; padding: 0
            checked: line.on
            enabled: !line.setting.later
            onToggled: root.turn(line.setting.id, checked)
            Accessible.name: line.setting.name
        }
        Text {
            Layout.preferredWidth: line.extra ? 84 : 110
            text: line.setting.name
            color: line.on ? "#dfe2e5" : "#7c8188"; font.pixelSize: 11; elide: Text.ElideRight
            HoverHandler { id: over }
            ToolTip.visible: over.hovered; ToolTip.delay: 500; ToolTip.text: (line.setting.later ? "Not ready yet: does nothing. " : "") + line.setting.tip
        }
        Slider {
            objectName: "stabSlider_" + line.setting.id
            Layout.fillWidth: true
            implicitHeight: 20
            enabled: line.on
            from: line.setting.from; to: line.setting.to
            value: line.value
            onMoved: line.put(value)
        }
        TextField {
            id: field
            objectName: "stabValue_" + line.setting.id
            implicitWidth: 52; implicitHeight: 20
            padding: 0; leftPadding: 4; rightPadding: 4
            enabled: line.on
            font.pixelSize: 11
            horizontalAlignment: Text.AlignRight
            selectByMouse: true
            validator: RegularExpressionValidator { regularExpression: /[0-9]*[.,]?[0-9]*/ }      // (a point or a comma, whatever the language of the computer)
            readonly property string shown: line.value.toFixed(line.decimals)
            onShownChanged: text = shown
            Component.onCompleted: text = shown
            onEditingFinished: { line.put(parseFloat(text.replace(",", "."))); text = shown }
        }
        Text { Layout.preferredWidth: 12; text: line.setting.unit; color: "#8a8f96"; font.pixelSize: 11 }
    }

    Text {
        objectName: "stabWhy"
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

        // ---- the tries of this recording
        ColumnLayout {
            Layout.fillHeight: true
            Layout.preferredWidth: Math.max(150, Math.min(230, root.width * 0.28))
            Layout.maximumWidth: Layout.preferredWidth
            spacing: 5
            Head { text: "Versions" }
            Rectangle {
                objectName: "stabOriginal"
                Layout.fillWidth: true
                implicitHeight: 38
                radius: 3
                color: !root.version.id ? "#2f4a63" : originalArea.containsMouse ? "#3a3e44" : "#26292c"; border.color: !root.version.id ? "#3daee9" : "#46494e"
                MouseArea { id: originalArea; anchors.fill: parent; hoverEnabled: true; onClicked: root.show(null) }
                Column {
                    x: 8; anchors.verticalCenter: parent.verticalCenter; width: parent.width - 16
                    Text { width: parent.width; text: "Original"; color: "white"; font.pixelSize: 12; elide: Text.ElideRight }
                    Text { width: parent.width; text: "as it was recorded"; color: "#aeb3b9"; font.pixelSize: 10; elide: Text.ElideRight }
                }
            }
            // what is being made
            Rectangle {
                objectName: "stabWorking"
                visible: Stabiliser.busy
                Layout.fillWidth: true
                implicitHeight: workColumn.implicitHeight + 12
                radius: 3
                color: "#26292c"; border.color: "#46494e"
                ColumnLayout {
                    id: workColumn
                    anchors { left: parent.left; right: parent.right; top: parent.top; margins: 6 }
                    spacing: 4
                    Text { objectName: "stabStep"; Layout.fillWidth: true; wrapMode: Text.WordWrap; text: Stabiliser.step; color: "#dfe2e5"; font.pixelSize: 11 }
                    RowLayout {
                        spacing: 6
                        Rectangle {
                            Layout.fillWidth: true; implicitHeight: 6; radius: 3; color: "#15171a"
                            Rectangle { width: parent.width * Stabiliser.progress; height: parent.height; radius: 3; color: "#3daee9" }
                        }
                        Text { text: Math.round(Stabiliser.progress * 100) + " %"; color: "#aeb3b9"; font.pixelSize: 11 }
                        Small { objectName: "stabCancel"; text: "Cancel"; onClicked: Stabiliser.cancel() }
                    }
                }
            }
            ListView {
                id: list
                objectName: "stabVersions"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 4
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}
                model: root.versions
                delegate: Rectangle {
                    id: row
                    required property var modelData
                    readonly property bool shown: root.version.id === modelData.id
                    property bool naming: false
                    objectName: "stabVersion_" + modelData.number
                    width: ListView.view ? ListView.view.width : 100
                    height: rowColumn.implicitHeight + 10
                    radius: 3
                    color: shown ? "#2f4a63" : rowArea.containsMouse ? "#3a3e44" : "#26292c"; border.color: shown ? "#3daee9" : "#46494e"
                    MouseArea { id: rowArea; anchors.fill: parent; hoverEnabled: true; onClicked: root.show(row.modelData); onDoubleClicked: row.naming = true }
                    ToolTip.visible: rowArea.containsMouse && !naming; ToolTip.delay: 700
                    ToolTip.text: (shown ? "In the monitor" : "Click: to the monitor, at the same place") + ". Double click: another name"
                    Column {
                        id: rowColumn
                        x: 8; y: 5; width: parent.width - 16
                        spacing: 2
                        Text { visible: !row.naming; width: parent.width; text: row.modelData.name; color: "white"; font.pixelSize: 12; elide: Text.ElideRight }
                        TextField {
                            objectName: "stabName_" + row.modelData.number
                            visible: row.naming
                            width: parent.width; implicitHeight: 22
                            padding: 0; leftPadding: 4; font.pixelSize: 12; selectByMouse: true
                            onVisibleChanged: if (visible) { text = row.modelData.name; forceActiveFocus(); selectAll() }
                            onEditingFinished: { if (!row.naming) return; row.naming = false; if (text.trim() !== "" && text !== row.modelData.name) Stabiliser.rename(row.modelData.id, text) }
                            Keys.onEscapePressed: row.naming = false
                        }
                        Text {
                            width: parent.width; wrapMode: Text.WordWrap; color: "#aeb3b9"; font.pixelSize: 10
                            text: row.modelData.smoothing.toFixed(2) + " s, " + row.modelData.zoom.toFixed(2) + "x, bounce " + Math.round(row.modelData.bounce * 100) + " %\n"
                                  + root.clock(row.modelData.from) + " \u2013 " + root.clock(row.modelData.to) + ",  " + (row.modelData.full !== "" ? row.modelData.fullSize.join(" x ") : row.modelData.small !== "" ? row.modelData.smallSize.join(" x ") + " (to try)" : "no video")
                        }
                        Flow {
                            visible: row.shown || root.asking === row.modelData.id
                            width: parent.width
                            spacing: 4
                            Small {
                                objectName: "stabFull_" + row.modelData.number
                                visible: row.modelData.full === ""
                                enabled: !Stabiliser.busy
                                text: row.modelData.width >= 3840 ? "Make in 4K" : "Make in Full Size"
                                onClicked: { root.asking = ""; root.versionNote = Stabiliser.makeFull(row.modelData.id) }
                                ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "The same movement in full size: it is not calculated again"
                            }
                            Small { objectName: "stabToBin_" + row.modelData.number; text: root.inBin(row.modelData) ? "In the Bin" : "To the Bin"; enabled: !root.inBin(row.modelData); onClicked: root.toBin(row.modelData)
                                    ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Puts the video of this version into the Project Bin" }
                            Small { objectName: "stabDelete_" + row.modelData.number; text: root.asking === row.modelData.id ? "Really delete?" : "Delete"; onClicked: root.remove(row.modelData)
                                    ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Deletes this version with its video files. The recording stays as it is" }
                        }
                    }
                }
                Text {
                    visible: list.count === 0 && !Stabiliser.busy
                    width: parent.width
                    wrapMode: Text.WordWrap
                    text: "Every try is listed here with its values. It is a small video first; when one is good, it is made in full size. Click one to see it in the monitor."
                    color: "#8a8f96"; font.pixelSize: 11
                }
            }
        }

        Flickable {
            id: flick
            objectName: "stabScroll"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: col.width
            contentHeight: col.implicitHeight + (sideways.visible ? 12 : 0)
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { id: bar }
            ScrollBar.horizontal: ScrollBar { id: sideways; objectName: "stabSideways"; visible: root.shortest > flick.width - 12 }
            ColumnLayout {
                id: col
                width: Math.max(root.shortest, flick.width - 12)
                spacing: 6
                Text {
                    objectName: "stabNote"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: text !== ""
                    text: root.note
                    color: "#e8b04a"; font.pixelSize: 11
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 4
                    Choice {
                        objectName: "stabRange"
                        width: 190
                        names: ["Whole clip"].concat(root.kept.map(function(p) { return p.name + "  " + root.clock(p.off) + " \u2013 " + root.clock(p.off + p.len) }))
                        currentIndex: Math.max(0, root.ranges.indexOf(root.range))
                        onActivated: function(i) {
                            root.range = root.ranges[i]
                            currentIndex = Qt.binding(function() { return Math.max(0, root.ranges.indexOf(root.range)) })
                            if (root.part) root.seekRequested(root.part.off)
                        }
                        ToolTip.visible: hovered && !popup.visible; ToolTip.delay: 500; ToolTip.text: "What is stabilised: the whole clip or a part of it. For a new part set In and Out under the picture and press [+]"
                    }
                    Choice {
                        objectName: "stabMount"
                        width: 150
                        enabled: false
                        names: ["Mount: Automatic", "On a vehicle", "On the body", "In the hand"]
                        ToolTip.visible: hovered && !popup.visible; ToolTip.delay: 500; ToolTip.text: "How the camera was fastened: it decides what counts as shaking"
                    }
                    CameraChoice {
                        objectName: "stabCamera"
                        width: 190
                        camera: root.camera
                        pictureWidth: root.pictureWidth; pictureHeight: root.pictureHeight
                        model: root.cameraModel
                        byHand: root.pickedCamera !== ""
                        onPicked: function(id) { Backend.setSetting(root.cameraKey, id); root.cameraNotes++ }
                    }
                    Choice {
                        objectName: "stabShape"
                        visible: root.squarish
                        width: 150
                        names: ["Picture: 16:9", "Picture: as recorded"]
                        currentIndex: root.wide ? 0 : 1
                        onActivated: function(i) { root.wide = i === 0; Backend.setSetting("stabilise/wide", root.wide) }
                        ToolTip.visible: hovered && !popup.visible; ToolTip.delay: 500; ToolTip.text: "The shape of the new video"
                    }
                    Small {
                        objectName: "stabStart"; text: "Stabilise"; highlighted: true
                        enabled: !Stabiliser.busy && !!root.flowModel && root.depthId !== "" && root.pictureWidth > 0 && root.to > root.from
                        onClicked: root.make()
                        ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Makes a new version with these values, small at first.\nThe movement is calculated once for a part; after that only the drawing takes time"
                    }
                    Small { objectName: "stabModels"; text: "Models..."; onClicked: root.modelsRequested()
                            ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Settings > AI > Models: download, check and delete" }
                }
                Text {
                    objectName: "stabLength"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: Math.max(0, root.to - root.from).toFixed(1) + " s, " + Math.max(0, Math.round((root.to - root.from) / root.frame)) + " frames"
                    color: "#aeb3b9"; font.pixelSize: 11
                }
                // the recording; the bracket: the chosen part. Later also the places it is not sure about
                Rectangle {
                    id: strip
                    objectName: "stabStrip"
                    Layout.fillWidth: true
                    implicitHeight: 22
                    color: "#1a1c1f"; border.color: "#35383d"
                    function px(s) { return 1 + Math.max(0, Math.min(1, s / Math.max(0.001, root.seconds))) * (width - 2) }
                    Rectangle { visible: !!root.part; x: strip.px(root.from); width: Math.max(2, strip.px(root.to) - x); y: 1; height: parent.height - 2; color: "#40f0b030"; border.color: "#f0b030" }
                    Rectangle { x: strip.px(root.milliseconds / 1000); y: 1; width: 1; height: parent.height - 2; color: "#ff5a4a" }
                    MouseArea {
                        anchors.fill: parent
                        function go(x) { root.seekRequested(Math.max(0, Math.min(1, x / width)) * root.seconds) }
                        onPressed: function(e) { go(e.x) }
                        onPositionChanged: function(e) { if (pressed) go(e.x) }
                    }
                }
                Grid {
                    columns: 2
                    spacing: 6
                    Repeater { model: root.always; delegate: Value { required property var modelData; setting: modelData } }
                }
                Head { Layout.topMargin: 4; text: "Extras: only where the picture gives something to hold on to" }
                Grid {
                    columns: 2
                    spacing: 6
                    Repeater { model: root.extras; delegate: Value { required property var modelData; setting: modelData; extra: true } }
                }
                RowLayout {
                    Layout.topMargin: 4
                    spacing: 4
                    Head { text: "Parts of the picture"; Layout.rightMargin: 6 }
                    Text { text: "Show:"; color: "#aeb3b9"; font.pixelSize: 11 }
                    Repeater {
                        model: ["Parts", "Depth grid"]
                        Rectangle {
                            required property string modelData
                            required property int index
                            readonly property bool works: index === 0 || root.depthId !== ""
                            readonly property bool on: index === 0 ? root.colours : root.grid && works
                            objectName: "stabView_" + index
                            implicitWidth: colourText.implicitWidth + 14; implicitHeight: 20; radius: 3
                            color: on ? "#2f5d8c" : works && colourArea.containsMouse ? "#3a3e44" : "#26292c"; border.color: on ? "#4a9eff" : "#46494e"
                            Text { id: colourText; anchors.centerIn: parent; text: parent.modelData; color: parent.on ? "white" : parent.works ? "#b8bcc2" : "#5c6268"; font.pixelSize: 11 }
                            MouseArea { id: colourArea; anchors.fill: parent; hoverEnabled: true; onClicked: if (parent.index === 0) root.showColours(!parent.on); else if (parent.works) root.showGrid(!parent.on) }
                            ToolTip.visible: colourArea.containsMouse; ToolTip.delay: 500
                            ToolTip.text: index === 0 ? "Every part in its own colour. Can be on together with the grid" : works ? "A grid over the picture that shows how far the model thinks everything is.\nOnly on the parts that are switched on." : "Needs a distance model: Models..."
                        }
                    }
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 4
                    Repeater {
                        model: root.allKinds
                        delegate: Rectangle {
                            id: chip
                            required property var modelData
                            readonly property int part: modelData.part
                            readonly property bool on: (root.shownParts >> part & 1) === 1
                            readonly property bool picked: root.clickPart === part
                            objectName: "stabPart_" + part
                            visible: root.kinds.some(function(k) { return k.part === part })
                            width: partName.implicitWidth + 28 + 24; height: 22; radius: 3
                            color: on ? "#2f4a63" : partArea.containsMouse ? "#3a3e44" : "#2d3035"; border.color: on ? "#3daee9" : "#46494e"
                            Rectangle { x: 7; anchors.verticalCenter: parent.verticalCenter; width: 9; height: 9; radius: 5; color: chip.on ? chip.modelData.colour : "transparent"; border.color: chip.modelData.colour }
                            Text { id: partName; x: 21; anchors.verticalCenter: parent.verticalCenter; text: chip.modelData.name + root.share(chip.part); color: chip.on ? "#dfe2e5" : "#8a8f96"; font.pixelSize: 11 }
                            MouseArea { id: partArea; anchors { fill: parent; rightMargin: 24 } hoverEnabled: true; onClicked: root.showPart(chip.part, !chip.on) }
                            ToolTip.visible: partArea.containsMouse; ToolTip.delay: 500; ToolTip.text: on ? "Shown over the picture. Click: hide it" : "Hidden. Click: show it over the picture"
                            // behind it: a click on the picture makes the thing this
                            Rectangle {
                                objectName: "stabPick_" + chip.part
                                anchors { right: parent.right; rightMargin: 1; verticalCenter: parent.verticalCenter }
                                width: 22; height: 20; radius: 2
                                color: chip.picked ? chip.modelData.colour : pickArea.containsMouse ? "#4a5056" : "#26292c"
                                readonly property color ink: chip.picked ? "#15171a" : "#b8bcc2"
                                Rectangle { anchors.centerIn: parent; width: 11; height: 11; radius: 6; color: "transparent"; border.color: parent.ink }
                                Rectangle { anchors.centerIn: parent; width: 15; height: 1; color: parent.ink }
                                Rectangle { anchors.centerIn: parent; width: 1; height: 15; color: parent.ink }
                                MouseArea { id: pickArea; anchors.fill: parent; hoverEnabled: true; onClicked: { root.clickNote = ""; root.clickPart = chip.picked ? -1 : chip.part } }
                                Accessible.role: Accessible.RadioButton; Accessible.name: chip.modelData.name
                                ToolTip.visible: pickArea.containsMouse; ToolTip.delay: 500
                                ToolTip.text: chip.picked ? "On: a click on the picture makes the thing there \"" + chip.modelData.name + "\". Click: off" : "Where the colours are wrong: press this, then click the thing in the picture to make it \"" + chip.modelData.name + "\""
                            }
                        }
                    }
                    Choice {
                        objectName: "stabOtherPart"
                        visible: root.otherKinds.length > 0
                        width: 110
                        names: root.otherKinds.map(function(k) { return k.name })
                        currentIndex: -1
                        displayText: "Other..."
                        onActivated: function(i) { root.clickNote = ""; root.clickPart = root.otherKinds[i].part; currentIndex = -1 }
                        ToolTip.visible: hovered && !popup.visible; ToolTip.delay: 500; ToolTip.text: "Something that is in the picture but was not found: choose it, then click it in the picture"
                    }
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 4
                    Small { objectName: "stabTakeBack"; text: "Take Back"; enabled: root.corrections.length > 0; onClicked: root.takeBack()
                            ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: "Takes back the last click on this picture" }
                    Choice {
                        objectName: "stabPartsModel"
                        visible: root.partsModels.length > 1
                        width: 190
                        names: root.partsModels.map(function(m) { return "Parts: " + m.info.name })
                        at: root.partsModels.indexOf(root.partsModel)
                        onActivated: function(i) { root.wantedParts = root.partsModels[i].modelId; Backend.setSetting("stabilise/partsModel", root.wantedParts) }
                    }
                    Choice {
                        objectName: "stabFlowModel"
                        visible: root.flowModels.length > 1
                        width: 190
                        names: root.flowModels.map(function(m) { return "Motion: " + m.info.name })
                        at: root.flowModels.indexOf(root.flowModel)
                        onActivated: function(i) { root.wantedFlow = root.flowModels[i].modelId; Backend.setSetting("stabilise/flowModel", root.wantedFlow) }
                    }
                    Choice {
                        objectName: "stabDepthModel"
                        visible: root.depthModels.length > 1
                        width: 210
                        names: root.depthModels.map(function(m) { return "Distance: " + m.info.name })
                        at: root.depthModels.indexOf(root.depthModel)
                        onActivated: function(i) { root.wantedDepth = root.depthModels[i].modelId; Backend.setSetting("stabilise/depthModel", root.wantedDepth) }
                    }
                }
                Text {
                    objectName: "stabPartsNote"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: root.partsNote
                    color: root.partsId === "" || root.found.error || root.clickNote !== "" ? "#e8b04a" : "#8a8f96"; font.pixelSize: 11
                }
            }
        }
    }
}
