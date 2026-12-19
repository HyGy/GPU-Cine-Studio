import QtQuick
import QtQuick.Controls

// Thin vertical bar with a tab that collapses / expands a side panel (the
// Editing layout's Project Bin, Clip Monitor, Audio Mixer / Transition).
// `collapseToLeft`: the panel shrinks to the left (tab arrow ◀ while open).
Rectangle {
    id: root
    property bool collapsed: false
    property bool collapseToLeft: true
    property string what: ""                      // tooltip / accessible name
    signal toggled()

    width: 10
    color: "#1a1c1f"

    Rectangle {
        anchors.centerIn: parent
        width: root.width - 2
        height: 40
        radius: 2
        color: tabMouse.containsMouse ? "#6b7380" : "#555b62"
        Text {
            anchors.centerIn: parent
            // open: arrow towards where it collapses; collapsed: towards where it opens
            text: (root.collapseToLeft !== root.collapsed) ? "◀" : "▶"
            color: tabMouse.containsMouse ? "white" : "#c8ccd0"
            font.pixelSize: 6
        }
        MouseArea {
            id: tabMouse
            objectName: root.objectName + "Toggle"
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            Accessible.role: Accessible.Button
            Accessible.name: (root.collapsed ? "Expand " : "Collapse ") + root.what
            Accessible.onPressAction: root.toggled()
            onClicked: root.toggled()
        }
        ToolTip.visible: tabMouse.containsMouse
        ToolTip.delay: 600
        ToolTip.text: (root.collapsed ? "Show " : "Hide ") + root.what
    }
}
