import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// Search field, categories at the left, cards at the right (the Effects panel, the types in
// the Transition tab). `items`: [{ type, name, ... }]; `card`: a BrowserCard for one of them,
// which finds it as `modelData`.
ColumnLayout {
    id: root

    property string kind: ""                // begins the object names: "effect", "transition"
    property string what: kind + "s"        // for the texts
    property var items: []
    property var sections: []               // the categories
    property var sectionOf: function(item) { return "" }
    property Component card: null
    property string settingsKey: ""         // the favourites in the app's settings: types, with commas

    property string category: "All"
    readonly property bool searching: searchField.text.trim() !== ""
    readonly property var shownSections: {              // [{ name, items }]
        var q = searchField.text.trim().toLowerCase()
        if (q === "" && category === "Favourites")
            return [{ name: category, items: items.filter(function(i) { return isFavourite(i.type) }) }]
        return sections.filter(function(s) { return q !== "" || category === "All" || category === s }).map(function(s) {
            return { name: s, items: items.filter(function(i) { return sectionOf(i) === s && i.name.toLowerCase().indexOf(q) !== -1 }) }
        }).filter(function(s) { return s.items.length > 0 })
    }

    // A search looks in all categories; choosing a category ends it.
    function showCategory(name) {
        searchField.clear()
        category = name
        flick.contentY = 0
    }

    property var favourites: Backend.getSetting(settingsKey, "").split(",").filter(function(t) { return t !== "" })
    function isFavourite(type) { return favourites.indexOf(type) !== -1 }
    function toggleFavourite(type) {
        var list = isFavourite(type) ? favourites.filter(function(t) { return t !== type }) : favourites.concat([type])
        Backend.setSetting(settingsKey, list.join(","))
        favourites = list
    }

    // Scrolls to the card of a type, if it is among those shown.
    function reveal(type) {
        for (var s = 0; s < sectionList.count; s++) {
            var list = sectionList.itemAt(s).cardList
            for (var i = 0; i < list.count; i++) {
                var c = list.itemAt(i)
                if (sectionList.itemAt(s).modelData.items[i].type !== type) continue
                var y = c.mapToItem(cards, 0, 0).y
                if (y < flick.contentY || y + c.height > flick.contentY + flick.height)
                    flick.contentY = Math.max(0, Math.min(flick.contentHeight - flick.height, y - (flick.height - c.height) / 2))
                return
            }
        }
    }

    spacing: 5

    TextField {
        id: searchField
        objectName: root.kind + "Search"
        Layout.fillWidth: true
        Layout.preferredHeight: 28
        placeholderText: "Search " + root.what + "..."
        color: "white"
        font.pixelSize: 12
        onTextChanged: flick.contentY = 0
        // Enter / Esc end typing (the filter text stays).
        onAccepted: Backend.shortcuts.releaseTextFocus()
        Keys.onEscapePressed: Backend.shortcuts.releaseTextFocus()
        background: Rectangle {
            color: "#2d2d2d"
            border.color: "#1d1d1d"
            radius: 3
        }
    }

    RowLayout {
        Layout.fillWidth: true
        Layout.fillHeight: true
        spacing: 5

        Column {
            Layout.preferredWidth: 76
            Layout.fillHeight: true

            Repeater {
                model: ["All"].concat(root.sections, ["Favourites"])
                delegate: Rectangle {
                    id: categoryRow
                    required property string modelData
                    readonly property bool current: modelData === (root.searching ? "All" : root.category)
                    objectName: root.kind + "Category_" + modelData
                    width: 76; height: 26
                    radius: 3
                    color: current ? "#4a4f55" : categoryArea.containsMouse ? "#3a3a3a" : "transparent"
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        x: 6
                        text: categoryRow.modelData
                        color: categoryRow.current ? "white" : "#b0b0b0"
                        font.pixelSize: 11
                    }
                    MouseArea {
                        id: categoryArea
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: root.showCategory(categoryRow.modelData)
                    }
                }
            }
        }

        Rectangle {
            Layout.preferredWidth: 1
            Layout.fillHeight: true
            color: "#1d1d1d"
        }

        Flickable {
            id: flick
            objectName: root.kind + "List"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentHeight: cards.height
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { }

            readonly property real room: width - 9          // (the scroll bar)
            readonly property int columns: Math.max(1, Math.floor((room + 4) / 88))
            readonly property real cardWidth: Math.floor((room - (columns - 1) * 4) / columns)

            ScrollWheel {
                id: listWheel
                acceptedModifiers: Qt.NoModifier
                onWheel: function(event) {
                    flick.contentY = Math.max(0, Math.min(flick.contentHeight - flick.height, flick.contentY - listWheel.amount(event) / 2))
                }
            }

            Column {
                id: cards
                spacing: 8

                Repeater {
                    id: sectionList
                    model: root.shownSections
                    delegate: Column {
                        id: section
                        required property var modelData
                        property alias cardList: cardList
                        spacing: 4

                        Text {
                            visible: root.searching || root.category === "All"
                            text: section.modelData.name
                            color: "#cccccc"
                            font.pixelSize: 12
                            font.bold: true
                        }
                        Grid {
                            columns: flick.columns
                            spacing: 4
                            Repeater {
                                id: cardList
                                model: section.modelData.items
                                delegate: root.card
                            }
                        }
                    }
                }
                Text {
                    objectName: root.kind + "sEmpty"
                    visible: root.shownSections.every(function(s) { return s.items.length === 0 })
                    width: flick.room
                    wrapMode: Text.Wrap
                    text: root.searching ? "Nothing has this name." : "Click the star on a card to keep it here."
                    color: "#999999"
                    font.pixelSize: 11
                }
            }
        }
    }
    readonly property real cardWidth: flick.cardWidth
}
