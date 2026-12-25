import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
import "GradeKeys.js" as GK

// The keyframes of the selected node (Colour tab, under the palettes): one lane
// per track over the length of the clip. Diamond = dynamic (the values run
// linearly to the next one), circle = static (they jump there). Click = go to
// it, drag = move it, right click = menu. The header is always there, the lanes
// open with its arrow.
Rectangle {
    id: root
    property var keyframes: null           // GradeKeyframes
    property string nodeId: ""
    property string nodeName: ""
    property var formatTimecode: null
    property bool open: String(Backend.getSetting("colour/keyframesOpen", false)) === "true"
    function toggleOpen() { open = !open; Backend.setSetting("colour/keyframesOpen", open) }

    readonly property var node: keyframes ? keyframes.node(nodeId) : null
    readonly property var tracks: GK.tracks(node)
    readonly property int keyCount: node ? GK.keys(node.params, "", keyframes.eps).length : 0
    readonly property int headerH: 24
    readonly property int laneH: 20
    readonly property int labelW: 130
    implicitHeight: headerH + (open ? Math.max(1, Math.min(6, tracks.length)) * laneH + 4 : 0)

    color: "#202326"
    border.color: "#101113"
    clip: true

    // the keyframe picked last: {track, t}
    property var picked: null
    onNodeIdChanged: picked = null

    component HeaderButton: Item {
        id: hb
        property string label: ""
        property string tip: ""
        property bool on: false
        signal clicked()
        implicitWidth: hbText.implicitWidth + 12
        implicitHeight: 18
        opacity: enabled ? 1 : 0.4
        Rectangle { anchors.fill: parent; radius: 3; color: hb.on ? "#3a6ea5" : hbMa.containsMouse ? "#3a3d42" : "#2a2c30"; border.color: "#4c5056" }
        Text { id: hbText; anchors.centerIn: parent; text: hb.label; color: "#e8eaed"; font.pixelSize: 11 }
        MouseArea {
            id: hbMa
            anchors.fill: parent
            hoverEnabled: true
            Accessible.role: Accessible.Button
            Accessible.name: hb.tip
            Accessible.onPressAction: hb.clicked()
            onClicked: hb.clicked()
        }
        ToolTip.visible: hbMa.containsMouse && hb.tip !== ""
        ToolTip.delay: 600
        ToolTip.text: hb.tip
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0
        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: root.headerH
            Layout.leftMargin: 6
            Layout.rightMargin: 8
            spacing: 6
            HeaderButton {
                objectName: "keyframesOpenButton"
                label: root.open ? "▾" : "▸"
                tip: root.open ? "Hide the keyframe tracks" : "Show the keyframe tracks"
                onClicked: root.toggleOpen()
            }
            Text {
                objectName: "keyframesTitle"
                text: "Keyframes" + (root.nodeName !== "" ? " - " + root.nodeName : "") + (root.keyCount > 0 ? " (" + root.keyCount + ")" : "")
                color: "#d5d8dc"; font.pixelSize: 12
                TapHandler { onDoubleTapped: root.toggleOpen() }
            }
            Item { Layout.fillWidth: true }
            HeaderButton {
                objectName: "previousKeyframeButton"
                label: "◀"; tip: "Previous keyframe ([)"
                enabled: root.keyCount > 0 && !isNaN(root.keyframes.neighbour(root.nodeId, "", -1))
                onClicked: root.keyframes.jump(root.nodeId, -1)
            }
            HeaderButton {
                objectName: "nextKeyframeButton"
                label: "▶"; tip: "Next keyframe (])"
                enabled: root.keyCount > 0 && !isNaN(root.keyframes.neighbour(root.nodeId, "", 1))
                onClicked: root.keyframes.jump(root.nodeId, 1)
            }
            HeaderButton {
                objectName: "autoKeyframeButton"
                label: "Auto"
                on: !!root.keyframes && root.keyframes.auto
                tip: on ? "Auto keyframe is on: a change in a track that has keyframes makes one at the playhead"
                        : "Auto keyframe is off: a change alters the keyframe left of the playhead"
                onClicked: root.keyframes.setAuto(!root.keyframes.auto)
            }
        }

        Flickable {
            id: lanes
            objectName: "keyframeLanes"
            visible: root.open
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentHeight: laneColumn.height
            boundsBehavior: Flickable.StopAtBounds
            interactive: contentHeight > height
            ScrollBar.vertical: ScrollBar { policy: lanes.interactive ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
            Text {
                visible: root.tracks.length === 0
                x: 8; y: 2
                text: root.node ? "A parallel mixer has nothing to keyframe." : "Select a node to see its keyframes."
                color: "#888888"; font.pixelSize: 11
            }
            Column {
                id: laneColumn
                width: lanes.width - (lanes.interactive ? 12 : 0)
                Repeater {
                    model: root.tracks
                    delegate: Item {
                        id: lane
                        required property var modelData
                        required property int index
                        readonly property string track: modelData.id
                        readonly property var keys: root.node ? GK.keys(root.node.params, track, root.keyframes.eps) : []
                        objectName: "keyframeLane_" + track
                        width: laneColumn.width
                        height: root.laneH
                        Rectangle { anchors.fill: parent; color: lane.index % 2 ? "#24272b" : "#1e2023" }
                        KeyButton {
                            objectName: "keyButton_" + lane.track
                            x: 4
                            anchors.verticalCenter: parent.verticalCenter
                            enabled: !!root.node && !root.node.locked
                            animated: lane.keys.length > 0
                            here: !!root.keyframes && GK.keyAt(lane.keys, root.keyframes.time, root.keyframes.eps) >= 0
                            what: lane.modelData.name
                            onClicked: root.keyframes.toggle(root.nodeId, lane.track)
                        }
                        Text {
                            x: 28; width: root.labelW - 32
                            anchors.verticalCenter: parent.verticalCenter
                            text: lane.modelData.name
                            elide: Text.ElideRight
                            color: lane.keys.length ? "#f0f0f0" : "#9a9ea4"; font.pixelSize: 11
                        }
                        Item {
                            id: rail
                            objectName: "keyframeRail_" + lane.track
                            x: root.labelW
                            width: parent.width - root.labelW - 10
                            height: parent.height
                            readonly property real span: root.keyframes ? Math.max(1 / root.keyframes.fps, root.keyframes.duration) : 1
                            function xOf(t) { return (t - root.keyframes.mediaStart) / span * width }
                            // on the clip's frame grid
                            function tOf(px) { return root.keyframes.mediaAt(root.keyframes.timelineAt(root.keyframes.mediaStart + Math.max(0, Math.min(1, px / width)) * span)) }
                            Rectangle { anchors.verticalCenter: parent.verticalCenter; width: parent.width; height: 1; color: "#4a4e54" }
                            MouseArea {                       // the lane itself: go there; right click: a keyframe there
                                anchors.fill: parent
                                acceptedButtons: Qt.LeftButton | Qt.RightButton
                                onPressed: function(m) { if (m.button === Qt.LeftButton) root.keyframes.seekTo(rail.tOf(m.x)) }
                                onPositionChanged: function(m) { if (pressedButtons & Qt.LeftButton) root.keyframes.seekTo(rail.tOf(m.x)) }
                                onClicked: function(m) { if (m.button === Qt.RightButton) menu.show(lane.track, null) }
                            }
                            Repeater {
                                model: lane.keys
                                delegate: Item {
                                    id: mark
                                    required property var modelData
                                    required property int index
                                    objectName: "keyframe_" + lane.track + "_" + index
                                    // a keyframe outside the clip (trimmed away) still works, it is only not shown
                                    readonly property bool inside: modelData.t > root.keyframes.mediaStart - root.keyframes.eps
                                                                   && modelData.t < root.keyframes.mediaStart + rail.span + root.keyframes.eps
                                    visible: inside
                                    property real dragT: NaN
                                    readonly property bool isPicked: !!root.picked && root.picked.track === lane.track
                                                                     && Math.abs(root.picked.t - modelData.t) < root.keyframes.eps
                                    x: rail.xOf(isNaN(dragT) ? modelData.t : dragT) - width / 2
                                    width: 14; height: rail.height
                                    Rectangle {
                                        anchors.centerIn: parent
                                        width: mark.modelData.hold ? 9 : 8; height: width
                                        radius: mark.modelData.hold ? width / 2 : 0
                                        rotation: mark.modelData.hold ? 0 : 45
                                        antialiasing: true
                                        color: mark.isPicked || !isNaN(mark.dragT) ? "#ffffff" : "#e8a33d"
                                        border.color: "#1a1a1a"
                                    }
                                    MouseArea {
                                        id: markMa
                                        anchors.fill: parent
                                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                                        hoverEnabled: true
                                        preventStealing: true
                                        property real pressX: 0
                                        property bool moved: false
                                        onPressed: function(m) { pressX = m.x; moved = false }
                                        onPositionChanged: function(m) {
                                            if (!(pressedButtons & Qt.LeftButton)) return
                                            if (!moved && Math.abs(m.x - pressX) < 4) return
                                            if (root.node && root.node.locked) return
                                            moved = true
                                            mark.dragT = rail.tOf(mapToItem(rail, m.x, 0).x)
                                        }
                                        onReleased: function(m) {
                                            if (m.button !== Qt.LeftButton) return
                                            var kf = root.keyframes, node = root.nodeId, track = lane.track
                                            var from = mark.modelData.t, to = mark.dragT
                                            mark.dragT = NaN
                                            var drop = moved && !isNaN(to) && Math.abs(to - from) > 1e-6
                                            root.picked = { track: track, t: drop ? to : from }
                                            // the edit remakes this delegate: nothing of it after the call
                                            if (drop) kf.move(node, track, from, to)
                                            else if (!moved) kf.seekTo(from)
                                        }
                                        onCanceled: mark.dragT = NaN
                                        onClicked: function(m) { if (m.button === Qt.RightButton) menu.show(lane.track, mark.modelData) }
                                    }
                                    ToolTip.visible: markMa.containsMouse && !markMa.pressed
                                    ToolTip.delay: 500
                                    ToolTip.text: (root.formatTimecode ? root.formatTimecode(root.keyframes.timelineAt(modelData.t) * 1000) : modelData.t.toFixed(2) + " s")
                                                  + (modelData.hold ? "  static" : "")
                                }
                            }
                            Rectangle {                       // playhead
                                x: root.keyframes ? rail.xOf(root.keyframes.time) - 0.5 : 0
                                width: 1; height: parent.height; color: "#ff4d4d"
                            }
                        }
                    }
                }
            }
        }
    }

    Menu {
        id: menu
        objectName: "keyframeMenu"
        property string track: ""
        property var key: null
        function show(track_, key_) {
            track = track_
            key = key_
            if (key_) root.picked = { track: track_, t: key_.t }
            popup()
        }
        MenuItem {
            objectName: "keyframeMenuAdd"
            text: "Add Keyframe at the Playhead"
            enabled: !!root.node && !root.node.locked && !!root.keyframes
                     && GK.keyAt(root.keyframes.keysOf(root.nodeId, menu.track), root.keyframes.time, root.keyframes.eps) < 0
            onTriggered: root.keyframes.toggle(root.nodeId, menu.track)
        }
        MenuItem {
            objectName: "keyframeMenuHold"
            text: menu.key && menu.key.hold ? "Change to Dynamic Keyframe" : "Change to Static Keyframe"
            enabled: !!menu.key && !!root.node && !root.node.locked
            onTriggered: root.keyframes.setHold(root.nodeId, menu.track, menu.key.t, !menu.key.hold)
        }
        MenuSeparator {}
        MenuItem {
            objectName: "keyframeMenuDelete"
            text: "Delete Keyframe"
            enabled: !!menu.key && !!root.node && !root.node.locked
            onTriggered: root.keyframes.remove(root.nodeId, menu.track, menu.key.t)
        }
        MenuItem {
            objectName: "keyframeMenuDeleteAll"
            text: "Delete All Keyframes of This Track"
            enabled: !!root.node && !root.node.locked && !!root.keyframes && root.keyframes.keysOf(root.nodeId, menu.track).length > 0
            onTriggered: root.keyframes.removeAll(root.nodeId, menu.track)
        }
    }
}
