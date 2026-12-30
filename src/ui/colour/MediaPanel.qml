import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "GradeGraph.js" as GG

// The settings of a Media node: which picture, how it fits the frame, where it is.
Item {
    id: root
    property var ctl: null              // the NodeInspector: values, gestures, undo steps
    signal browse()

    readonly property string file: !ctl ? "" : (ctl.rev, ctl.strVal("location", ""))
    readonly property string url: file === "" ? "" : "file://" + encodeURI(file).replace(/#/g, "%23").replace(/\?/g, "%3F")

    GridLayout {
        anchors { fill: parent; margins: 8 }
        columns: width > 520 ? 2 : 1            // side by side: the palette is often low
        columnSpacing: 20
        rowSpacing: 8

      ColumnLayout {
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        Layout.alignment: Qt.AlignTop
        spacing: 8
        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            Rectangle {
                Layout.preferredWidth: 112; Layout.preferredHeight: 63
                color: "#101113"
                border.color: "#383b40"
                Image {
                    id: picture
                    objectName: "mediaPicture"
                    anchors { fill: parent; margins: 1 }
                    source: root.visible && root.file.startsWith("/") ? root.url : ""
                    sourceSize: Qt.size(224, 224)
                    asynchronous: true
                    autoTransform: true
                    fillMode: Image.PreserveAspectFit
                }
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4
                Text {
                    objectName: "mediaFileText"
                    Layout.fillWidth: true
                    text: root.file === "" ? "No picture chosen" : root.file.split("/").pop()
                    color: root.file === "" ? "#888888" : "#e8eaed"
                    font.pixelSize: 13
                    elide: Text.ElideMiddle
                }
                Text {
                    objectName: "mediaMissingText"
                    Layout.fillWidth: true
                    visible: picture.status === Image.Error
                    text: "The picture cannot be read."
                    color: "#f0c070"
                    font.pixelSize: 11
                }
                Button { objectName: "mediaFileButton"; text: root.file === "" ? "Choose..." : "Change..."; implicitHeight: 24; font.pixelSize: 11; onClicked: root.browse() }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Text { text: "Size"; color: "#cccccc"; font.pixelSize: 11; Layout.preferredWidth: 60 }
            ComboBox {
                objectName: "mediaFitCombo"
                Layout.preferredWidth: 180
                implicitHeight: 26
                model: ["Fit in the frame", "Fill the frame", "Stretch"]
                readonly property var values: ["fit", "fill", "stretch"]
                currentIndex: Math.max(0, values.indexOf(root.ctl ? (root.ctl.rev, root.ctl.strVal("fit", "fit")) : "fit"))
                onActivated: root.ctl.commitParams({ fit: values[currentIndex] }, "Set picture size")
            }
        }
      }
      ColumnLayout {
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        Layout.alignment: Qt.AlignTop
        spacing: 6
        Repeater {
            model: GG.MEDIA_PARAMS
            delegate: ColourSlider {
                required property var modelData             // [param, label, from, to, default]
                function commit(v, verb) { var p = {}; p[modelData[0]] = v; root.ctl.commitParams(p, verb + " picture " + modelData[1].toLowerCase()) }
                objectName: "slider_media_" + modelData[0]
                Layout.fillWidth: true
                Layout.maximumWidth: 360
                label: modelData[1]
                from: modelData[2]; to: modelData[3]; defaultValue: modelData[4]
                value: root.ctl ? (root.ctl.rev, root.ctl.val(modelData[0], modelData[4])) : modelData[4]
                onGestureStarted: root.ctl.gestureBegin()
                onMoved: function(v) { root.ctl.liveParam(modelData[0], v) }
                onGestureFinished: root.ctl.gestureEnd("Adjust picture " + modelData[1].toLowerCase())
                onTyped: function(v) { commit(v, "Set") }
                onResetRequested: commit(modelData[4], "Reset")
            }
        }
      }
      Item { Layout.fillHeight: true; Layout.columnSpan: parent.columns }
    }
}
