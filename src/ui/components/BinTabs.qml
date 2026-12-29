import QtQuick
import QtQuick.Controls
import VideoEditor 1.0

// The tabs of a Project Bin (Files | Virtual | Timelines, and with a timeline
// beside it Generators, which is no part of the bin's model) and what its
// TreeView needs from them: the model of the shown tab, the saved expanded
// folders (Backend.expandedItemIds(view)) and the scroll position per tab.
TabBar {
    id: tabs
    property string view: "editing"         // whose saved folders: "editing" | "logging"
    property var tree: null
    readonly property alias binModel: shownModel     // the tab, as BinFilter.qml leaves it
    readonly property bool filtering: shownModel.filtering
    property var filter: null               // BinFilter
    property bool generators: false         // set once
    readonly property var sections: ["files", "virtual", "timelines", "generators"]
    readonly property string section: sections[currentIndex]
    property var scrollOf: ({ files: 0, virtual: 0, timelines: 0 })

    BinSectionModel { id: sectionModel; bin: Backend.projectBinModel }
    BinFilterModel { id: shownModel; tab: sectionModel }
    // what was filtered: from the top, all folders open; back: as it was
    onFilteringChanged: { if (filtering && tree) scrollOf[section] = tree.contentY; restore.scroll = true }
    onSectionChanged: {
        if (section === "generators") return      // the tree is hidden and stays as it is
        if (tree && !filtering) scrollOf[sectionModel.section] = tree.contentY
        sectionModel.section = section
        restore.scroll = true
    }

    // Brings up the tab the item is in.
    function showItem(itemId) {
        var i = sections.indexOf(Backend.projectBinModel.sectionOf(itemId))
        if (i >= 0) currentIndex = i
        if (filtering && filter && !shownModel.indexFromItemId(itemId).valid) filter.clear()
    }
    function holdsItem(itemId) { return Backend.projectBinModel.sectionOf(itemId) === section && (!filtering || shownModel.indexFromItemId(itemId).valid) }

    // Opens the saved folders the tree shows closed. Again after a new layout:
    // the view knows the rows of a just opened folder only then.
    function expandSaved() {
        if (!tree || !tree.visible || tree.height <= 0) return
        var saved = Backend.expandedItemIds(view), missed = false
        function walk(parent) {
            for (var r = 0; r < shownModel.rowCount(parent); r++) {
                var idx = shownModel.index(r, 0, parent)
                if (!shownModel.hasChildren(idx)
                        || !filtering && saved.indexOf(shownModel.data(idx, ProjectBinModel.IdRole)) < 0) continue
                var row = tree.rowAtIndex(idx)
                if (row < 0) continue
                if (!tree.isExpanded(row)) {
                    if (row >= tree.rows) { missed = true; continue }
                    tree.expand(row)
                    missed = true
                } else walk(idx)
            }
        }
        walk(shownModel.index(-1, 0))
        if (missed && ++restore.tries < 100) {
            tree.forceLayout()
            restore.restart()
        } else if (restore.scroll) {
            restore.scroll = false
            tree.contentY = Math.max(0, Math.min(filtering ? 0 : scrollOf[section], tree.contentHeight - tree.height))
        }
    }
    function restoreSoon() { restore.tries = 0; restore.restart() }
    readonly property bool restoring: restore.running

    Timer {
        id: restore
        property int tries: 0
        property bool scroll: false
        interval: 10
        onTriggered: tabs.expandSaved()
    }
    Connections {
        target: shownModel
        function onModelReset() { tabs.restoreSoon() }
        function onRowsInserted() { tabs.restoreSoon() }
    }
    // (made where it is wanted, not removed where it is not: a page that is still being
    // loaded is dropped by Qt 6.4 when an object of it is deleted)
    Component.onCompleted: { if (generators) addItem(generatorsTab.createObject(tabs)); restoreSoon() }

    background: Rectangle { color: "#1a1c1f" }
    component BinTab : TabButton {
        id: tb
        implicitHeight: 26
        focusPolicy: Qt.NoFocus
        contentItem: Text {
            text: tb.text
            font.pixelSize: 12
            font.bold: tb.checked
            color: tb.checked ? "white" : "#8a8f96"
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
        background: Rectangle {
            color: tb.checked ? palette.window : "#1a1c1f"
            Rectangle { width: parent.width; height: 2; color: "#4a9eff"; visible: tb.checked }
        }
    }
    BinTab { objectName: "binTabFiles"; text: "Files" }
    BinTab { objectName: "binTabVirtual"; text: "Virtual" }
    BinTab { objectName: "binTabTimelines"; text: "Timelines" }
    Component { id: generatorsTab; BinTab { objectName: "binTabGenerators"; text: "Generators" } }
}
