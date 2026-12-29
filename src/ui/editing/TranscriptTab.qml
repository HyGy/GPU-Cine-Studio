import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
import "../components"

// The Transcript tab of Editing: what is said in the thing that was chosen last.
//   a clip of the timeline: its part of the text; a line = the playhead goes there
//   a file of the Project Bin: the whole text; a line = that place in the Transcript
//   Monitor, which is the Clip Monitor in the Project Monitor's place (`showsMonitor`)
Item {
    id: tab
    property var monitor: null              // SourceMonitor
    property var timeline: null             // TimelinePanel
    property var workspace: null            // EditingWorkspace
    property var timelineEngine: null
    property bool active: false             // it is in view

    property string mode: ""                // "clip", "file", "" = nothing (why)
    property string clipId: ""
    property string why: nothing
    readonly property string nothing: "Click a clip on the timeline, or a file in the Project Bin."
    property bool picture: false            // the file's picture is wanted
    readonly property bool showsMonitor: active && mode === "file" && picture && !monitor.isStill
    readonly property string name: mode === "file" ? monitor.transcriptFile.split("/").pop() : clip ? clip.path.split("/").pop() : ""
    onShowsMonitorChanged: if (showsMonitor && timelineEngine.playing) timelineEngine.pause()
    onActiveChanged: {
        if (!active) return
        if (monitor.infoMode === "timeline" && timeline.selectedClipId !== "") pickClip()
        else pickBin()
    }

    property int rev: 0
    readonly property var clip: {
        rev
        var r = clipId === "" ? -1 : timeline.findClipRowById(clipId)
        if (r < 0) return null
        var c = timeline.clipsModel.get(r), m = Backend.projectBinModel, item = timeline.sourceItemOf(clipId)
        var path = item === "" ? "" : m.data(m.indexFromItemId(item), ProjectBinModel.PathRole) || ""
        return { start: c.startTime, dur: c.durationSeconds, off: c.sourceOffset || 0, speed: c.speed || 1, track: c.trackId, itemId: item, path: Speech.plainPath(path) }
    }
    function nothingChosen(reason) { mode = ""; clipId = ""; why = reason }
    property bool placing: false            // (the clip that is put in gets selected: it was not chosen)
    function pickClip() {
        if (!active || placing) return
        var id = timeline.selectedClipId
        if (id === "") { if (mode === "clip") nothingChosen(nothing); return }
        if (timeline.isTitleClip(id)) nothingChosen("A title has no sound.")
        else if (timeline.nestedRefOf(id) !== "") nothingChosen("Timelines cannot be transcribed yet.")
        else if (timeline.sourceItemOf(id) === "") nothingChosen("The file of this clip is not in the Project Bin.")
        else {
            clipId = id
            mode = "clip"
            if (/\.(png|jpe?g|bmp|gif|tiff?|webp)$/i.test(clip.path)) nothingChosen("A picture has no sound.")
        }
    }
    function pickBin() {
        var b = Backend.selectedProjectBinItemId, m = Backend.projectBinModel
        if (!active || placing || b === "") return
        if (monitor.timelineOf(b) !== "") nothingChosen("Timelines cannot be transcribed yet.")
        else if (m.itemTitleParams(b) !== "") nothingChosen("A title has no sound.")
        else if (m.virtualClip(b).clipId) monitor.openClip(b)
        else monitor.showItem(b)
    }
    // something was opened in the monitor
    function opened() { mode = "file"; clipId = ""; picture = true }
    function goTo(seconds) {
        if (mode === "file") { picture = true; monitor.goTo(seconds); return }
        if (!clip) return
        var f = workspace.projectFrameMs(), at = clip.start + (Math.max(seconds, clip.off) - clip.off) / clip.speed
        timeline.showTime(Math.min(Math.ceil(at * 1000 / f - 0.001) * f, (clip.start + clip.dur) * 1000 - f / 2) / 1000)
    }

    Connections {
        target: tab.timeline
        function onSelectedClipIdChanged() { tab.pickClip() }
        function onClipSelectionTouched() { tab.pickClip() }
        function onPlayheadTaken() { tab.picture = false }
    }
    Connections {
        target: tab.timelineEngine
        function onPlayingChanged() { if (tab.timelineEngine.playing) tab.picture = false }
    }
    Connections {
        target: tab.active ? tab.timeline.clipsModel : null
        function onDataChanged() { tab.rev++ }
        function onRowsInserted() { tab.rev++ }
        function onRowsRemoved() { tab.rev++ }
        function onModelReset() { tab.rev++ }
    }
    Connections { target: Backend; function onSelectedProjectBinItemIdChanged() { Qt.callLater(tab.pickBin) } }

    // the timeline as the player of the clip's file
    QtObject {
        id: heard
        readonly property real position: {
            var c = tab.clip, t = tab.active && tab.timelineEngine ? tab.timelineEngine.position / 1000 : -1
            return c && t >= c.start - 0.0005 && t < c.start + c.dur ? ((t - c.start) * c.speed + c.off) * 1000 : -1
        }
        readonly property bool playing: !!tab.timelineEngine && tab.timelineEngine.playing
        function pause() { tab.timelineEngine.pause() }
    }

    Rectangle {
        anchors { fill: parent; margins: 5 }
        color: palette.base
        border.color: palette.button
        ColumnLayout {
            anchors { fill: parent; margins: 8 }
            spacing: 6
            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Text {
                    objectName: "transcriptOf"
                    Layout.fillWidth: true
                    elide: Text.ElideMiddle
                    textFormat: Text.PlainText
                    text: tab.mode === "clip" && tab.clip ? "Timeline, " + tab.clip.track + ": " + tab.name : tab.mode === "file" && tab.name !== "" ? "Project Bin: " + tab.name : "Transcript"
                    color: tab.mode === "file" ? "#f0b030" : "#4a9eff"; font.pixelSize: 11; font.bold: true
                }
                Button {        // which picture stands at the right: the file's or the timeline's
                    id: pictureButton
                    objectName: "transcriptMonitorButton"
                    visible: tab.mode === "file" && !tab.monitor.isStill
                    checkable: true
                    checked: tab.picture
                    onClicked: { tab.picture = checked; checked = Qt.binding(function() { return tab.picture }) }
                    implicitHeight: 20
                    leftPadding: 8; rightPadding: 8
                    focusPolicy: Qt.NoFocus
                    text: "\u25a3 Transcript Monitor"
                    contentItem: Text { text: pictureButton.text; color: pictureButton.checked ? "white" : "#aab0b7"; font.pixelSize: 11; verticalAlignment: Text.AlignVCenter }
                    background: Rectangle { radius: 3; color: pictureButton.checked ? "#6b4e12" : pictureButton.hovered ? "#3c4247" : "#2a2e32"; border.color: pictureButton.checked ? "#a87c22" : "#4a5056" }
                    ToolTip.visible: hovered; ToolTip.delay: 500
                    ToolTip.text: checked ? "Shows the timeline in the Project Monitor again" : "Shows this file in the Project Monitor's place"
                }
                TranscriptSwitch { store: root.transcripts }
            }
            TranscriptPanel {
                objectName: "transcriptPanel"
                Layout.fillWidth: true
                Layout.fillHeight: true
                readonly property var part_: tab.mode === "file" ? tab.monitor.range : null
                store: root.transcripts
                engine: tab.mode === "file" ? tab.monitor.player : heard
                file: tab.mode === "file" ? tab.monitor.transcriptFile : tab.mode === "clip" && tab.clip ? tab.clip.path : ""
                why: tab.mode === "file" && tab.monitor.isStill ? "A picture has no sound." : tab.why
                seconds: tab.mode === "file" ? tab.monitor.player.duration / 1000 : 0
                rangeStart: part_ ? part_.off : tab.mode === "clip" && tab.clip ? tab.clip.off : 0
                rangeEnd: part_ ? part_.off + part_.dur : tab.mode === "clip" && tab.clip ? tab.clip.off + tab.clip.dur * tab.clip.speed : -1
                heard: (tab.rev, root.transcripts.revision, file !== "" && tab.active ? tab.timeline.heardClips().filter(function(c) { return c.path === file }) : [])
                placesFrom: tab.mode === "clip" ? 2 : 1
                placesOf: tab.timeline ? tab.timeline.heardPlaces : null
                placing: tab.mode === "file"
                canMark: tab.mode === "file" && tab.monitor.canMark
                editable: false
                tc: tab.monitor.tc
                onSeekRequested: function(s) { tab.goTo(s) }
                onMarksRequested: function(a, b) { tab.monitor.markPart(a, b) }
                onInRequested: function(s) { tab.monitor.markOne(s, false) }
                onOutRequested: function(s) { tab.monitor.markOne(s, true) }
                onPlaceRequested: function(a, b, atEnd) {
                    tab.placing = true
                    tab.monitor.placePart(a, b, atEnd)
                    Qt.callLater(function() { tab.placing = false })
                }
                onPlaceChosen: function(p) { tab.timeline.selectOnly(p.clipId); tab.timeline.showTime(p.start_s) }
                onLoggingRequested: function(s) { root.openInLogging(tab.mode === "clip" ? tab.clip.itemId : tab.monitor.loadedItemId, 1, s) }
                onModelsRequested: root.showAiModels(root.transcripts.single && root.transcripts.modelItem ? root.transcripts.modelItem.modelId : "speech")
            }
        }
    }
}
