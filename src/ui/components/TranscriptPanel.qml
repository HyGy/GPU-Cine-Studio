import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import VideoEditor 1.0

// The Transcript tab under a Clip Monitor: what is said in the clip, line by
// line, with the silences between them. Click = go there, Shift+click or drag =
// several lines, double click = correct the text (in Logging).
Item {
    id: root
    property var store: null
    property var engine: null               // the monitor's player: position, playing
    property string file: ""                // "" = nothing that can have a text
    property string why: "Load a clip into the Clip Monitor."     // shown then
    property real seconds: 0                // the clip's length
    property real rangeStart: 0             // the part of the source that is shown
    property real rangeEnd: -1
    property bool placing: false            // Insert, Append
    property bool editable: true            // false: read, search and use it; made and corrected in Logging
    property bool canMark: false            // In / Out of a whole file
    property var heard: []                  // where the file is on the timeline (TimelinePanel.heardClips())
    property var placesOf: null             // function(heard, from, to) -> [{ trackId, start_s, clipId }]
    property int placesFrom: 1              // so many places of a line are worth a mark
    function places(line) { return placesOf && line >= 0 && text && text.lines[line] ? placesOf(heard, text.lines[line].s, text.lines[line].e) : [] }
    signal placeChosen(var place)
    property var tc: function(s) { return s.toFixed(2) }
    signal seekRequested(real seconds)
    signal marksRequested(real from, real to)
    signal inRequested(real seconds)
    signal outRequested(real seconds)
    signal modelsRequested()                // the model must be downloaded first
    signal placeRequested(real from, real to, bool atEnd)
    signal loggingRequested(real seconds)   // (editable: false) this file there, at this second

    readonly property real silence: 1       // seconds; a shorter one is not listed
    readonly property var text: (store ? store.revision : 0, store && file !== "" ? store.of(file) : null)
    readonly property bool working: !!store && store.running !== "" && store.running === file
    readonly property bool queued: (store ? store.revision : 0, !!store && store.waiting(file))
    readonly property bool canRepeat: (store ? store.revision : 0, !!store && file !== "" && !queued && !working && store.canRepeat(file))
    readonly property bool edited: (store ? store.revision : 0, !!store && file !== "" && store.editedCount(file) > 0)
    function again() {
        if (!store.repeat(file)) { modelsRequested(); return }
        first = last = -1
    }
    readonly property string undoLabel: (store ? store.revision : 0, store && file !== "" ? store.undoLabel(file) : "")
    readonly property string note: (store ? store.revision : 0, store && file !== "" ? store.note(file) : "")
    readonly property int current: now()
    property int first: -1                  // selected lines (indexes of text.lines)
    property int last: -1
    property int editing: -1
    property bool another: false            // choosing how to transcribe it once more
    readonly property bool choosing: !text || another
    // what Undo takes back here: a text is only changed where it can be edited
    readonly property bool canUndo: undoLabel !== "" && (editable || undoLabel.indexOf("Set ") === 0)
    function toLogging() { loggingRequested(part ? part.s : Math.max(rangeStart, engine ? engine.position / 1000 : 0)) }
    readonly property var versions: (store ? store.revision : 0, store && file !== "" ? store.versions(file) : [])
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
    onFileChanged: { another = false; first = last = editing = -1; query = ""; Qt.callLater(rebuild) }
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

    // (of the menu, only where the text can be changed)
    component Making: MenuItem { visible: root.editable; height: visible ? implicitHeight : 0 }

    component Choice: ComboBox {
        id: choice
        implicitHeight: 24; font.pixelSize: 11
        popup.height: Math.min(300, popup.contentItem.implicitHeight + 2)
        delegate: ItemDelegate {
            required property int index
            required property var modelData
            width: ListView.view ? ListView.view.width : 0; height: 22; font.pixelSize: 11
            text: choice.textRole ? modelData[choice.textRole] : modelData
            highlighted: choice.highlightedIndex === index
        }
    }

    // ---- no text yet, or one more ----
    ColumnLayout {
        visible: root.choosing
        anchors { left: parent.left; right: parent.right; top: parent.top; topMargin: 6 }
        spacing: 8
        Text {
            objectName: "transcriptHint"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: root.file === "" ? root.why : root.queued ? "Waiting for the clip that is being transcribed."
                : root.text ? "Transcribe once more: the texts that are there stay." : "This clip has no transcript yet."
            color: "#9aa0a6"; font.pixelSize: 11
        }
        Text {
            objectName: "transcriptNote"
            Layout.fillWidth: true
            visible: text !== ""
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: root.note !== "" && !root.text ? root.note : root.editable && root.file !== "" && root.store ? root.store.advice : ""
            color: "#f0c070"; font.pixelSize: 11
        }
        Small {
            objectName: "transcribeInLogging"
            visible: !root.editable && root.file !== ""
            Layout.alignment: Qt.AlignHCenter
            implicitHeight: 24
            text: root.queued ? "Show in Logging" : "Transcribe in Logging"
            tip: "Opens this clip in the Logging workspace, where transcripts are made and corrected"
            onClicked: root.toLogging()
        }
        RowLayout {
            visible: root.editable && root.file !== ""
            Layout.alignment: Qt.AlignHCenter
            Layout.maximumWidth: parent.width
            spacing: 6
            Choice {
                objectName: "transcriptLanguage"
                Layout.preferredWidth: 150; Layout.fillWidth: true; Layout.minimumWidth: 60
                model: root.store ? root.store.languages : []
                textRole: "name"
                currentIndex: root.store ? root.store.languages.findIndex(function(l) { return l.code === root.store.language }) : -1
                onActivated: function(i) { root.store.setLanguage(root.store.languages[i].code) }
            }
            Choice {
                objectName: "transcriptModel"
                Layout.preferredWidth: 160; Layout.fillWidth: true; Layout.minimumWidth: 60
                model: root.store ? root.store.models : []
                textRole: "name"
                currentIndex: root.store ? root.store.models.findIndex(function(m) { return m.id === root.store.model }) : -1
                onActivated: function(i) { root.store.setModel(root.store.models[i].id) }
            }
            Small {
                objectName: "transcribeButton"
                implicitHeight: 24
                text: !root.store || root.store.ready ? "Transcribe" : "Get the Model..."
                tip: !root.store || root.store.ready ? "" : "Settings > AI > Models: it is downloaded once"
                visible: !root.queued || root.another
                enabled: !!root.store && root.seconds > 0
                onClicked: {
                    if (!root.store.ask([root.file], root.another)) { root.modelsRequested(); return }
                    if (root.another) root.first = root.last = -1
                    root.another = false
                }
            }
        }
        RowLayout {
            visible: root.editable && root.file !== ""
            Layout.alignment: Qt.AlignHCenter
            spacing: 6
            Small {
                objectName: "transcriptLoadButton"
                text: "Load Subtitles..."
                tip: "A .srt or .vtt file, for example the captions made by YouTube"
                onClicked: loadDialog.open()
            }
            Small { objectName: "transcriptBack"; visible: root.another; text: "Back"; onClicked: root.another = false }
            Small { objectName: "transcriptLeaveQueue"; visible: root.queued && !root.another; text: "Cancel"; onClicked: root.store.leaveQueue(root.file) }
            Small {
                objectName: "transcriptUndoButton"
                visible: root.canUndo && !root.another
                text: "Undo " + root.undoLabel
                onClicked: root.store.undo(root.file)
            }
        }
    }

    // ---- the text ----
    ColumnLayout {
        visible: !root.choosing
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
            Choice {
                id: versionChoice
                objectName: "transcriptVersion"
                Layout.fillWidth: true; Layout.preferredWidth: 150; Layout.minimumWidth: 60
                implicitHeight: 22
                visible: root.editable
                enabled: !root.working
                model: root.versions
                textRole: "name"
                readonly property int used: root.versions.findIndex(function(v) { return v.on })
                onUsedChanged: currentIndex = used
                onModelChanged: currentIndex = used
                onActivated: function(i) {
                    root.first = root.last = -1
                    root.store.use(root.file, root.versions[i].v)
                    if (root.current >= 0) root.show(root.current)
                }
                ToolTip.visible: hovered && !popup.visible; ToolTip.delay: 500
                ToolTip.text: displayText + "\nThe text in use. Each model's text of this clip is kept, choose the best one."
            }
            Small {
                objectName: "transcriptAgain"; text: "\u27f3"
                visible: root.editable
                enabled: root.canRepeat
                tip: "Transcribe again with the same model and language. The new text takes this one's place"
                     + (root.edited ? "; as this one was corrected by hand, it stays beside it." : ".")
                onClicked: root.again()
            }
            Small {
                objectName: "transcriptAnother"; text: "+"
                visible: root.editable
                tip: "Transcribe with another model or language too; this text stays"
                onClicked: root.another = true
            }
            Small {
                objectName: "transcriptEditInLogging"; text: "Edit in Logging"
                visible: !root.editable
                tip: "Opens this clip at this line in the Logging workspace, where the text is corrected"
                onClicked: root.toLogging()
            }
            Small {
                objectName: "transcriptMenuButton"; text: "\u22ef"
                onClicked: menu.popup(this, 0, height)
                Menu {
                    id: menu
                    objectName: "transcriptMenu"
                    MenuItem { objectName: "transcriptUndo"; text: root.canUndo ? "Undo " + root.undoLabel : "Undo"; enabled: root.canUndo && !root.working
                               onTriggered: root.store.undo(root.file) }
                    MenuSeparator {}
                    Making { text: "Transcribe Again"; enabled: root.canRepeat; onTriggered: root.again() }
                    Making { text: "Transcribe with Another Model..."; onTriggered: root.another = true }
                    MenuSeparator { visible: root.editable; height: visible ? implicitHeight : 0 }
                    Making { text: "Load Subtitles..."; enabled: !root.working; onTriggered: loadDialog.open() }
                    MenuItem { text: "Save as .srt..."; onTriggered: root.saveAs() }
                    MenuSeparator { visible: root.editable; height: visible ? implicitHeight : 0 }
                    Making { text: "Delete Transcript"; enabled: !root.working; onTriggered: root.store.editedCount(root.file) > 0 ? del.open() : del.accepted() }
                }
            }
        }
        RowLayout {
            visible: root.placing || root.canMark
            Layout.fillWidth: true
            spacing: 4
            Small {
                objectName: "transcriptIn"; visible: root.canMark; text: "Set In"; enabled: root.part !== null
                tip: "In at the start of the first selected line; Out stays"
                onClicked: root.inRequested(root.part.s)
            }
            Small {
                objectName: "transcriptOut"; visible: root.canMark; text: "Set Out"; enabled: root.part !== null
                tip: "Out at the end of the last selected line; In stays"
                onClicked: root.outRequested(root.part.e)
            }
            Small {
                objectName: "transcriptMarks"; visible: root.canMark; text: "Set In/Out"; enabled: root.part !== null
                tip: "In and Out at the selected lines"
                onClicked: root.marksRequested(root.part.s, root.part.e)
            }
            Text {
                objectName: "transcriptPart"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                text: root.part ? (root.part.e - root.part.s).toFixed(1) + " s" : ""
                color: "#9aa0a6"; font.pixelSize: 11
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
        }
        RowLayout {
            visible: root.working
            Layout.fillWidth: true
            spacing: 6
            Text { objectName: "transcriptStage"; text: (root.store ? root.store.stage : "") + (Speech.device !== "" ? " on " + Speech.device : "") + (root.queued ? " (one more waits)" : ""); color: "#9aa0a6"; font.pixelSize: 11 }
            ProgressBar { Layout.fillWidth: true; implicitHeight: 6; value: root.store ? root.store.progress : 0; indeterminate: value === 0 }
            Small { objectName: "transcriptCancel"; implicitHeight: 18; text: "Cancel"; onClicked: root.store.cancel() }
        }
        Text {
            objectName: "transcriptNoteBelow"
            visible: root.note !== "" && !root.working
            Layout.fillWidth: true
            elide: Text.ElideMiddle
            text: root.note
            color: "#f0c070"; font.pixelSize: 11
            ToolTip.visible: noteHover.hovered; ToolTip.text: root.note
            HoverHandler { id: noteHover }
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
            ScrollWheel { onWheel: function(e) { list.contentY = Math.max(0, Math.min(list.contentHeight - list.height, list.contentY - e.angleDelta.y * 0.5)) } }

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
                readonly property var places: (root.heard, line >= 0 ? root.places(line) : [])
                readonly property bool marked: places.length >= root.placesFrom
                readonly property real side: (marked ? 34 : 0) + (edited ? 20 : 6)      // kept free at the right
                objectName: line >= 0 ? "transcriptLine_" + line : "transcriptSilence_" + index
                width: list.width - 12           // (the scroll bar's place, also without one: the rows' height depends on it)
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
                    width: row.width - x - row.side
                    visible: root.editing !== row.line || row.line < 0
                    textFormat: Text.StyledText
                    text: row.line < 0 ? (row.e - row.s).toFixed(1) + " s" : root.marked(row.body, root.query)
                    color: row.line < 0 ? "#6b7178" : "#dfe2e5"
                    font.pixelSize: row.line < 0 ? 10 : 12
                    wrapMode: Text.WordWrap
                }
                Text {
                    objectName: "transcriptEdited_" + row.line
                    visible: row.edited; anchors.right: parent.right; anchors.rightMargin: row.marked ? 38 : 6; y: 3; text: "\u270e"; color: "#9aa0a6"; font.pixelSize: 11
                    ToolTip.visible: editedHover.hovered; ToolTip.text: "Corrected by hand"
                    HoverHandler { id: editedHover }
                }
                Rectangle {
                    objectName: "transcriptPlaces_" + row.line
                    visible: row.marked
                    anchors { right: parent.right; rightMargin: 4 }
                    y: 2; width: 28; height: 16; radius: 3
                    color: placesHover.hovered ? "#4a5a6c" : "#3a444f"
                    Text { anchors.centerIn: parent; text: row.places.length + "\u00d7"; color: "#a9c8ee"; font.pixelSize: 10 }
                    HoverHandler { id: placesHover; cursorShape: Qt.PointingHandCursor }
                    ToolTip.visible: placesHover.hovered; ToolTip.delay: 500
                    ToolTip.text: "Heard " + (row.places.length === 1 ? "once" : row.places.length + " times") + " on the timeline: click for the places"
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
                    var l = lineAt(m.y), r = list.itemAt(4, m.y + list.contentY)
                    if (r && r.marked && m.x >= r.width - 34) { placesMenu.openAt(r.places, this, m.x, m.y); m.accepted = false; return }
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
                    if (l < 0 || root.working || !root.editable) return
                    if (root.engine.playing) root.engine.pause()
                    root.editing = l
                }
            }
            Menu {
                id: placesMenu
                objectName: "transcriptPlacesMenu"
                property var places: []
                function openAt(all, item, x, y) { places = all; popup(item, x, y) }
                Instantiator {
                    model: placesMenu.places
                    delegate: MenuItem {
                        required property var modelData
                        text: modelData.trackId + "   " + root.tc(modelData.start_s)
                        onTriggered: root.placeChosen(modelData)
                    }
                    onObjectAdded: function(i, o) { placesMenu.insertItem(i, o) }
                    onObjectRemoved: function(i, o) { placesMenu.removeItem(o) }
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
    function pathOf(url) { return decodeURIComponent(url.toString().replace("file://", "")) }
    function saveAs() {
        saveDialog.currentFolder = "file://" + file.slice(0, file.lastIndexOf("/")).split("/").map(encodeURIComponent).join("/")
        saveDialog.selectedFile = saveDialog.currentFolder + "/" + encodeURIComponent(file.slice(file.lastIndexOf("/") + 1).replace(/\.[^.]*$/, "") + ".srt")
        saveDialog.open()
    }
    FileDialog {
        id: loadDialog
        title: "Load subtitles"
        nameFilters: ["Subtitles (*.srt *.vtt)", "All files (*)"]
        onAccepted: { root.first = root.last = -1; root.another = false; root.store.loadSubtitles(root.file, root.pathOf(selectedFile)) }
    }
    FileDialog {
        id: saveDialog
        title: "Save as .srt"
        fileMode: FileDialog.SaveFile
        defaultSuffix: "srt"
        nameFilters: ["Subtitles (*.srt)"]
        onAccepted: root.store.saveSubtitles(root.file, root.pathOf(selectedFile))
    }
    Ask {
        id: del
        objectName: "transcriptDeleteDialog"
        title: "Delete transcript"
        body: root.store ? root.store.editedCount(root.file) + " line(s) of it were corrected by hand." : ""
        onAccepted: root.store.remove(root.file)
    }
}
