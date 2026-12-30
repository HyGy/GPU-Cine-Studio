import QtQuick

// The bar over the palettes (DaVinci Resolve's palette bar): one strip, divided like
// the panels under it, each part with the icons that switch its own panel. The panels
// say where they are (left / middle / right); one that is not shown has no part, its
// icons join the left one. An orange dot = the palette changes the selected node.
Rectangle {
    id: root
    property Item leftPanel: null
    property Item middlePanel: null
    property Item rightPanel: null
    property string leftKind: "primaries"      // shown when the middle panel is hidden: also one of the middle kinds
    property string middleKind: "curves"
    property string rightKind: "scopes"
    property var dots: ({})
    signal leftPicked(string kind)
    signal middlePicked(string kind)
    signal rightPicked(string kind)

    readonly property bool merged: !middlePanel || !middlePanel.visible || !leftPanel || !leftPanel.visible
    readonly property var middleKinds: [["mixer", "RGB Mixer"], ["curves", "Curves"], ["qualifier", "Qualifier"], ["window", "Window"], ["tracker", "Tracker"], ["mask", "Object Mask"], ["fx", "Effects"], ["key", "Key"], ["lut", "LUT"]]
    function entries(kinds, current) { return kinds.map(function(k) { return { kind: k[0], tip: k[1], current: current === k[0] } }) }

    implicitHeight: 34
    color: "#26282c"
    Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: "#141517" }

    readonly property real leftEnd: !rightPanel ? width : merged ? rightPanel.x : middlePanel.x
    Item {
        objectName: "paletteBarLeft"
        x: 0; width: root.leftEnd; height: parent.height
        PaletteTabs {
            anchors { left: parent.left; leftMargin: 8; verticalCenter: parent.verticalCenter }
            dots: root.dots
            model: root.entries([["primaries", "Color Wheels"]].concat(root.merged ? root.middleKinds : []), root.leftKind)
            onActivated: function(kind) { root.leftPicked(kind) }
        }
    }
    Item {
        objectName: "paletteBarMiddle"
        visible: !root.merged
        x: root.leftEnd; width: root.rightPanel ? root.rightPanel.x - x : 0; height: parent.height
        Rectangle { width: 1; height: parent.height; color: "#141517" }
        PaletteTabs {
            anchors.centerIn: parent
            dots: root.dots
            model: root.merged ? [] : root.entries(root.middleKinds, root.middleKind)
            onActivated: function(kind) { root.middlePicked(kind) }
        }
    }
    Item {
        objectName: "paletteBarRight"
        x: root.rightPanel ? root.rightPanel.x : 0; width: root.width - x; height: parent.height
        Rectangle { width: 1; height: parent.height; color: "#141517" }
        PaletteTabs {
            anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
            dots: root.dots
            model: root.entries([["keyframes", "Keyframes"], ["scopes", "Scopes"]], root.rightKind)
            onActivated: function(kind) { root.rightPicked(kind) }
        }
    }
}
