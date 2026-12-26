import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import "SubtitlePlanner.js" as Plan
import "../components"

// The subtitle tracks between the ruler and the picture tracks: a header
// (eye, lock, update, menu) and the lines as blocks, as long as they are shown.
// Click selects, drag moves, the edges trim, double click edits; double click
// on an empty place adds a line. A line never goes over its neighbours.
Column {
    id: root
    property var timeline: null
    property var store: null                // SubtitleStore
    property Flickable flickable: null      // the tracks' view: this one follows its contentX
    readonly property int rowHeight: 34
    readonly property real pps: timeline ? timeline.pixelsPerSecond : 50
    readonly property real contentX: flickable ? flickable.contentX : 0
    spacing: 1

    Repeater {
        model: root.store ? root.store.tracks.map(function(t) { return t.id }) : []
        delegate: Row {
            id: row
            required property string modelData
            readonly property var track: root.store.track(modelData) || ({ id: modelData, name: "", hidden: true, locked: false, lines: [] })
            objectName: "subtitleTrack_" + modelData
            width: root.width; height: root.rowHeight

            Rectangle {
                width: 150; height: parent.height
                color: palette.button
                border.color: palette.base
                TapHandler {
                    acceptedButtons: Qt.RightButton
                    onTapped: root.openMenu(row.modelData)
                }
                Rectangle { width: 4; height: parent.height; color: "#c9a24a" }
                Text {
                    anchors { left: parent.left; leftMargin: 10; right: buttons.left; rightMargin: 4; verticalCenter: parent.verticalCenter }
                    objectName: "subtitleTrackName"
                    text: row.track.name !== "" ? row.track.name : row.modelData
                    color: "#e8c878"; font.pixelSize: 12; font.bold: true
                    elide: Text.ElideRight
                    HoverHandler { id: nameHover }
                    ToolTip.visible: nameHover.hovered; ToolTip.delay: 500
                    ToolTip.text: root.store.title(row.track) + ", " + row.track.lines.length + (row.track.lines.length === 1 ? " line" : " lines")
                }
                Row {
                    id: buttons
                    anchors { right: parent.right; rightMargin: 3; verticalCenter: parent.verticalCenter }
                    component Small: Rectangle {
                        id: small
                        property string glyph: ""
                        property string tip: ""
                        property bool lit: true
                        signal clicked()
                        width: 21; height: 24; radius: 3
                        color: smallMouse.containsMouse ? "#4a4f55" : "transparent"
                        Text { anchors.centerIn: parent; text: small.glyph; color: "#eff0f1"; opacity: small.lit ? 1 : 0.35; font.pixelSize: 13 }
                        MouseArea { id: smallMouse; anchors.fill: parent; hoverEnabled: true; onClicked: small.clicked() }
                        ToolTip.visible: smallMouse.containsMouse; ToolTip.delay: 500; ToolTip.text: small.tip
                    }
                    Small {
                        objectName: "subtitleEye"
                        glyph: "\uD83D\uDC41"; lit: !row.track.hidden
                        tip: row.track.hidden ? "Show these subtitles on the Project Monitor" : "Hide these subtitles"
                        onClicked: root.store.setHidden(row.modelData, !row.track.hidden)
                    }
                    Small {
                        objectName: "subtitleLock"
                        glyph: row.track.locked ? "\uD83D\uDD12" : "\uD83D\uDD13"; lit: row.track.locked
                        tip: row.track.locked ? "Unlock the track" : "Lock the track"
                        onClicked: root.store.setLocked(row.modelData, !row.track.locked)
                    }
                    Small {
                        objectName: "subtitleUpdate"
                        glyph: "\u27F3"; lit: !row.track.locked
                        tip: "Update from the transcripts: after cutting or moving clips the lines follow them again. What you corrected stays."
                        onClicked: root.store.updateFromMenu(row.modelData)
                    }
                    Small {
                        objectName: "subtitleMenu"
                        glyph: "\u22EF"; tip: "More"
                        onClicked: root.openMenu(row.modelData)
                    }
                }
            }

            Rectangle {
                id: lane
                objectName: "subtitleLane"
                width: parent.width - 150; height: parent.height
                color: "#26282b"
                clip: true
                opacity: row.track.hidden ? 0.55 : 1

                TimelinePanArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton | Qt.MiddleButton
                    flickable: root.flickable
                    onPanStarted: root.timeline.holdPlayheadFollow()
                    onClicked: function(mouse) {
                        if (moved || (mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier))) return
                        root.timeline.selectOnly("")
                        root.timeline.clearTransitionSelection()
                        root.store.select("", [])
                    }
                    onDoubleClicked: function(mouse) {
                        if (row.track.locked) { root.timeline.lockedNotice(root.store.title(row.track)); return }
                        root.newLine(row.modelData, (mouse.x + root.contentX) / root.pps)
                    }
                }
                WheelHandler {
                    onWheel: function(event) {
                        var d = event.angleDelta.y || event.angleDelta.x, f = root.flickable
                        if (event.modifiers & Qt.ControlModifier) { if (d > 0) root.timeline.zoomIn(); else root.timeline.zoomOut() }
                        else f.contentX = Math.max(0, Math.min(f.contentX - d * 2, f.contentWidth - f.width))
                    }
                }

                Item {
                    x: -root.contentX
                    height: parent.height
                    Repeater {
                        // only what is near the view; in steps, so scrolling seldom makes new ones
                        readonly property real span: Math.max(1, lane.width / root.pps)
                        readonly property int block: Math.floor(root.contentX / root.pps / span)
                        model: {
                            var from = (block - 1) * span, to = (block + 3) * span
                            return row.track.lines.filter(function(l) { return l.e > from && l.s < to })
                        }
                        delegate: Rectangle {
                            id: item
                            required property var modelData
                            objectName: "subtitle_" + row.modelData + "_" + modelData.id
                            readonly property bool chosen: root.store.selectedTrack === row.modelData && root.store.selected.indexOf(modelData.id) >= 0
                            property real from: modelData.s       // while it is dragged
                            property real to: modelData.e
                            x: from * root.pps
                            width: Math.max(2, (to - from) * root.pps)
                            y: 2; height: root.rowHeight - 4
                            radius: 3
                            color: chosen ? "#8a7034" : "#5c5030"
                            border.color: chosen ? "#ffd977" : "#8f7b45"
                            border.width: chosen ? 2 : 1
                            Text {
                                anchors { fill: parent; leftMargin: 5; rightMargin: 5 }
                                visible: item.width > 16
                                text: item.modelData.text.replace(/\n/g, " ")
                                color: "white"; font.pixelSize: 11
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                            }
                            MouseArea {
                                id: grab
                                anchors.fill: parent
                                acceptedButtons: Qt.LeftButton | Qt.RightButton
                                hoverEnabled: true
                                preventStealing: true
                                readonly property int edge: Math.min(6, item.width / 4)
                                property string what: ""        // "move" | "left" | "right"
                                property real pressAt: 0
                                property bool moved: false
                                property var room: null
                                function part(x) { return x < edge ? "left" : x > width - edge ? "right" : "move" }
                                cursorShape: !row.track.locked && (pressed ? what !== "move" : part(mouseX) !== "move") ? Qt.SizeHorCursor : Qt.ArrowCursor
                                onPressed: function(mouse) {
                                    moved = false
                                    what = part(mouse.x)
                                    pressAt = mapToItem(lane, mouse.x, 0).x + root.contentX
                                    room = root.store.room(row.modelData, item.modelData.id)
                                    var ids = root.store.selectedTrack === row.modelData ? root.store.selected : [], id = item.modelData.id
                                    if (mouse.modifiers & Qt.ControlModifier) ids = ids.indexOf(id) >= 0 ? ids.filter(function(x) { return x !== id }) : ids.concat([id])
                                    else if (mouse.button === Qt.LeftButton || ids.indexOf(id) < 0) ids = [id]
                                    root.store.select(row.modelData, ids)
                                    if (mouse.button === Qt.RightButton) { root.openLineMenu(row.modelData, id); mouse.accepted = true }
                                }
                                onPositionChanged: function(mouse) {
                                    if (!(mouse.buttons & Qt.LeftButton) || row.track.locked) return
                                    var d = mapToItem(lane, mouse.x, 0).x + root.contentX - pressAt
                                    if (!moved && Math.abs(d) < 3) return
                                    moved = true
                                    var fps = root.timeline.projectFps(), l = item.modelData, t = d / root.pps, one = 1 / fps
                                    if (what === "move") {
                                        t = Math.max(room.from - l.s, Math.min(room.to - l.e, t))
                                        item.from = Plan.frame(l.s + t, fps); item.to = item.from + l.e - l.s
                                    } else if (what === "left") item.from = Plan.frame(Math.max(room.from, Math.min(l.e - one, l.s + t)), fps)
                                    else item.to = Plan.frame(Math.min(room.to, Math.max(l.s + one, l.e + t)), fps)
                                }
                                onReleased: {
                                    if (!moved) return
                                    if (!root.store.place(row.modelData, item.modelData.id, item.from, item.to)) { item.from = item.modelData.s; item.to = item.modelData.e }
                                }
                                onCanceled: { item.from = item.modelData.s; item.to = item.modelData.e }
                                onDoubleClicked: root.edit(row.modelData, item.modelData.id)
                                ToolTip.visible: containsMouse && !pressed && !editor.visible; ToolTip.delay: 700
                                ToolTip.text: item.modelData.text
                            }
                        }
                    }
                }
                Rectangle {     // the playhead
                    x: (root.timeline && root.timeline.timelineEngine ? root.timeline.timelineEngine.position / 1000 * root.pps : 0) - root.contentX
                    width: 2; height: parent.height
                    color: "red"
                }
            }
        }
    }

    // ---- editing a line ------------------------------------------------
    function rowOf(trackId) { return root.store.tracks.map(function(t) { return t.id }).indexOf(trackId) }
    // id "" = a new line at t: it is only made when something was written
    function edit(trackId, id) {
        var t = root.store.track(trackId), l = root.store.line(trackId, id)
        if (t.locked) { root.timeline.lockedNotice(root.store.title(t)); return }
        editor.open_(trackId, id, l.s, l.text)
    }
    function newLine(trackId, t) {
        if (Plan.at(root.store.track(trackId).lines, t)) return
        editor.open_(trackId, "", t, "")
    }
    Popup {
        id: editor
        objectName: "subtitleEditor"
        property string trackId: ""
        property string lineId: ""
        property real at: 0
        parent: root
        width: 340
        padding: 6
        modal: false
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        property bool dropped: false
        function open_(track, line, t, text) {
            trackId = track; lineId = line; at = t; dropped = false
            field.text = text
            x = Math.max(150, Math.min(root.width - width, 150 + t * root.pps - root.contentX))
            y = (root.rowOf(track) + 1) * (root.rowHeight + 1)
            open()
            field.forceActiveFocus(); field.selectAll()
        }
        function keep() {
            if (lineId !== "") root.store.setText(trackId, lineId, field.text)
            else if (field.text.trim() !== "" && root.store.addLine(trackId, at, field.text.trim()) === "")
                root.timeline.showTimelineNotice("There is no room for a subtitle here.")
            dropped = true
            close()
        }
        // a click elsewhere keeps the text, Esc does not
        onAboutToHide: if (!dropped && !field.escaped) keep()
        background: Rectangle { color: "#2b2e33"; border.color: "#ffd977"; radius: 4 }
        contentItem: Column {
            spacing: 4
            TextArea {
                id: field
                objectName: "subtitleEditorField"
                property bool escaped: false
                width: editor.width - 12
                wrapMode: TextEdit.Wrap
                color: "white"
                selectByMouse: true
                background: Rectangle { color: "#1d1f22" }
                onActiveFocusChanged: if (activeFocus) escaped = false
                Keys.onPressed: function(event) {
                    if (event.key === Qt.Key_Escape) { escaped = true; editor.close(); event.accepted = true }
                    else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && !(event.modifiers & Qt.ShiftModifier)) { editor.keep(); event.accepted = true }
                }
            }
            Label { text: "Enter: done    Shift+Enter: new line    Esc: leave it"; color: "#aaaaaa"; font.pixelSize: 10 }
        }
    }

    // ---- menus ---------------------------------------------------------
    property string menuTrack: ""
    property string menuLine: ""
    function openMenu(trackId) { menuTrack = trackId; trackMenu.popup() }
    function openLineMenu(trackId, id) { menuTrack = trackId; menuLine = id; lineMenu.popup() }
    readonly property var menuInfo: (store ? store.tracks : 0, store ? store.track(menuTrack) : null)
    readonly property bool menuFree: !!menuInfo && !menuInfo.locked
    readonly property real playhead: timeline && timeline.timelineEngine ? timeline.timelineEngine.position / 1000 : 0

    Menu {
        id: trackMenu
        objectName: "subtitleTrackMenu"
        width: 270
        MenuItem { text: "Update from Transcripts"; enabled: root.menuFree; onTriggered: root.store.updateFromMenu(root.menuTrack) }
        MenuItem { text: "Look..."; objectName: "subtitleLookItem"; onTriggered: lookWindow.open_(root.menuTrack) }
        MenuItem { text: "Rename..."; onTriggered: { nameField.text = root.menuInfo.name; nameDialog.open(); nameField.forceActiveFocus(); nameField.selectAll() } }
        MenuSeparator {}
        MenuItem { text: "Add a Subtitle at the Playhead"; enabled: root.menuFree; onTriggered: root.newLine(root.menuTrack, root.playhead) }
        MenuItem { text: "Save as .srt..."; onTriggered: { saver.trackId = root.menuTrack; saver.open() } }
        MenuSeparator {}
        MenuItem { text: "Delete Subtitle Track"; onTriggered: root.store.removeTrack(root.menuTrack) }
    }
    Menu {
        id: lineMenu
        objectName: "subtitleLineMenu"
        width: 270
        MenuItem { text: "Edit..."; enabled: root.menuFree; onTriggered: root.edit(root.menuTrack, root.menuLine) }
        MenuItem { text: "Split at Playhead"; enabled: root.menuFree && root.store.canSplit(root.menuTrack, root.menuLine, root.playhead)
                   onTriggered: root.store.split(root.menuTrack, root.menuLine, root.playhead) }
        MenuItem { text: "Merge with the Next One"; enabled: root.menuFree && !!root.store.after(root.menuTrack, root.menuLine)
                   onTriggered: root.store.merge(root.menuTrack, root.menuLine) }
        MenuItem { text: "Go to its Start"; onTriggered: root.timeline.timelineEngine.seek(Math.round(root.store.line(root.menuTrack, root.menuLine).s * 1000)) }
        MenuSeparator {}
        MenuItem { text: root.store && root.store.selected.length > 1 ? "Delete " + root.store.selected.length + " Subtitles" : "Delete"
                   enabled: root.menuFree; onTriggered: root.store.removeLines(root.menuTrack, root.store.selected) }
    }
    Dialog {
        id: nameDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        title: "Rename Subtitle Track"
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: root.store.rename(root.menuTrack, nameField.text.trim())
        TextField { id: nameField; objectName: "subtitleNameField"; width: 260; onAccepted: nameDialog.accept() }
    }
    FileDialog {
        id: saver
        property string trackId: ""
        title: "Save Subtitles"
        fileMode: FileDialog.SaveFile
        nameFilters: ["Subtitles (*.srt)"]
        defaultSuffix: "srt"
        onAccepted: root.store.save(trackId, decodeURIComponent(selectedFile.toString().replace(/^file:\/\//, "")))
    }

    Window {
        id: lookWindow
        objectName: "subtitleLookWindow"
        property string trackId: ""
        readonly property var track: (root.store ? root.store.tracks : 0, root.store ? root.store.track(trackId) : null)
        function open_(id) { trackId = id; show(); raise(); requestActivate() }
        title: "Look of the Subtitles" + (track ? ": " + root.store.title(track) : "")
        width: 470; height: 500
        color: "#2b2e33"
        flags: Qt.Dialog
        onTrackChanged: if (visible && !track) close()
        Shortcut { sequence: "Escape"; onActivated: lookWindow.close() }
        SubtitleLookEditor {
            anchors { fill: parent; margins: 16 }
            prefix: "subtitleLook_"
            look: !lookWindow.track ? ({}) : root.store.trying && root.store.trying.id === lookWindow.trackId ? root.store.trying.look : lookWindow.track.look
            onChange: function(values, live) { if (live) root.store.tryLook(lookWindow.trackId, values); else root.store.setLook(lookWindow.trackId, values) }
        }
    }
}
