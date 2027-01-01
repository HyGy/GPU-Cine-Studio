import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// Over the picture of Logging's Clip Monitor while the Stabilisation tab is open: the parts of the
// picture in their colours; a click corrects them (StabilisePanel.qml).
Item {
    id: root
    property var panel: null                // StabilisePanel
    property var engine: null
    readonly property bool standing: !!panel && !panel.playing

    // (two pictures: the one before stays until the new one is made, so nothing blinks)
    property int front: 0
    readonly property string wanted: panel && standing ? panel.picture : ""
    readonly property string painted: visible && wanted !== "" && pictures.itemAt(front) ? String(pictures.itemAt(front).source) : ""
    onWantedChanged: {
        if (wanted === "") { for (var i = 0; i < pictures.count; i++) pictures.itemAt(i).source = ""; return }
        if (String(pictures.itemAt(front).source) !== wanted) pictures.itemAt(1 - front).source = wanted
    }
    Repeater {
        id: pictures
        model: 2
        Image {
            required property int index
            objectName: "partsPicture" + index
            anchors.fill: parent
            visible: root.front === index
            asynchronous: true
            cache: false
            smooth: true
            onStatusChanged: if (status === Image.Ready && String(source) === root.wanted) { root.front = index; pictures.itemAt(1 - index).source = "" }
        }
    }
    MouseArea {
        objectName: "partsMouse"
        anchors.fill: parent
        cursorShape: root.standing && root.panel.found.id ? Qt.CrossCursor : Qt.ArrowCursor
        onClicked: function(e) {
            if (root.engine.playing) { root.engine.pause(); return }
            root.panel.click(e.x / width, e.y / height)
        }
    }
    Rectangle {
        objectName: "partsBusy"
        visible: root.standing && (root.panel.looking && !root.panel.found.id && !root.panel.found.error || root.panel.correcting)
        anchors { horizontalCenter: parent.horizontalCenter; top: parent.top; topMargin: 14 }
        width: busyRow.width + 24; height: 34; radius: 6
        color: "#e6202326"; border.color: "#3daee9"
        Row {
            id: busyRow
            anchors.centerIn: parent
            spacing: 8
            BusyIndicator { width: 20; height: 20; padding: 0; anchors.verticalCenter: parent.verticalCenter; running: parent.parent.visible }
            Text { anchors.verticalCenter: parent.verticalCenter; text: root.standing && root.panel.correcting ? "Finding what was clicked..." : "Looking at the picture..."; color: "white"; font.pixelSize: 13 }
        }
    }
    // where it stops is a time, not a picture: go to that picture
    Connections {
        target: root.engine
        ignoreUnknownSignals: true
        function onPlayingChanged() { if (!root.engine.playing && root.engine.position > 0 && root.visible) Qt.callLater(function() { root.panel.seekRequested(root.panel.position + root.panel.frame / 2) }) }
    }
}
