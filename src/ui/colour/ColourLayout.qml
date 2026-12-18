import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// The Colour tab (EditingWorkspace layoutMode "colour"). The regular
// TimelinePanel is NOT shown here - it is parked in a hidden slot; the tab
// only navigates (mini-timeline + thumbnail strip) and grades (node editor +
// inspector). Layout:
//   top:    program monitor (reparented into monitorSlot) | scopes (M4)
//   middle: mini-timeline + thumbnail strip
//   bottom: node editor | node inspector
Item {
    id: root

    property var timelinePanel: null
    property var timelineEngine: null
    property var formatTimecode: null
    property bool active: false
    property alias monitorSlot: monitorSlot
    property alias clipList: clipList
    property alias nodeEditor: nodeEditor
    property alias nodeInspector: nodeInspector
    property alias thumbnailStrip: thumbnailStrip
    property alias miniTimeline: miniTimeline
    property alias gradeOps: ops

    readonly property string clipId: timelinePanel ? timelinePanel.selectedClipId : ""
    readonly property string clipName: {
        if (!timelinePanel || clipId === "") return ""
        var row = timelinePanel.findClipRowById(clipId)
        return row < 0 ? "" : timelinePanel.clipsModel.get(row).itemName
    }

    // The thumbnailer's disk cache lives in the project's cache folder.
    Binding {
        target: ClipThumbs
        property: "cacheDir"
        value: Backend.cacheManager.cacheDir ? Backend.cacheManager.cacheDir + "/thumbs" : ""
    }

    GradeOps {
        id: ops
        timelinePanel: root.timelinePanel
        clipId: root.clipId
    }

    ColourClipList {
        id: clipList
        timelinePanel: root.timelinePanel
        timelineEngine: root.timelineEngine
        active: root.active
    }

    SplitView {
        anchors.fill: parent
        orientation: Qt.Vertical

        SplitView {
            SplitView.minimumHeight: 200
            SplitView.fillHeight: true      // the monitor takes what the rows below leave
            orientation: Qt.Horizontal

            Item {
                id: monitorSlot
                objectName: "colourMonitorSlot"
                SplitView.minimumWidth: 400
                SplitView.fillWidth: true
            }
            Rectangle {
                id: scopesPlaceholder
                objectName: "scopesPlaceholder"
                SplitView.minimumWidth: 200
                SplitView.preferredWidth: 420
                color: "#15171a"
                border.color: "#1d1d1d"
                Text {
                    anchors.centerIn: parent
                    text: "Scopes"
                    color: "#555a61"
                    font.pixelSize: 16
                }
            }
        }

        // clip chooser: mini-timeline over the thumbnail strip (fixed height)
        Rectangle {
            id: chooser
            SplitView.minimumHeight: miniTimeline.height + thumbnailStrip.implicitHeight
            SplitView.maximumHeight: SplitView.minimumHeight
            SplitView.preferredHeight: SplitView.minimumHeight
            color: "#202326"
            ColumnLayout {
                anchors.fill: parent
                spacing: 0
                MiniTimeline {
                    id: miniTimeline
                    objectName: "miniTimeline"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 44
                    height: 44
                    clipList: clipList
                    timelineEngine: root.timelineEngine
                    timelinePanel: root.timelinePanel
                }
                ThumbnailStrip {
                    id: thumbnailStrip
                    objectName: "thumbnailStripFrame"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clipList: clipList
                    timelinePanel: root.timelinePanel
                    timelineEngine: root.timelineEngine
                    formatTimecode: root.formatTimecode
                }
            }
        }

        SplitView {
            SplitView.minimumHeight: 290
            SplitView.preferredHeight: 300
            orientation: Qt.Horizontal

            NodeEditor {
                id: nodeEditor
                objectName: "nodeEditor"
                SplitView.minimumWidth: 300
                SplitView.fillWidth: true
                timelinePanel: root.timelinePanel
                ops: ops
                clipId: root.clipId
                clipName: root.clipName
            }
            NodeInspector {
                id: nodeInspector
                objectName: "nodeInspector"
                SplitView.minimumWidth: 420
                SplitView.preferredWidth: 640
                timelinePanel: root.timelinePanel
                timelineEngine: root.timelineEngine
                ops: ops
                clipId: root.clipId
                nodeId: nodeEditor.selectedNodeId
            }
        }
    }
}
