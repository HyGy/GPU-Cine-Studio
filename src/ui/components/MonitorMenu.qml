import QtQuick
import QtQuick.Controls

// Right click on a clip monitor's picture or file name: its row in the Project Bin.
Menu {
    id: menu
    property var parts: null                // ClipParts
    property string selected: ""            // the bin's selected row: no way to where it already is
    signal showRequested(string itemId)
    MenuItem {
        objectName: "monitorShowInBin"
        text: "Show in Project Bin"
        enabled: !!menu.parts && menu.parts.itemId !== "" && menu.selected !== menu.parts.itemId
        onTriggered: menu.showRequested(menu.parts.itemId)
    }
    MenuItem {
        objectName: "monitorShowInVirtual"
        readonly property string row: menu.parts ? menu.parts.virtualRow() : ""
        text: "Show in Virtual"
        enabled: row !== "" && menu.selected !== row
        onTriggered: menu.showRequested(row)
    }
}
