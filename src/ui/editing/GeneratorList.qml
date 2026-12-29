import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// The Generators tab of the Project Bin: what the program itself can put on
// the timeline without a file. A row is dragged there (TimelineDropArea.qml,
// key "new-title-clip"); the clip it makes gets its own item in the Virtual tab.
ListView {
    id: root
    property var timelinePanel: null
    property var workspaceRoot: null        // the dragged label lives there, over everything

    // "HH:MM:SS.mmm", as a bin item's (TimelinePanel.durationToSeconds())
    function lengthText(secs) {
        var h = Math.floor(secs / 3600), m = Math.floor((secs % 3600) / 60), s = secs - h * 3600 - m * 60
        function two(n) { return (n < 10 ? "0" : "") + n }
        return two(h) + ":" + two(m) + ":" + (s < 10 ? "0" : "") + s.toFixed(3)
    }

    clip: true
    interactive: false                      // a drag takes the row to the timeline
    model: [{ kind: "title", name: "Title", icon: "T", note: "Drag it onto the timeline" }]

    delegate: Rectangle {
        id: row
        required property var modelData
        required property int index
        objectName: "generator_" + modelData.kind
        width: ListView.view.width
        height: 48
        color: area.containsMouse ? "#4a4f55" : index % 2 ? palette.alternateBase : palette.base
        Accessible.role: Accessible.ListItem
        Accessible.name: "Generator " + modelData.name

        Text {
            id: icon
            x: 8; width: 22
            anchors.verticalCenter: parent.verticalCenter
            horizontalAlignment: Text.AlignHCenter
            text: row.modelData.icon
            color: "#e0a050"; font.pixelSize: 18; font.bold: true
        }
        Column {
            anchors { left: icon.right; right: parent.right; leftMargin: 8; rightMargin: 8; verticalCenter: parent.verticalCenter }
            spacing: 2
            Text { text: row.modelData.name; color: "#dddddd"; font.pixelSize: 12; font.bold: true }
            Text { width: parent.width; text: row.modelData.note; color: "#9aa0a6"; font.pixelSize: 10; elide: Text.ElideRight }
        }

        Item {
            id: proxy
            parent: root.workspaceRoot
            visible: area.dragging
            width: 160; height: 28
            z: 10000
            Drag.active: area.dragging
            Drag.dragType: Drag.Internal
            Drag.supportedActions: Qt.CopyAction
            Drag.keys: ["new-title-clip"]
            Drag.hotSpot.x: 12
            Drag.hotSpot.y: height / 2
            // the payload of a bin item, without an itemId: the drop makes that
            Drag.mimeData: ({
                "text/plain": row.modelData.name,
                "application/x-video-clip": JSON.stringify({
                    clipKind: row.modelData.kind, itemName: row.modelData.name, itemPath: "",
                    duration: root.lengthText(root.timelinePanel ? root.timelinePanel.defaultTitleDuration : 5),
                    hasVideo: true, hasAudio: false
                })
            })
            Rectangle {
                anchors.fill: parent
                // (the timeline shows the clip itself while it can go there)
                opacity: root.workspaceRoot && root.workspaceRoot.timelineDropActive ? 0 : 0.85
                color: "#5a9eff"
                radius: 4
                Text { anchors.centerIn: parent; text: "+ " + row.modelData.name; color: "white"; font.pixelSize: 11 }
            }
        }
        MouseArea {
            id: area
            anchors.fill: parent
            hoverEnabled: true
            ToolTip.visible: containsMouse && !pressed
            ToolTip.delay: 500
            ToolTip.text: "Onto an empty place of a video track, or onto a clip: then it goes on the free track above"
            preventStealing: true
            property bool dragging: false
            property point from
            function follow(mouse) {
                var g = mapToItem(root.workspaceRoot, mouse.x, mouse.y)
                proxy.x = g.x - proxy.Drag.hotSpot.x
                proxy.y = g.y - proxy.Drag.hotSpot.y
            }
            onPressed: function(mouse) { from = Qt.point(mouse.x, mouse.y); dragging = false; follow(mouse) }
            onPositionChanged: function(mouse) {
                if (!pressed) return
                follow(mouse)
                if (!dragging && Math.hypot(mouse.x - from.x, mouse.y - from.y) > 5) { dragging = true; proxy.Drag.start() }
            }
            onReleased: { if (dragging) proxy.Drag.drop(); dragging = false }
            onCanceled: dragging = false
        }
    }
}
