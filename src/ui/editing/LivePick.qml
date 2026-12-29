import QtQuick
import QtQuick.Controls

// A list to choose from that shows each entry at once: the one under the arrow
// keys or the mouse is previewed, Enter or a click takes it, Esc leaves it as it was.
Button {
    id: root
    property var entries: []                // texts
    property var all: []                    // more of them, behind a switch (allText)
    property string allText: ""
    property bool showAll: false
    readonly property var listed: showAll ? all : entries
    property string current: ""
    property bool searchable: false
    property bool asFonts: false            // a sample beside each name, in that font
    signal previewed(string entry)
    signal picked(string entry)
    signal cancelled()

    implicitHeight: 26
    focusPolicy: Qt.NoFocus
    onClicked: popup.opened ? popup.close() : popup.open()
    contentItem: Text {
        text: root.current
        color: "white"; font.pixelSize: 12
        leftPadding: 4; rightPadding: 14
        elide: Text.ElideRight
        verticalAlignment: Text.AlignVCenter
        Text { anchors { right: parent.right; verticalCenter: parent.verticalCenter } text: "\u25be"; color: "#9aa0a6"; font.pixelSize: 11 }
    }
    background: Rectangle { color: root.hovered || popup.opened ? "#33373b" : "#26292c"; border.color: "#3a3a3a"; radius: 2 }

    Popup {
        id: popup
        objectName: root.objectName + "Popup"
        y: root.height + 2
        margins: 8
        width: Math.max(root.width, root.asFonts ? 380 : 160)
        height: Math.min(420, list.contentHeight + (root.searchable ? 34 : 0) + (moreBox.visible ? 28 : 0) + 12)
        padding: 5
        property bool taken: false
        property string shown: ""           // the entry that is previewed now
        property point mouseAt: Qt.point(-1, -1)
        readonly property var entries: {
            var q = search.text.trim().toLowerCase()
            return q === "" ? root.listed : root.listed.filter(function(e) { return e.toLowerCase().indexOf(q) >= 0 })
        }
        function preview(i) {
            if (i < 0 || i >= entries.length) return
            list.currentIndex = i
            if (entries[i] === shown) return
            shown = entries[i]
            root.previewed(shown)
        }
        function step(n) {
            if (entries.length === 0) return
            preview(Math.max(0, Math.min(entries.length - 1, list.currentIndex + n)))
            list.positionViewAtIndex(list.currentIndex, ListView.Contain)
        }
        function take(i) {
            if (i < 0 || i >= entries.length) return
            taken = true
            var e = entries[i]
            close()
            root.picked(e)
        }
        function mine(e) { return [Qt.Key_Up, Qt.Key_Down, Qt.Key_PageUp, Qt.Key_PageDown, Qt.Key_Return, Qt.Key_Enter, Qt.Key_Escape].indexOf(e.key) >= 0 }
        function key(e) {
            if (!mine(e)) return
            e.accepted = true
            if (e.key === Qt.Key_Up) step(-1)
            else if (e.key === Qt.Key_Down) step(1)
            else if (e.key === Qt.Key_PageUp) step(-10)
            else if (e.key === Qt.Key_PageDown) step(10)
            else if (e.key === Qt.Key_Escape) close()
            else take(list.currentIndex)
        }
        onAboutToShow: {
            taken = false
            search.text = ""
            shown = root.current
            mouseAt = Qt.point(-1, -1)
            list.currentIndex = root.listed.indexOf(root.current)
        }
        onOpened: {
            list.positionViewAtIndex(Math.max(0, list.currentIndex), ListView.Center)
            if (root.searchable) search.forceActiveFocus()
            else list.forceActiveFocus()
        }
        onClosed: if (!taken && shown !== root.current) root.cancelled()
        background: Rectangle { color: "#1e2124"; border.color: "#4a4f55" }
        contentItem: Item {
            TextField {
                id: search
                objectName: root.objectName + "Search"
                visible: root.searchable
                width: parent.width; height: 28
                font.pixelSize: 12
                placeholderText: "Search"
                onTextEdited: list.currentIndex = popup.entries.indexOf(popup.shown)
                Keys.onShortcutOverride: function(e) { e.accepted = popup.mine(e) }
                Keys.onPressed: function(e) { popup.key(e) }
            }
            CheckBox {
                id: moreBox
                objectName: root.objectName + "All"
                visible: root.all.length > root.entries.length
                anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
                height: 24
                focusPolicy: Qt.NoFocus
                font.pixelSize: 11
                text: root.allText
                checked: root.showAll
                onToggled: { root.showAll = checked; list.currentIndex = popup.entries.indexOf(popup.shown) }
            }
            ListView {
                id: list
                objectName: root.objectName + "List"
                anchors { fill: parent; topMargin: root.searchable ? 34 : 0; bottomMargin: moreBox.visible ? 28 : 0 }
                clip: true
                model: popup.entries
                boundsBehavior: Flickable.StopAtBounds
                highlightMoveDuration: 0
                Keys.onShortcutOverride: function(e) { e.accepted = popup.mine(e) }
                Keys.onPressed: function(e) { popup.key(e) }
                ScrollBar.vertical: ScrollBar { policy: list.contentHeight > list.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff }
                delegate: Rectangle {
                    id: row
                    required property int index
                    required property string modelData
                    width: list.width - 14; height: root.asFonts ? 30 : 24
                    color: row.index === list.currentIndex ? "#2f4a68" : "transparent"
                    Text {
                        id: name
                        anchors { left: parent.left; leftMargin: 6; verticalCenter: parent.verticalCenter }
                        width: root.asFonts ? parent.width * 0.55 : parent.width - 12
                        text: row.modelData
                        color: row.modelData === root.current ? "#4a9eff" : "white"; font.pixelSize: 12
                        elide: Text.ElideRight
                    }
                    Text {
                        visible: root.asFonts
                        anchors { left: name.right; leftMargin: 8; right: parent.right; verticalCenter: parent.verticalCenter }
                        text: "AaBb \u00c1\u0151 123"
                        color: "#c8ccd0"; font.pixelSize: 16
                        font.family: root.asFonts ? row.modelData : ""
                        elide: Text.ElideRight
                        height: parent.height; verticalAlignment: Text.AlignVCenter; clip: true
                    }
                    MouseArea {
                        anchors.fill: parent
                        hoverEnabled: true
                        // (only when the mouse itself moved: not when the list scrolled under it)
                        onPositionChanged: function(m) {
                            var p = mapToGlobal(m.x, m.y), was = popup.mouseAt
                            popup.mouseAt = p
                            if (was.x >= 0 && (was.x !== p.x || was.y !== p.y)) popup.preview(row.index)
                        }
                        onClicked: popup.take(row.index)
                    }
                }
            }
        }
    }
}
