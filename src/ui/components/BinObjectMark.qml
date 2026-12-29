import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// The sign of a Project Bin row whose file has objects, or one that is being tracked.
// A click opens the Objects tab in the Logging workspace.
Item {
    id: mark
    property var task: null                 // ObjectTask
    property string path: ""                // "" = the row cannot have one
    readonly property string file: path !== "" ? Speech.plainPath(path) : ""
    property bool selected: false           // the row is lit
    signal openRequested()
    readonly property var list: task && file !== "" ? task.store.of(file) : []
    readonly property bool working: !!task && task.chain !== null && task.chain.path === file

    visible: list.length > 0
    width: working ? busyText.width : 13
    height: 14
    readonly property color tint: selected ? "white" : list.length ? list[0].colour : "#28c8ff"
    Rectangle { visible: !mark.working; x: 1; y: 2; width: 11; height: 11; radius: 5.5; color: "transparent"; border.color: mark.tint; border.width: 1.5
                Rectangle { anchors.centerIn: parent; width: 5; height: 5; radius: 2.5; color: mark.tint } }
    Text { id: busyText; visible: mark.working; anchors.verticalCenter: parent.verticalCenter; font.pixelSize: 10; font.bold: true; color: mark.selected ? "white" : "#4a9eff"
           text: visible ? Math.floor(MaskTracker.progress * 100) + "%" : "" }
    MouseArea {
        id: mouse
        anchors.fill: parent
        anchors.margins: -3
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: mark.openRequested()
    }
    ToolTip.visible: mouse.containsMouse
    ToolTip.delay: 500
    ToolTip.text: mouse.containsMouse ? (working ? "An object is being tracked\n" : "") + "Objects: " + list.map(function(o) { return o.name }).join(", ") + "\nClick: open them in Logging" : ""
}
