import QtQuick
import "../components"

// One type in the Transition tab. Its picture plays the transition between two drawn pictures:
// the pointer's place on the card is how far it is, and it stands in the middle at rest. The
// wipes have their real masks (scripts/make-transition-pictures.py). A click chooses the type.
BrowserCard {
    id: card

    signal chosen()
    readonly property bool dissolve: type === "crossfade"
    readonly property real progress: area.containsMouse ? Math.max(0, Math.min(1, (area.mouseX - 2) / (width - 5))) : 0.5

    pointed: area.containsMouse
    picture: [
        Image { id: fromPicture; visible: false; source: "qrc:/images/transitions/from.png" },
        Image { id: toPicture; visible: false; source: "qrc:/images/transitions/to.png" },
        Image { id: maskPicture; visible: false; source: "qrc:/images/transitions/" + (card.dissolve ? "bar-wipe-lr" : card.type) + ".png" },
        ShaderEffect {
            objectName: "transitionPicture_" + card.type
            anchors.fill: parent
            property var from: fromPicture
            property var to: toPicture
            property var mask: maskPicture
            property real progress: card.progress
            property real dissolve: card.dissolve ? 1 : 0
            fragmentShader: "qrc:/shaders/transition.frag.qsb"
        }
    ]

    MouseArea {
        id: area
        anchors.fill: parent
        hoverEnabled: true
        onClicked: card.chosen()
    }
}
