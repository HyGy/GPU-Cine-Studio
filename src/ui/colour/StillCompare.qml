import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// The still of the Gallery being compared, over the left (or top) part of the
// monitor's picture, with a line that can be dragged. Its parent is exactly
// the picture's rectangle. Display only.
Item {
    id: root
    property bool active: false
    anchors.fill: parent
    visible: active && Stills.compareId !== ""

    readonly property real at: Stills.vertical ? Math.round(width * Stills.split) : Math.round(height * Stills.split)

    Item {
        clip: true
        width: Stills.vertical ? root.at : root.width
        height: Stills.vertical ? root.height : root.at
        Rectangle { anchors.fill: parent; color: "black" }
        Image {
            id: picture
            objectName: "stillCompareImage"
            width: root.width; height: root.height
            fillMode: Image.PreserveAspectFit
            cache: false
            source: root.visible ? "image://still/" + Stills.compareId : ""
        }
    }
    component Tag: Rectangle {
        property string text: ""
        width: label.implicitWidth + 10; height: label.implicitHeight + 4
        radius: 3
        color: "#a0101113"
        Text { id: label; anchors.centerIn: parent; text: parent.text; color: "white"; font.pixelSize: 11 }
    }
    Tag { text: "Still"; x: 6; y: 6; visible: root.at > (Stills.vertical ? width : height) + 12 }
    Tag {
        text: "Current"
        x: root.width - width - 6
        y: Stills.vertical ? 6 : root.height - height - 6
        visible: (Stills.vertical ? root.width - width : root.height - height) - root.at > 12
    }

    MouseArea {
        objectName: "stillCompareLine"
        x: Stills.vertical ? root.at - 6 : 0
        y: Stills.vertical ? 0 : root.at - 6
        width: Stills.vertical ? 13 : root.width
        height: Stills.vertical ? root.height : 13
        cursorShape: Stills.vertical ? Qt.SplitHCursor : Qt.SplitVCursor
        hoverEnabled: true
        preventStealing: true
        onPositionChanged: function(m) {
            if (!pressed) return
            var p = mapToItem(root, m.x, m.y)
            // a grip stays reachable at both ends
            var v = Stills.vertical ? p.x / root.width : p.y / root.height
            Stills.split = Math.max(0.01, Math.min(0.99, v))
        }
        onDoubleClicked: Stills.split = 0.5
        Rectangle {
            anchors.centerIn: parent
            width: Stills.vertical ? (parent.containsMouse || parent.pressed ? 3 : 1) : parent.width
            height: Stills.vertical ? parent.height : (parent.containsMouse || parent.pressed ? 3 : 1)
            color: "white"
        }
    }
}
