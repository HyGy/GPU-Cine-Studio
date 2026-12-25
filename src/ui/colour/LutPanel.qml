import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// LUT palette: the LUT of the selected node (a corrector's params.lut /
// lutIntensity, which runs after the node's corrections, or an old 3D LUT
// node's lut-file / intensity): which one, how strong, another one, none.
Item {
    id: root
    property var ctl: null              // the NodeInspector: values, gestures, undo steps
    signal browse()

    readonly property bool corrector: !!ctl && ctl.nodeType === "corrector"
    readonly property string strength: corrector ? "lutIntensity" : "intensity"
    readonly property string file: !ctl ? "" : (ctl.rev, ctl.strVal(corrector ? "lut" : "lut-file", ""))
    readonly property var entry: Luts.luts.filter(function(l) { return l.file === root.file })[0] || ({})      // {} = not one of the project's
    function change(v, name) { var p = {}; p[strength] = v; ctl.commitParams(p, name) }

    ColumnLayout {
        anchors { fill: parent; margins: 8 }
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            Rectangle {
                objectName: "lutPicture"
                visible: root.file !== "" && !!root.entry.picture && !root.entry.missing
                Layout.preferredWidth: 128; Layout.preferredHeight: 72
                color: "#101113"
                border.color: "#383b40"
                Image {
                    anchors { fill: parent; margins: 1 }
                    source: parent.visible ? root.entry.picture : ""
                    asynchronous: true
                    fillMode: Image.PreserveAspectFit
                }
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 3
                Text {
                    objectName: "nodeLutText"
                    Layout.fillWidth: true
                    text: root.file === "" ? "No LUT on this node" : root.entry.name || root.file.split("/").pop()
                    color: root.file === "" ? "#888888" : "#e8eaed"
                    font.pixelSize: 13
                    elide: Text.ElideMiddle
                }
                Text {
                    Layout.fillWidth: true
                    visible: text !== ""
                    text: root.file === "" ? "Choose a file, or drag a LUT from the Gallery onto the node."
                          : root.entry.missing ? "The file is missing." : root.entry.credit || ""
                    color: root.entry.missing ? "#f0c070" : "#9aa0a6"
                    font.pixelSize: 11
                    wrapMode: Text.WordWrap
                }
            }
        }
        ColourSlider {
            objectName: "slider_" + root.strength
            Layout.fillWidth: true
            Layout.maximumWidth: 360
            visible: root.file !== ""
            label: "Intensity"
            from: 0; to: 1; defaultValue: 1
            value: root.ctl ? (root.ctl.rev, root.ctl.val(root.strength, 1)) : 1
            onGestureStarted: root.ctl.gestureBegin()
            onMoved: function(v) { root.ctl.liveParam(root.strength, v) }
            onGestureFinished: root.ctl.gestureEnd("Adjust LUT intensity")
            onTyped: function(v) { root.change(v, "Set LUT intensity") }
            onResetRequested: root.change(1.0, "Reset LUT intensity")
        }
        RowLayout {
            spacing: 6
            Button { objectName: "lutFileButton"; text: root.file === "" ? "Choose..." : "Change..."; implicitHeight: 24; font.pixelSize: 11; onClicked: root.browse() }
            Button {
                objectName: "lutRemoveButton"
                visible: root.corrector && root.file !== ""
                text: "Remove"; implicitHeight: 24; font.pixelSize: 11
                onClicked: root.ctl.ops.setNodeLut(root.ctl.nodeId, "")
            }
        }
        Item { Layout.fillHeight: true }
    }
}
