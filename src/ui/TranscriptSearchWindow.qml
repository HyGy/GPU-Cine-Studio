import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import VideoEditor 1.0

// Edit > Find in Transcripts...: what is said in all files of the Project Bin.
// A row = one line of a text: a click shows it in the Clip Monitor (paused, with
// its Transcript), its timecodes go to where it is heard on the timeline. The
// search is the one the AI uses (TranscriptCommands.search).
Window {
    id: win
    title: "Find in Transcripts"
    width: 760
    height: 480
    minimumWidth: 480
    minimumHeight: 260
    flags: Qt.Dialog
    color: "#31363b"

    property var panel: null               // TimelinePanel
    property var workspace: null           // EditingWorkspace
    property var store: null               // TranscriptStore
    property var result: ({ hits: [], total: 0, filesWithoutTranscript: 0 })
    property int current: -1
    readonly property int limit: 500
    readonly property bool asked: field.text.trim() !== ""

    function open() { show(); raise(); requestActivate(); field.forceActiveFocus(); field.selectAll(); find() }
    function find() {
        if (!visible || !panel) return
        var r = JSON.parse(panel.transcriptCommand(JSON.stringify({ "do": "search", query: field.text, allWords: allWords.checked, limit: limit })))
        result = r.hits ? r : { hits: [], total: 0, filesWithoutTranscript: 0 }
        current = -1
    }
    function pick(i) {
        if (i < 0 || i >= result.hits.length) return
        current = i
        list.positionViewAtIndex(i, ListView.Contain)
        workspace.showSaid(result.hits[i].itemId, result.hits[i].start_s)
    }
    // The line with the found words lit. Accents are taken off one letter at a
    // time, so the places in both are the same.
    function lit(text) {
        function plain(c) { var b = c.normalize("NFD").replace(/[\u0300-\u036f]/g, "").toLowerCase(); return b.length === 1 ? b : c }
        function esc(s) { return s.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;") }
        var low = Array.from(text, plain).join(""), all = Array.from(text), on = []
        var q = Array.from(field.text.trim().replace(/\s+/g, " "), plain).join("")
        if (q === "" || low.length !== all.length) return esc(text)
        ;(allWords.checked ? q.split(" ") : [q]).forEach(function(w) {
            for (var at = low.indexOf(w); at >= 0; at = low.indexOf(w, at + w.length)) for (var k = 0; k < w.length; k++) on[at + k] = true
        })
        var out = ""
        for (var i = 0; i < all.length; i++)
            out += (on[i] && !on[i - 1] ? "<b><font color=\"#ffd479\">" : "") + esc(all[i]) + (on[i] && !on[i + 1] ? "</font></b>" : "")
        return out
    }
    function tc(s) { return workspace ? workspace.formatTimecode(s * 1000) : s.toFixed(2) }

    Timer { id: later; interval: 200; onTriggered: win.find() }
    Connections {       // a text that got ready or was corrected, clips that moved
        target: win.visible ? win.store : null
        function onRevisionChanged() { later.restart() }
    }
    onActiveChanged: if (active && asked) later.restart()
    Shortcut { sequences: [StandardKey.Cancel]; enabled: win.visible; onActivated: win.close() }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 8
        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            TextField {
                id: field
                objectName: "transcriptSearchField"
                Layout.fillWidth: true
                placeholderText: "Words that are said"
                onTextChanged: later.restart()
                Keys.onDownPressed: win.pick(Math.min(win.result.hits.length - 1, win.current + 1))
                Keys.onUpPressed: win.pick(Math.max(0, win.current - 1))
                onAccepted: win.pick(Math.min(win.result.hits.length - 1, win.current + 1))
            }
            CheckBox {
                id: allWords
                objectName: "transcriptSearchAllWords"
                text: "All words, in any order"
                onToggled: win.find()
            }
        }
        Text {
            objectName: "transcriptSearchCount"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: "#9aa0a6"; font.pixelSize: 11
            text: {
                var n = win.result.total, parts = []
                if (win.asked) parts.push(n === 0 ? "Not found" : n + (n === 1 ? " line" : " lines")
                                          + (n > win.result.hits.length ? ", the first " + win.result.hits.length + " are shown" : ""))
                else parts.push("Capital letters and accents do not matter.")
                var none = win.result.filesWithoutTranscript
                if (win.asked && none > 0) parts.push(none + (none === 1 ? " file with sound has" : " files with sound have") + " no transcript yet")
                return parts.join("  \u00b7  ")
            }
        }
        ListView {
            id: list
            objectName: "transcriptSearchList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: win.result.hits
            ScrollBar.vertical: ScrollBar {}
            delegate: Rectangle {
                id: row
                required property var modelData
                required property int index
                objectName: "transcriptHit_" + index
                width: list.width
                height: cells.implicitHeight + 10
                color: win.current === index ? "#2f5d7c" : hit.containsMouse ? "#3a4046" : index % 2 ? "#2d3237" : "#31363b"
                MouseArea { id: hit; anchors.fill: parent; hoverEnabled: true; onClicked: { list.forceActiveFocus(); win.pick(row.index) } }
                RowLayout {
                    id: cells
                    anchors { left: parent.left; right: parent.right; leftMargin: 8; rightMargin: 14; verticalCenter: parent.verticalCenter }
                    spacing: 10
                    ColumnLayout {
                        Layout.preferredWidth: 170; Layout.maximumWidth: 170
                        spacing: 1
                        Text { Layout.fillWidth: true; text: row.modelData.name; textFormat: Text.PlainText; elide: Text.ElideMiddle; color: "#e8eaed"; font.pixelSize: 12 }
                        Text { text: win.tc(row.modelData.start_s); color: "#9aa0a6"; font.pixelSize: 11 }
                    }
                    Text {
                        objectName: "transcriptHitText"
                        Layout.fillWidth: true
                        textFormat: Text.StyledText
                        text: win.lit(row.modelData.text)
                        wrapMode: Text.WordWrap
                        color: "#d5d8dc"; font.pixelSize: 13
                    }
                    Column {
                        spacing: 2
                        Repeater {
                            model: row.modelData.onTimeline.slice(0, 3)
                            Button {
                                required property var modelData
                                required property int index
                                objectName: "transcriptHitPlace_" + row.index + "_" + index
                                focusPolicy: Qt.NoFocus
                                implicitHeight: 22
                                font.pixelSize: 11
                                text: modelData.trackId + "  " + win.tc(modelData.start_s)
                                ToolTip.visible: hovered; ToolTip.delay: 500
                                ToolTip.text: "Heard here on the active timeline: the playhead goes there"
                                onClicked: { win.current = row.index; win.workspace.showHeard(modelData.start_s) }
                            }
                        }
                        Text { visible: row.modelData.onTimeline.length > 3; text: "+" + (row.modelData.onTimeline.length - 3) + " more"; color: "#9aa0a6"; font.pixelSize: 10 }
                    }
                }
            }
            Keys.onDownPressed: win.pick(Math.min(win.result.hits.length - 1, win.current + 1))
            Keys.onUpPressed: win.pick(Math.max(0, win.current - 1))
        }
    }
}
