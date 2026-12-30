import QtQuick
import QtQuick.Controls

// One card of a CardBrowser: a 16:9 picture, the name, the star. What a card does (click,
// drag, "+") is in EffectCard.qml and TransitionCard.qml; they put their picture into
// `picture`, their mouse area on top, and say with `pointed` that the pointer is on it.
Item {
    id: card

    property var browser: null          // the CardBrowser
    property string type: ""
    property string name: ""
    property bool current: false        // the one in use
    property bool dimmed: false
    property bool pointed: false
    property alias picture: slot.data
    readonly property bool favourite: browser.isFavourite(type)
    readonly property bool hovered: pointed || starArea.containsMouse
    readonly property real pictureBottom: slot.y + slot.height

    objectName: browser.kind + "Card_" + type
    height: pictureBottom + 30

    Rectangle {
        anchors.fill: parent
        radius: 3
        color: card.current ? "#2b4a70" : card.hovered ? "#4a4f55" : "transparent"
        border.width: card.current ? 2 : 0
        border.color: "#5a9eff"
    }

    Item {
        anchors.fill: parent
        opacity: card.dimmed ? 0.5 : 1.0

        Item {
            id: slot
            x: 2; y: 2
            width: parent.width - 4
            height: Math.round(width * 9 / 16)
        }
        Text {
            id: nameText
            anchors { top: slot.bottom; topMargin: 1; left: slot.left; right: slot.right }
            text: card.name
            color: "white"
            font.pixelSize: 11
            lineHeight: 0.9
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
        }
    }

    ToolTip.visible: pointed && nameText.truncated
    ToolTip.text: name
    ToolTip.delay: 600

    Rectangle {
        z: 2
        x: card.width - 23; y: 5
        width: 18; height: 18
        radius: 3
        color: starArea.containsMouse ? "#5a9eff" : "#a0202020"
        visible: card.favourite || card.hovered

        Text {
            anchors.centerIn: parent
            text: card.favourite ? "★" : "☆"
            color: card.favourite ? "#ffd24a" : "white"
            font.pixelSize: 13
        }
        MouseArea {
            id: starArea
            objectName: card.browser.kind + "Star_" + card.type
            anchors.fill: parent
            hoverEnabled: true
            onClicked: card.browser.toggleFavourite(card.type)
        }
        ToolTip.visible: starArea.containsMouse
        ToolTip.text: card.favourite ? "Remove from Favourites" : "Add to Favourites"
        ToolTip.delay: 400
    }
}
