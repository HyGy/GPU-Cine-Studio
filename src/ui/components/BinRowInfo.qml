import QtQuick
import QtQuick.Controls

// The small line under a bin row's name: its length; for a timeline of another
// project (clipRef.linked) that project's name with the chain mark, and its state.
Text {
    id: line
    property var clipRef: ({})
    property string duration: ""
    property string span: ""                // of a timeline clip: from where to where in its file
    readonly property bool linkRow: !!clipRef && clipRef.linked !== undefined
    readonly property bool missing: linkRow && clipRef.problem !== ""

    text: !linkRow ? (span !== "" ? span : duration)
          : clipRef.linked + " \u00b7 " + (missing ? "missing" : clipRef.newer ? "new version not loaded" : duration)
    leftPadding: linkRow ? 14 : 0
    color: missing || (linkRow && clipRef.newer) ? "#ffcc66" : "#aaaaaa"
    font.pixelSize: 10
    elide: Text.ElideRight

    Button {        // an Image cannot be coloured
        objectName: "linkMark"
        visible: line.linkRow
        enabled: false
        opacity: 1
        padding: 0
        anchors.verticalCenter: parent.verticalCenter
        width: 11
        height: 11
        background: Item {}
        display: AbstractButton.IconOnly
        icon.source: "qrc:/icons/link.svg"
        icon.color: "#4a9eff"
        icon.width: 11
        icon.height: 11
    }
}
