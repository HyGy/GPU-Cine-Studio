import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// The Transcript tab under a Clip Monitor: what is said in the clip, line by
// line, with the silences between them. Click = go there, Shift+click or drag =
// several lines, double click = correct the text.
Item {
    id: root
    property var store: null
    property var engine: null               // the monitor's player: position, playing
    property string file: ""                // "" = nothing that can have a text
    property string why: "Load a clip into the Clip Monitor."     // shown then
    property real seconds: 0                // the clip's length
    property real rangeStart: 0             // the part of the source that is shown
    property real rangeEnd: -1
    property bool placing: false            // In / Out and the timeline are there (Editing)
    property bool canMark: true
    property var tc: function(s) { return s.toFixed(2) }
    signal seekRequested(real seconds)
    signal marksRequested(real from, real to)
    signal placeRequested(real from, real to, bool atEnd)

    readonly property real silence: 1       // seconds; a shorter one is not listed
    readonly property var text: (store ? store.revision : 0, store && file !== "" ? store.of(file) : null)
    readonly property bool working: !!store && store.running !== "" && store.running === file
    readonly property string undoLabel: (store ? store.revision : 0, store && file !== "" ? store.undoLabel(file) : "")
    readonly property int current: now()
    property int first: -1                  // selected lines (indexes of text.lines)
    property int last: -1
    property int editing: -1
    readonly property int from: Math.min(first, last)
    readonly property int to: Math.max(first, last)
    readonly property var part: (rows.count, text && from >= 0 && text.lines[to] ? { s: text.lines[from].s, e: text.lines[to].e } : null)
    property string query: ""
    readonly property var found: {
        var out = [], q = query.trim().toLowerCase()
        rows.count
        if (q !== "" && text) text.lines.forEach(function(l, i) { if (inRange(l) && l.text.toLowerCase().indexOf(q) >= 0) out.push(i) })
        return out
    }

    function inRange(l) { return l.e > rangeStart && (rangeEnd < 0 || l.s < rangeEnd) }
    function now() {
        if (!text || !engine || rows.count === 0) return -1
        var t = engine.position / 1000 + 0.02
        for (var i = 0; i < text.lines.length; i++) if (t >= text.lines[i].s && t < text.lines[i].e) return i
        return -1
    }
    ListModel { id: rows }      // { line (-1 = a silence), s, e, body, edited }
    function add(i) {
        var l = text.lines[i], before = i > 0 ? text.lines[i - 1].e : 0
        if (!inRange(l)) return
        if (l.s - before >= silence) rows.append({ line: -1, s: before, e: l.s, body: "", edited: false })
        rows.append({ line: i, s: l.s, e: l.e, body: l.text, edited: l.edited })
    }
    function rebuild() {
        var y = list.contentY
        editing = -1
        rows.clear()
        if (text) for (var i = 0; i < text.lines.length; i++) add(i)
        list.contentY = Math.max(0, Math.min(y, list.contentHeight - list.height))
    }
    function rowOf(line) { for (var r = 0; r < rows.count; r++) if (rows.get(r).line === line) return r; return -1 }
    function show(line) { var r = rowOf(line); if (r >= 0) list.positionViewAtIndex(r, ListView.Contain) }
    function pick(line, extend) {
        if (extend && first >= 0) last = line
        else { first = last = line; seekRequested(text.lines[line].s) }
    }
    function next(step) {
        if (found.length === 0) return
        var i = found.indexOf(first), n = found.length
        if (i < 0) { i = 0; while (i < n && found[i] < first) i++; if (step > 0) i-- }
        pick(found[(i + step + n) % n], false)
        show(first)
    }
    function commit(line, body) {
        if (editing !== line) return
        editing = -1
        body = body.trim()
        if (body === "" || body === text.lines[line].text) return
        store.setLine(file, line, body)
    }
    onFileChanged: { first = last = editing = -1; query = ""; Qt.callLater(rebuild) }
    onRangeStartChanged: rebuild()
    onRangeEndChanged: rebuild()
    Component.onCompleted: rebuild()
    onCurrentChanged: if (current >= 0 && engine.playing && editing < 0) show(current)
    Connections {
        target: root.store
        function onRevisionChanged() {
            if (!root.text) root.first = root.last = -1
            root.rebuild()
        }
        function onLineAdded(file) { if (file === root.file) root.add(root.text.lines.length - 1) }
    }

    component Small: Button {
        implicitHeight: 22
        implicitWidth: implicitContentWidth + 16
        leftPadding: 8; rightPadding: 8
        font.pixelSize: 11
        focusPolicy: Qt.NoFocus
        property string tip: ""
        ToolTip.visible: hovered && tip !== ""; ToolTip.delay: 500; ToolTip.text: tip
    }

    // ---- no text yet ----
    ColumnLayout {
        visible: !root.text
        anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter }
        spacing: 8
        Text {
            objectName: "transcriptHint"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: root.file === "" ? root.why : root.store && root.store.running !== "" ? "Another clip is being transcribed." : "This clip has no transcript yet."
            color: "#9aa0a6"; font.pixelSize: 11
        }
        RowLayout {
            visible: root.file !== ""
            Layout.alignment: Qt.AlignHCenter
            Layout.maximumWidth: parent.width
            spacing: 6
            ComboBox {
                objectName: "transcriptLanguage"
                Layout.preferredWidth: 150; Layout.fillWidth: true; Layout.minimumWidth: 60; implicitHeight: 24; font.pixelSize: 11
                model: root.store ? root.store.languages : []
                currentIndex: root.store ? root.store.languages.indexOf(root.store.language) : -1
                onActivated: root.store.language = currentText
            }
            ComboBox {
                objectName: "transcriptModel"
                Layout.preferredWidth: 160; Layout.fillWidth: true; Layout.minimumWidth: 60; implicitHeight: 24; font.pixelSize: 11
                model: root.store ? root.store.models : []
                currentIndex: root.store ? root.store.models.indexOf(root.store.model) : -1
                onActivated: root.store.model = currentText
            }
            Small {
                objectName: "transcribeButton"
                implicitHeight: 24
                text: "Transcribe"
                enabled: !!root.store && root.store.running === "" && root.seconds > 0
                onClicked: root.store.transcribe(root.file, root.seconds)
            }
            Small {
                objectName: "transcriptUndoButton"
                implicitHeight: 24
                visible: root.undoLabel !== ""
                text: "Undo " + root.undoLabel
                onClicked: root.store.undo(root.file)
            }
        }
    }

    // ---- the text ----
    ColumnLayout {
        visible: !!root.text
        anchors.fill: parent
        spacing: 4
        RowLayout {
            Layout.fillWidth: true
            spacing: 4
            TextField {
                objectName: "transcriptSearch"
                Layout.fillWidth: true
                Layout.minimumWidth: 70
                implicitHeight: 22
                topPadding: 0; bottomPadding: 0; leftPadding: 6
                verticalAlignment: TextInput.AlignVCenter
                font.pixelSize: 11
                placeholderText: "Search in the text"
                text: root.query
                onTextEdited: root.query = text
                onAccepted: root.next(1)
                Keys.onUpPressed: root.next(-1)
                Keys.onDownPressed: root.next(1)
                Keys.onShortcutOverride: function(e) { e.accepted = e.key === Qt.Key_Escape }
                Keys.onEscapePressed: { root.query = ""; focus = false }
            }
            Text {
                objectName: "transcriptFound"
                visible: root.query.trim() !== ""
                text: root.found.length === 0 ? "none" : (root.found.indexOf(root.first) + 1 || "-") + " / " + root.found.length
                color: root.found.length === 0 ? "#f0c070" : "#9aa0a6"; font.pixelSize: 11
            }
            Text {
                objectName: "transcriptPart"
                visible: root.placing && root.part !== null && root.width > 440
                text: root.part ? (root.part.e - root.part.s).toFixed(1) + " s" : ""
                color: "#9aa0a6"; font.pixelSize: 11
            }
            Small {
                objectName: "transcriptMarks"; visible: root.placing; text: "Set In/Out"; enabled: root.part !== null && root.canMark
                tip: "In and Out at the selected lines"
                onClicked: root.marksRequested(root.part.s, root.part.e)
            }
            Small {
                objectName: "transcriptInsert"; visible: root.placing; text: "Insert"; enabled: root.part !== null
                tip: "The selected lines' part of the clip onto the active track at the playhead"
                onClicked: root.placeRequested(root.part.s, root.part.e, false)
            }
            Small {
                objectName: "transcriptAppend"; visible: root.placing; text: "Append"; enabled: root.part !== null
                tip: "The selected lines' part of the clip onto the active track at the end of the timeline"
                onClicked: root.placeRequested(root.part.s, root.part.e, true)
            }
            Small {
                objectName: "transcriptMenuButton"; text: "\u22ef"
                onClicked: menu.popup(this, 0, height)
                Menu {
                    id: menu
                    objectName: "transcriptMenu"
                    MenuItem { objectName: "transcriptUndo"; text: root.undoLabel === "" ? "Undo" : "Undo " + root.undoLabel; enabled: root.undoLabel !== "" && !root.working
                               onTriggered: root.store.undo(root.file) }
                    MenuSeparator {}
                    MenuItem { text: "Transcribe Again..."; enabled: !!root.store && root.store.running === ""
                               onTriggered: root.store.editedCount(root.file) > 0 ? again.open() : again.accepted() }
                    MenuSeparator {}
                    MenuItem { text: "Load .srt... (coming)"; enabled: false }
                    MenuItem { text: "Save as .srt... (coming)"; enabled: false }
                    MenuSeparator {}
                    MenuItem { text: "Delete Transcript"; enabled: !root.working; onTriggered: root.store.editedCount(root.file) > 0 ? del.open() : del.accepted() }
                }
            }
        }
        RowLayout {
            visible: root.working || (!!root.store && root.store.sample)
            Layout.fillWidth: true
            spacing: 6
            Text { visible: !!root.store && root.store.sample; text: "Sample text"; color: "#f0c070"; font.pixelSize: 11
                   ToolTip.visible: sampleHover.hovered; ToolTip.text: "Speech recognition is not connected yet: these are made-up lines to try the panel with."
                   HoverHandler { id: sampleHover } }
            ProgressBar { visible: root.working; Layout.fillWidth: true; value: root.store ? root.store.progress : 0 }
            Small { objectName: "transcriptCancel"; visible: root.working; implicitHeight: 18; text: "Cancel"; onClicked: root.store.cancel() }
            Item { visible: !root.working; Layout.fillWidth: true }
        }
        ListView {
            id: list
            objectName: "transcriptList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            interactive: false              // a drag selects lines; the wheel scrolls
            model: rows
            ScrollBar.vertical: ScrollBar { id: bar; policy: list.contentHeight > list.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
            WheelHandler { onWheel: function(e) { list.contentY = Math.max(0, Math.min(list.contentHeight - list.height, list.contentY - e.angleDelta.y * 0.5)) } }

            delegate: Rectangle {
                id: row
                required property int index
                required property int line
                required property real s
                required property real e
                required property string body
                required property bool edited
                readonly property bool on: line >= 0 && line >= root.from && line <= root.to && root.from >= 0
                readonly property bool playing: line >= 0 && line === root.current
                objectName: line >= 0 ? "transcriptLine_" + line : "transcriptSilence_" + index
                width: list.width - (bar.visible && list.contentHeight > list.height ? 12 : 0)
                height: line < 0 ? 16 : Math.max(20, body_.implicitHeight + 6)
                color: on ? "#2f4a68" : playing ? "#33373d" : "transparent"
                Rectangle { visible: row.playing; width: 3; height: parent.height; color: "#4a9eff" }
                Text {
                    x: 8; y: row.line < 0 ? 1 : 3
                    text: row.line < 0 ? "\u2026" : root.tc(row.s)
                    color: row.playing ? "#4a9eff" : "#80868d"; font.pixelSize: 11
                }
                Text {
                    id: body_
                    x: 92; y: row.line < 0 ? 1 : 3
                    width: row.width - x - (row.edited ? 20 : 6)
                    visible: root.editing !== row.line || row.line < 0
                    textFormat: Text.StyledText
                    text: row.line < 0 ? (row.e - row.s).toFixed(1) + " s" : root.marked(row.body, root.query)
                    color: row.line < 0 ? "#6b7178" : "#dfe2e5"
                    font.pixelSize: row.line < 0 ? 10 : 12
                    wrapMode: Text.WordWrap
                }
                Text {
                    objectName: "transcriptEdited_" + row.line
                    visible: row.edited; anchors.right: parent.right; anchors.rightMargin: 6; y: 3; text: "\u270e"; color: "#9aa0a6"; font.pixelSize: 11
                    ToolTip.visible: editedHover.hovered; ToolTip.text: "Corrected by hand"
                    HoverHandler { id: editedHover }
                }
                Loader {
                    x: 88; width: row.width - x - 4; height: 20
                    active: row.line >= 0 && root.editing === row.line
                    sourceComponent: TextField {
                        objectName: "transcriptEdit"
                        topPadding: 0; bottomPadding: 0; leftPadding: 4
                        verticalAlignment: TextInput.AlignVCenter
                        font.pixelSize: 12
                        selectByMouse: true
                        text: row.body
                        Component.onCompleted: forceActiveFocus()
                        onAccepted: root.commit(row.line, text)
                        onActiveFocusChanged: if (!activeFocus) root.commit(row.line, text)
                        Keys.onShortcutOverride: function(e) { e.accepted = e.key === Qt.Key_Escape }
                        Keys.onEscapePressed: root.editing = -1
                    }
                }
            }
            // over the rows: a drag goes on from one to the next
            MouseArea {
                anchors.fill: parent
                anchors.rightMargin: 12
                enabled: root.editing < 0
                function lineAt(y) {
                    var i = list.indexAt(4, y + list.contentY)
                    if (i < 0) return -1
                    return rows.get(i).line >= 0 ? rows.get(i).line : i + 1 < rows.count ? rows.get(i + 1).line : -1
                }
                onPressed: function(m) {
                    root.forceActiveFocus()
                    var l = lineAt(m.y)
                    if (l < 0) root.first = root.last = -1
                    else root.pick(l, (m.modifiers & Qt.ShiftModifier) !== 0)
                }
                onPositionChanged: function(m) {
                    var l = lineAt(Math.max(0, Math.min(height - 1, m.y)))
                    if (l < 0 || root.first < 0 || l === root.last) return
                    root.last = l
                    root.show(l)
                }
                onDoubleClicked: function(m) {
                    var l = lineAt(m.y)
                    if (l < 0 || root.working) return
                    if (root.engine.playing) root.engine.pause()
                    root.editing = l
                }
            }
            // a click elsewhere in the list ends the correction
            MouseArea { anchors.fill: parent; z: -1; enabled: root.editing >= 0; onPressed: root.forceActiveFocus() }
        }
    }
    function marked(s, q) {
        function esc(t) { return t.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;") }
        q = q.trim().toLowerCase()
        var out = "", at = 0, low = s.toLowerCase()
        if (q === "" || low.length !== s.length) return esc(s)
        for (var i; (i = low.indexOf(q, at)) >= 0; at = i + q.length)
            out += esc(s.slice(at, i)) + "<font color=\"#ffd24a\"><b>" + esc(s.slice(i, i + q.length)) + "</b></font>"
        return out + esc(s.slice(at))
    }

    component Ask: Dialog {
        id: ask
        property string body: ""
        modal: true
        anchors.centerIn: Overlay.overlay
        standardButtons: Dialog.Ok | Dialog.Cancel
        Text { text: ask.body; color: "#dfe2e5"; font.pixelSize: 12 }
    }
    Ask {
        id: again
        objectName: "transcriptAgainDialog"
        title: "Transcribe again"
        body: root.store ? root.store.editedCount(root.file) + " line(s) were corrected by hand. They will be lost." : ""
        onAccepted: { root.first = root.last = -1; root.store.transcribe(root.file, root.seconds) }
    }
    Ask {
        id: del
        objectName: "transcriptDeleteDialog"
        title: "Delete transcript"
        body: again.body
        onAccepted: root.store.remove(root.file)
    }
}
