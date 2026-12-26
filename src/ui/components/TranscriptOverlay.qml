import QtQuick

// What is said now, over a monitor's picture (this item = the picture). Only to
// read along: it is not part of the picture, stills and renders do not have it.
Item {
    id: root
    property var look: null                 // TranscriptStore.look
    property string text: ""
    visible: text !== "" && !!look && width > 0
    clip: true

    Rectangle {
        id: box
        readonly property real pad: Math.round(body.font.pixelSize * 0.3)
        width: Math.min(root.width, body.contentWidth + 2.4 * pad)
        height: body.contentHeight + pad
        anchors.horizontalCenter: parent.horizontalCenter
        readonly property real gap: root.look ? root.height * root.look.distance / 100 : 0
        y: !root.look ? 0 : Math.round(root.look.place === "top" ? gap : root.look.place === "middle" ? (root.height - height) / 2 : root.height - height - gap)
        radius: 3
        color: Qt.rgba(0, 0, 0, root.look ? root.look.background / 100 : 0)
        Text {
            id: body
            objectName: "transcriptOverlayText"
            anchors.centerIn: parent
            width: root.width * 0.9
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: root.text
            color: root.look ? root.look.colour : "white"
            style: Text.Outline
            styleColor: "#c0000000"
            font.family: root.look && root.look.font !== "" ? root.look.font : Qt.application.font.family
            font.bold: !!root.look && root.look.bold
            font.pixelSize: Math.max(6, Math.round(root.height * (root.look ? root.look.size : 5) / 100))
        }
    }
}
