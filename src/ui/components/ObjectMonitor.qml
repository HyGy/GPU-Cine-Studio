import QtQuick
import VideoEditor 1.0
import "../colour"

// Over the picture of Logging's Clip Monitor while the Objects tab is open: the mask of the chosen
// object in its colour, and the clicks. The first click on a file without an object makes one.
Item {
    id: root
    property var panel: null                // ObjectsPanel
    property var engine: null
    readonly property var task: panel ? panel.task : null
    readonly property bool ready: !!panel && panel.file !== "" && engine.playing === false

    MaskOverlay {
        objectName: "objectOverlay"
        anchors.fill: parent
        enabled: root.ready && root.panel.objectId !== ""
        mask: root.task
        clipId: root.panel ? root.panel.file : ""
        nodeId: root.panel ? root.panel.objectId : ""
        clipPosition: root.panel ? root.panel.position : 0
        tool: root.panel ? root.panel.tool : "add"
        shown: !!root.panel && root.panel.shown
        onRefused: function(why) { root.panel.note = why }
    }
    MouseArea {
        objectName: "objectFirstClick"
        anchors.fill: parent
        visible: !!root.panel && root.panel.file !== "" && (!root.ready || root.panel.objectId === "")
        cursorShape: root.ready ? Qt.CrossCursor : Qt.ArrowCursor
        onClicked: function(e) {
            if (root.engine.playing) { root.engine.pause(); return }
            root.panel.firstClick(e.x / width, e.y / height)
        }
    }
    // where it stops is a time, not a picture: go to that picture
    Connections {
        target: root.engine
        ignoreUnknownSignals: true
        function onPlayingChanged() { if (!root.engine.playing && root.engine.position > 0 && root.visible) Qt.callLater(root.panel.settle) }
    }
}
