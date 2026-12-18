import QtQuick
import QtQuick.Controls

// A row of palette / mode icons (Resolve: the icons above the Curves panel,
// the mode icons at the right of the Primaries header). `model` is a list of
// {kind, tip, current} - kind is a ToolGlyph kind; only the palettes that exist
// are listed, add one line to extend. Entries are display-only until a second
// palette of the same panel exists (`current` marks the shown one).
Row {
    id: root
    property var model: []
    property int iconSize: 18
    spacing: 2
    Repeater {
        model: root.model
        delegate: Rectangle {
            required property var modelData
            objectName: "paletteTab_" + modelData.kind
            width: root.iconSize + 12; height: root.iconSize + 10
            radius: 3
            color: modelData.current ? "#3b3f45" : (ma.containsMouse ? "#2d3035" : "transparent")
            ToolGlyph { anchors.centerIn: parent; width: root.iconSize; height: root.iconSize; kind: modelData.kind
                        tint: modelData.current ? "#ffffff" : "#aeb3b9" }
            MouseArea { id: ma; anchors.fill: parent; hoverEnabled: true }
            ToolTip.visible: ma.containsMouse
            ToolTip.delay: 500
            ToolTip.text: modelData.tip
        }
    }
}
