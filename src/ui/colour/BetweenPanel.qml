import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The settings of a Track Between node: which tracks go between the picture and the part of it that
// is cut out, and what that part is (chosen in the Object Mask, Window and Qualifier palettes).
Item {
    id: root
    property var ctl: null              // the NodeInspector: values, undo steps
    property var store: null            // ColourStaticStore: the node's selection
    property var timelinePanel: null
    signal paletteRequested(string kind)

    function number(id) { return parseInt(String(id).substring(1)) || 0 }
    readonly property string own: {
        if (!timelinePanel || !ctl || !visible) return ""
        timelinePanel.effectsRevision; timelinePanel.trackGeometryRevision
        var row = timelinePanel.findClipRowById(ctl.clipId)
        return row < 0 ? "" : timelinePanel.clipsModel.get(row).trackId
    }
    // the video tracks above the clip, the lowest first
    readonly property var above: own === "" ? [] : (timelinePanel.trackGeometryRevision, timelinePanel.videoTracksAbove(own))
    // the last track in between: the chosen one, else the first above the clip (as TrackBetween::overTrack())
    readonly property int over: Math.max(number(own) + 1, !ctl ? 0 : (ctl.rev, number(ctl.strVal("over", ""))))
    readonly property var between: above.filter(function(t) { return number(t.trackId) <= over })
    readonly property var parts: {
        if (!store || !ctl || !visible) return []
        store.revision
        var c = ctl.clipId, n = ctl.nodeId, out = []
        if (store.objectMask(c, n) !== null) out.push("object mask")
        if (store.windowsActive(c, n)) out.push("window")
        if (store.qualifierActive(c, n)) out.push("qualifier")
        return out
    }

    component Label: Text { color: "#cccccc"; font.pixelSize: 12; Layout.preferredWidth: 130 }
    component Note: Text { font.pixelSize: 11; color: "#9aa0a6"; wrapMode: Text.WordWrap; Layout.fillWidth: true }

    ColumnLayout {
        anchors { left: parent.left; right: parent.right; top: parent.top; margins: 10 }
        spacing: 10
        Note { text: "A part of this clip in front of a title or a clip on the tracks above. The picture itself does not change." }
        RowLayout {
            spacing: 10
            Label { text: "Goes in between" }
            ComboBox {
                id: box
                objectName: "betweenTrack"
                Layout.preferredWidth: 220
                implicitHeight: 26
                font.pixelSize: 12
                enabled: root.above.length > 0
                readonly property int chosen: root.above.findIndex(function(t) { return root.number(t.trackId) === root.over })
                model: root.above.map(function(t) { return t.trackId + (t.name ? "  " + t.name : "") })
                currentIndex: chosen
                displayText: chosen >= 0 ? currentText : "V" + root.over + " (no such track)"
                onActivated: function(i) {
                    root.ctl.commitParams({ over: root.above[i].trackId }, "Change the track in between")
                    currentIndex = Qt.binding(function() { return box.chosen })
                }
            }
        }
        Note {
            objectName: "betweenTracksText"
            color: root.between.length ? "#9aa0a6" : "#e8b04a"
            text: !root.above.length ? "There is no video track above this clip (" + root.own + ") yet. Put the title on one."
                  : !root.between.length ? "Nothing goes in between: the tracks above come after V" + root.over + "."
                  : root.between.length === 1 ? "What is on " + root.between[0].trackId + " goes behind the part you choose here."
                  : "What is on " + root.between.map(function(t) { return t.trackId }).join(", ") + " goes behind the part you choose here."
        }
        RowLayout {
            spacing: 10
            Label { text: "Stays in front" }
            Repeater {
                model: [["mask", "Object Mask", "object mask"], ["window", "Window", "window"], ["qualifier", "Qualifier", "qualifier"]]
                Button {
                    required property var modelData
                    objectName: "between_" + modelData[0]
                    text: modelData[1]
                    implicitHeight: 26
                    font.pixelSize: 12
                    highlighted: root.parts.indexOf(modelData[2]) >= 0
                    onClicked: root.paletteRequested(modelData[0])
                }
            }
        }
        Note {
            objectName: "betweenPartText"
            color: root.parts.length ? "#9aa0a6" : "#e8b04a"
            text: root.parts.length ? "Chosen with: " + root.parts.join(", ") + "."
                  : "Nothing is chosen yet, so the tracks above cover the whole picture. Choose a tracked object, draw a window or pick a colour."
        }
    }
}
