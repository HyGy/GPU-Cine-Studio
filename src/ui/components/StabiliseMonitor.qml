import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// Over the picture of Logging's Clip Monitor while the Stabilisation tab is open: the parts of the
// picture in their colours; a click corrects them (StabilisePanel.qml).
Item {
    id: root
    property var panel: null                // StabilisePanel
    property var engine: null
    property Item video: null               // the picture itself, for the magnifier
    readonly property bool standing: !!panel && !panel.playing

    // (two pictures: the one before stays until the new one is made, so nothing blinks)
    property int front: 0
    readonly property string wanted: panel && standing ? panel.picture : ""
    readonly property string painted: visible && wanted !== "" && pictures.itemAt(front) ? String(pictures.itemAt(front).source) : ""
    onWantedChanged: {
        if (wanted === "") { for (var i = 0; i < pictures.count; i++) pictures.itemAt(i).source = ""; return }
        if (String(pictures.itemAt(front).source) !== wanted) pictures.itemAt(1 - front).source = wanted
    }
    Item {
        id: overlay
        anchors.fill: parent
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
                mipmap: true        // (the grid's thin lines in a small monitor)
                onStatusChanged: if (status === Image.Ready && String(source) === root.wanted) { root.front = index; pictures.itemAt(1 - index).source = "" }
            }
        }
    }
    MouseArea {
        id: mouse
        objectName: "partsMouse"
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: root.standing && root.panel.found.id ? Qt.CrossCursor : Qt.ArrowCursor
        onClicked: function(e) {
            if (root.engine.playing) { root.engine.pause(); return }
            root.panel.click(e.x / width, e.y / height)
        }
    }
    // What is under the mouse, larger, beside it; the cross is where a click goes.
    Rectangle {
        id: magnifier
        objectName: "partsMagnifier"
        readonly property int times: 5
        readonly property real mx: mouse.mouseX
        readonly property real my: mouse.mouseY
        readonly property size piece: Qt.size((width - 2) / times, (height - 2) / times)
        visible: root.visible && root.standing && !!root.video && root.video.visible && root.panel.partsId !== "" && mouse.containsMouse
        // beside the mouse, where there is room in the monitor (its black edges count too)
        readonly property real wide: root.parent ? root.parent.width : root.width
        readonly property real high: root.parent ? root.parent.height : root.height
        width: Math.min(182, Math.floor(high) - 4); height: width
        x: root.x + mx + 24 + width <= wide ? mx + 24 : mx - 24 - width
        y: Math.max(2, Math.min(high - height - 2, root.y + my - height / 2)) - root.y
        color: "black"; border.color: "#dfe2e5"
        ShaderEffectSource {
            anchors { fill: parent; margins: 1 }
            sourceItem: magnifier.visible ? root.video : null
            sourceRect: Qt.rect(root.x - (root.video ? root.video.x : 0) + magnifier.mx - magnifier.piece.width / 2, root.y - (root.video ? root.video.y : 0) + magnifier.my - magnifier.piece.height / 2, magnifier.piece.width, magnifier.piece.height)
            textureSize: Qt.size(width * 2, height * 2)
        }
        ShaderEffectSource {
            anchors { fill: parent; margins: 1 }
            opacity: 0.6
            sourceItem: magnifier.visible ? overlay : null
            sourceRect: Qt.rect(magnifier.mx - magnifier.piece.width / 2, magnifier.my - magnifier.piece.height / 2, magnifier.piece.width, magnifier.piece.height)
            textureSize: Qt.size(width * 2, height * 2)
        }
        Repeater {
            model: [[0, 14], [0, -14], [14, 0], [-14, 0]]
            Rectangle {
                required property var modelData
                anchors { centerIn: parent; horizontalCenterOffset: modelData[0]; verticalCenterOffset: modelData[1] }
                width: modelData[0] ? 18 : 3; height: modelData[0] ? 3 : 18
                color: "white"; border.color: "black"
            }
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
        function onPlayingChanged() {
            var file = root.engine.currentFile      // (stopped because another one is opened: that one stays where it is put)
            if (!root.engine.playing && root.engine.position > 0 && root.visible) Qt.callLater(function() { if (root.engine.currentFile === file) root.panel.seekRequested(root.panel.position + root.panel.frame / 2) })
        }
    }
}
