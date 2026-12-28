import QtQuick

// The object mask over the monitor picture: the mask in colour, with its outline, and the clicks
// (green + / red -) of this picture. Click = add (or subtract, with the - tool or
// Shift), right click on a point = remove it. `pic` is the picture's rectangle here.
Item {
    id: root
    property var mask: null              // MaskTask
    property string clipId: ""
    property string nodeId: ""
    property rect pic: Qt.rect(0, 0, width, height)
    property real clipPosition: 0        // seconds in the media
    property bool subtract: false
    property bool shown: true            // the coloured mask

    readonly property var here: mask && nodeId !== "" ? (mask.revision, mask.pointsAt(clipId, nodeId, clipPosition)) : []
    readonly property bool busy: !!mask && nodeId !== "" && (mask.revision, mask.busy(clipId, nodeId, clipPosition))
    signal refused(string why)

    Image {
        objectName: "maskOverlayImage"
        x: root.pic.x; y: root.pic.y; width: root.pic.width; height: root.pic.height
        visible: root.shown && source != ""
        cache: false
        smooth: true
        mipmap: true
        source: root.mask && root.nodeId !== "" ? (root.mask.revision, root.mask.url(root.clipId, root.nodeId, root.clipPosition)) : ""
    }

    MouseArea {
        objectName: "maskOverlayMouse"
        x: root.pic.x; y: root.pic.y; width: root.pic.width; height: root.pic.height
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        cursorShape: Qt.CrossCursor
        onPressed: function(e) {
            if (!root.mask) return
            if (e.button === Qt.RightButton) {
                var hit = root.here.find(function(h) { return Math.hypot(h.point.x * width - e.x, h.point.y * height - e.y) < 10 })
                if (hit) root.mask.removePoint(root.clipId, root.nodeId, hit.index); else e.accepted = false
                return
            }
            var why = root.mask.addPoint(root.clipId, root.nodeId, root.clipPosition, e.x / width, e.y / height, root.subtract === !!(e.modifiers & Qt.ShiftModifier))
            if (why) root.refused(why)
        }
    }

    Repeater {
        model: root.here
        delegate: Rectangle {
            required property var modelData
            readonly property bool add: modelData.point.add
            objectName: "maskPoint"
            x: root.pic.x + modelData.point.x * root.pic.width - width / 2
            y: root.pic.y + modelData.point.y * root.pic.height - height / 2
            width: 9; height: 9; radius: 4.5              // small: the object may be small too
            color: add ? "#2fae4e" : "#d8433b"; border.color: "white"; border.width: 1
            Rectangle { anchors.centerIn: parent; width: 5; height: 1; color: "white" }
            Rectangle { anchors.centerIn: parent; width: 1; height: 5; color: "white"; visible: parent.add }
            Rectangle {                             // the model is at work
                objectName: "maskBusyRing"
                visible: root.busy && modelData.index === root.here[root.here.length - 1].index
                anchors.centerIn: parent
                width: 26; height: 26; radius: 13; color: "transparent"; border.color: "white"; border.width: 2
                SequentialAnimation on opacity {
                    running: root.busy; loops: Animation.Infinite
                    NumberAnimation { from: 1; to: 0.2; duration: 450 }
                    NumberAnimation { from: 0.2; to: 1; duration: 450 }
                }
            }
        }
    }
}
