import QtQuick
import QtQuick.Controls

// A row of palette / mode icons (Resolve: the icons above the Curves panel,
// the mode icons at the right of the Primaries header). `model` is a list of
// {kind, tip, current, enabled} - kind is a ToolGlyph kind; add one line to
// extend. Clicking an enabled, not current entry emits activated(kind).
Row {
    id: root
    property var model: []
    property int iconSize: 18
    property var dots: ({})          // kind -> true: an orange dot, the palette has adjustments
    signal activated(string kind)
    spacing: 2
    Repeater {
        model: root.model
        delegate: Rectangle {
            required property var modelData
            objectName: "paletteTab_" + modelData.kind
            width: root.iconSize + 12; height: root.iconSize + 10
            radius: 3
            color: modelData.current ? "#3b3f45" : (ma.containsMouse && modelData.enabled !== false ? "#2d3035" : "transparent")
            opacity: modelData.enabled === false ? 0.35 : 1
            ToolGlyph { anchors.centerIn: parent; width: root.iconSize; height: root.iconSize; kind: modelData.kind
                        tint: modelData.current ? "#ffffff" : "#aeb3b9" }
            Rectangle {
                objectName: "paletteDot_" + modelData.kind
                visible: root.dots[modelData.kind] === true
                anchors { bottom: parent.bottom; bottomMargin: 1; horizontalCenter: parent.horizontalCenter }
                width: 4; height: 4; radius: 2; color: "#f08a24"
            }
            MouseArea {
                id: ma; anchors.fill: parent; hoverEnabled: true
                onClicked: if (modelData.enabled !== false && !modelData.current) root.activated(modelData.kind)
            }
            ToolTip.visible: ma.containsMouse
            ToolTip.delay: 500
            ToolTip.text: modelData.tip
        }
    }
}
