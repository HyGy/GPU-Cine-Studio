import QtQuick
import QtQuick.Controls

// Keyframe diamond of a palette / a row of the keyframe panel: empty = the track
// has no keyframes, outlined = it has some, filled = one is under the playhead.
// A click adds or removes the one under the playhead.
Item {
    id: root
    property bool animated: false
    property bool here: false
    property string what: ""
    signal clicked()
    implicitWidth: 20
    implicitHeight: 20
    opacity: enabled ? 1 : 0.35
    Rectangle {
        anchors.centerIn: parent
        width: 9; height: 9
        rotation: 45
        color: root.here ? "#e8a33d" : "transparent"
        border.width: 1.5
        border.color: root.animated ? "#e8a33d" : ma.containsMouse ? "#e0e0e0" : "#8a8f96"
        antialiasing: true
    }
    MouseArea {
        id: ma
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        Accessible.role: Accessible.Button
        Accessible.name: (root.here ? "Remove keyframe: " : "Add keyframe: ") + root.what
        Accessible.onPressAction: root.clicked()
        onClicked: root.clicked()
    }
    ToolTip.visible: ma.containsMouse
    ToolTip.delay: 600
    ToolTip.text: (root.here ? "Remove the " + root.what + " keyframe at the playhead" : "Add a " + root.what + " keyframe at the playhead")
}
