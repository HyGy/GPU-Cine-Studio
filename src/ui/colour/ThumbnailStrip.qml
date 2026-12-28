import QtQuick
import QtQuick.Controls
import VideoEditor 1.0
import "../components"

// Strip of every video clip in time order (equal start: tracks top to
// bottom), one thumbnail from the middle of the clip's used range. Click:
// playhead to the clip start + select it. The selected clip is highlighted
// and kept in view. Thumbnails come from ClipThumbs (image://clipthumb).
Rectangle {
    id: root

    property var clipList: null
    property var timelinePanel: null
    property var timelineEngine: null
    property var formatTimecode: null
    property var gradeOps: null              // GradeOps: grade clipboard + paste/remove
    property alias list: strip
    property alias contextMenu: ctxMenu
    // Clips the menu acts on (the multi-selection incl. the right-clicked clip).
    property var menuTargets: []
    property string menuClipId: ""
    // Shift+click range anchor (index in the strip)
    property int anchorIndex: -1

    readonly property int thumbW: 160
    readonly property real aspect: (timelineEngine && timelineEngine.canvasWidth > 0 && timelineEngine.canvasHeight > 0)
                                   ? timelineEngine.canvasHeight / timelineEngine.canvasWidth : 9 / 16
    readonly property int thumbH: Math.round(thumbW * aspect)
    readonly property int cellH: thumbH + 34
    readonly property string selectedId: timelinePanel ? timelinePanel.selectedClipId : ""
    readonly property var selectedIds: timelinePanel ? timelinePanel.selectedClipIds : []

    // Click selection: plain = this clip alone + playhead to its start;
    // Ctrl = toggle it in the selection; Shift = range from the last
    // clicked clip (strip order). Ctrl/Shift do not move the playhead.
    function clickClip(clipId, index, mods) {
        if (!clipList || !timelinePanel) return
        if (mods & Qt.ControlModifier) {
            timelinePanel.toggleSelection(clipId)
            anchorIndex = index
        } else if ((mods & Qt.ShiftModifier) && anchorIndex >= 0) {
            var lo = Math.min(anchorIndex, index), hi = Math.max(anchorIndex, index), ids = []
            for (var i = lo; i <= hi; i++) ids.push(clipList.model.get(i).clipId)
            timelinePanel.selectedClipIds = ids
            timelinePanel.selectedClipId = clipId
        } else {
            clipList.pick(clipId)
            anchorIndex = index
        }
    }

    function editable(id) { return !!timelinePanel && !timelinePanel.lockedClipIds.has(id) }

    function openMenu(clipId, index) {
        if (!timelinePanel) return
        if (selectedIds.indexOf(clipId) < 0) {
            timelinePanel.selectOnly(clipId)
            anchorIndex = index
        }
        menuClipId = clipId
        menuTargets = timelinePanel.selectedClipIds.slice()
        ctxMenu.popup()
    }

    Menu {
        id: ctxMenu
        objectName: "gradeContextMenu"
        MenuItem {
            objectName: "copyGradeItem"
            text: "Copy grade"
            enabled: !!root.timelinePanel && root.menuClipId !== "" && root.timelinePanel.clipGrade(root.menuClipId) !== null
            onTriggered: root.gradeOps.copyGradeOf(root.menuClipId)
        }
        MenuItem {
            objectName: "pasteGradeItem"
            text: root.menuTargets.length > 1 ? "Paste grade to " + root.menuTargets.length + " clips" : "Paste grade"
            enabled: !!root.gradeOps && root.gradeOps.hasClipboard && root.menuTargets.some(root.editable)
            onTriggered: root.gradeOps.pasteGrade(root.menuTargets)
        }
        MenuItem {
            objectName: "removeGradeItem"
            text: "Remove grade"
            enabled: !!root.timelinePanel && root.menuTargets.some(function(id) {
                return root.timelinePanel.effectsRevision >= 0 && root.timelinePanel.clipGrade(id) !== null && root.editable(id) })
            onTriggered: root.gradeOps.removeGrades(root.menuTargets)
        }
    }

    color: "#202326"
    implicitHeight: cellH + 14

    function scrollBy(d) { strip.contentX = Math.max(0, Math.min(Math.max(0, strip.contentWidth - strip.width), strip.contentX - d)) }
    function ensureVisible() {
        var i = clipList ? clipList.indexOfClip(selectedId) : -1
        if (i >= 0) strip.positionViewAtIndex(i, ListView.Contain)
    }
    onSelectedIdChanged: ensureVisible()

    ListView {
        id: strip
        objectName: "thumbStrip"
        anchors.fill: parent
        anchors.margins: 4
        orientation: ListView.Horizontal
        spacing: 6
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: root.clipList ? root.clipList.model : null
        ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }

        // The model is rebuilt wholesale when the set of clips changes:
        // stay where the user was, and keep the selected clip visible.
        Connections {
            target: root.clipList
            function onStructureRevisionChanged() {
                Qt.callLater(function() { root.ensureVisible() })
            }
        }
        // Vertical wheel scrolls the strip sideways.
        ScrollWheel {
            id: stripWheel
            acceptedModifiers: Qt.NoModifier
            onWheel: function(event) {
                root.scrollBy(stripWheel.amount(event))
            }
        }

        delegate: Item {
            id: cell
            required property int index
            required property string clipId
            required property string trackId
            required property real start
            required property real dur
            required property real offset
            required property real speed
            required property string path
            required property string name
            required property string kind
            required property bool graded
            required property bool fx
            required property bool missing
            readonly property bool selected: clipId === root.selectedId
            readonly property bool inSelection: root.selectedIds.indexOf(clipId) >= 0
            readonly property bool isTitle: kind === "title"
            readonly property string mediaPath: {
                if (isTitle || path === "") return ""
                var px = Backend.installedProxyFor(path)
                return px !== "" ? px : path
            }
            // middle of the used range, snapped to 100 ms (cache reuse)
            readonly property int midMs: Math.round((offset + dur * speed / 2) * 10) * 100
            width: root.thumbW
            height: root.cellH

            Rectangle {
                id: frame
                width: parent.width
                height: root.thumbH + 2
                color: "#15171a"
                border.color: cell.selected ? "#ffb347" : (cell.inSelection ? "#c98f3c" : "#3a3d42")
                border.width: cell.selected ? 3 : (cell.inSelection ? 2 : 1)
                clip: true

                Image {
                    id: img
                    objectName: "thumbImage"
                    anchors.fill: parent
                    anchors.margins: 1
                    fillMode: Image.PreserveAspectCrop
                    asynchronous: true
                    cache: true
                    visible: status === Image.Ready
                    source: cell.mediaPath === "" || cell.missing ? "" : ClipThumbs.url(cell.mediaPath, cell.midMs, root.thumbW)
                }
                // title clips, missing media, a failed decode: name placeholder
                Rectangle {
                    anchors.fill: parent
                    anchors.margins: 1
                    visible: img.status !== Image.Ready
                    color: cell.isTitle ? "#3b2d52" : "#2a2d31"
                    Text {
                        anchors.fill: parent
                        anchors.margins: 6
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        text: (cell.isTitle ? "T  " : (cell.missing ? "missing\n" : "")) + cell.name
                        color: "#cfcfcf"
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                        elide: Text.ElideRight
                    }
                }
                // the clip has effects: the timeline's mark
                Rectangle {
                    objectName: "fxMark"
                    visible: cell.fx
                    anchors.top: parent.top; anchors.left: parent.left
                    anchors.margins: 4
                    width: fxText.implicitWidth + 8; height: 16; radius: 3
                    color: "#333333"
                    opacity: 0.85
                    Text { id: fxText; anchors.centerIn: parent; text: "fx"; color: "#7ad1ff"; font.pixelSize: 11; font.bold: true }
                }
                // grade mark
                Rectangle {
                    objectName: "gradeMark"
                    visible: cell.graded
                    anchors.top: parent.top; anchors.right: parent.right
                    anchors.margins: 4
                    width: 16; height: 16; radius: 3
                    color: "#ffb347"
                    Text { anchors.centerIn: parent; text: "G"; color: "#202326"; font.pixelSize: 11; font.bold: true }
                }
            }
            Text {
                anchors.top: frame.bottom
                anchors.topMargin: 3
                width: parent.width
                text: "#" + (cell.index + 1) + "  " + cell.trackId
                color: cell.selected ? "#ffb347" : "#dddddd"
                font.pixelSize: 11
                font.bold: cell.selected
                elide: Text.ElideRight
            }
            Text {
                anchors.top: frame.bottom
                anchors.topMargin: 17
                width: parent.width
                text: root.formatTimecode ? root.formatTimecode(cell.start * 1000) : cell.start.toFixed(2)
                color: "#8a8f96"
                font.pixelSize: 10
                elide: Text.ElideRight
            }

            MouseArea {
                objectName: "thumbCell_" + cell.clipId
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                onClicked: function(mouse) {
                    if (mouse.button === Qt.RightButton) root.openMenu(cell.clipId, cell.index)
                    else root.clickClip(cell.clipId, cell.index, mouse.modifiers)
                }
            }
        }
    }
}
