import QtQuick

// The tabs in the header of a Clip Information box. The first title may be
// long: it is cut, the others are not.
Row {
    id: root
    property var titles: []
    property int current: 0
    property int fontSize: 11
    property string prefix: "infoTab_"      // the tabs' object names
    signal picked(int index)
    spacing: 14
    clip: true
    Repeater {
        id: tabs
        model: root.titles.length
        delegate: Item {
            id: tab
            required property int index
            readonly property bool on: index === root.current
            objectName: root.prefix + index
            readonly property real others: { var w = 0; for (var i = 1; i < tabs.count; i++) if (tabs.itemAt(i)) w += tabs.itemAt(i).width + root.spacing; return w }
            width: index === 0 ? Math.min(label.implicitWidth, Math.max(40, root.width - others)) : label.implicitWidth
            height: label.implicitHeight + 4
            Text {
                id: label
                width: tab.index === 0 ? parent.width : implicitWidth
                text: root.titles[tab.index]
                color: tab.on ? "#4a9eff" : mouse.containsMouse ? "#dfe2e5" : "#8a8f96"
                font.pixelSize: root.fontSize
                font.bold: true
                elide: Text.ElideRight
            }
            Rectangle { visible: tab.on; anchors.bottom: parent.bottom; width: parent.width; height: 2; color: "#4a9eff" }
            MouseArea { id: mouse; anchors.fill: parent; hoverEnabled: true; onClicked: if (!tab.on) root.picked(tab.index) }
        }
    }
}
