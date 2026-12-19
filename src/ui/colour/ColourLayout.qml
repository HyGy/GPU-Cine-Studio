import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// The Colour tab (EditingWorkspace layoutMode "colour"). The regular
// TimelinePanel is NOT shown here - it is parked in a hidden slot; the tab
// only navigates (mini-timeline + thumbnail strip) and grades (node editor +
// inspector). Layout:
// DaVinci Resolve's arrangement:
//   top:    program monitor (reparented into monitorSlot) | node graph editor
//   middle: thumbnail strip, the thin mini-timeline under it
//   bottom: Primaries palette | Curves palette | Scopes
// Splitter positions are remembered app-wide (Backend.setSetting "colour/...").
Item {
    id: root

    property var timelinePanel: null
    property var timelineEngine: null
    property var formatTimecode: null
    property bool active: false
    property var projectMonitor: null
    property alias monitorSlot: monitorSlot
    property alias staticStore: staticStore
    property alias windowOverlay: windowOverlay
    property alias clipList: clipList
    property alias nodeEditor: nodeEditor
    property alias nodeInspector: nodeInspector
    property alias curvesInspector: curvesInspector
    property alias thumbnailStrip: thumbnailStrip
    property alias miniTimeline: miniTimeline
    property alias gradeOps: ops
    property alias scopePanel: scopePanel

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

    // Qualifier / Window values of the UI-first round (not in the grade yet)
    ColourStaticStore { id: staticStore }

    // the selected node's windows over the monitor picture, while the Window palette is shown
    WindowOverlay {
        id: windowOverlay
        objectName: "windowOverlay"
        parent: root.projectMonitor ? root.projectMonitor.overlayLayer : root
        anchors.fill: parent
        visible: root.active && curvesInspector.paletteKind === "window" && curvesInspector.nodeType === "corrector"
        enabled: visible
        store: staticStore
        clipId: root.clipId
        nodeId: curvesInspector.nodeType === "corrector" ? nodeEditor.selectedNodeId : ""
        pic: root.projectMonitor ? root.projectMonitor.pictureRect : Qt.rect(0, 0, 0, 0)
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

    // ---- remembered splitter sizes ----
    function saved(key) { return Backend.getSetting("colour/" + key, 0) }
    function remember(key, v) { if (v > 0) Backend.setSetting("colour/" + key, Math.round(v)) }

    SplitView {
        id: vsplit
        anchors.fill: parent
        orientation: Qt.Vertical
        onResizingChanged: if (!resizing) root.remember("bottomHeight", bottomRow.height)

        // monitor | node editor
        SplitView {
            id: topRow
            SplitView.minimumHeight: 200
            SplitView.fillHeight: true      // the monitor row takes what the rows below leave
            orientation: Qt.Horizontal
            onResizingChanged: if (!resizing) root.remember("nodeEditorWidth", nodeEditor.width)

            Item {
                id: monitorSlot
                objectName: "colourMonitorSlot"
                SplitView.minimumWidth: 400
                SplitView.fillWidth: true
            }
            NodeEditor {
                id: nodeEditor
                objectName: "nodeEditor"
                SplitView.minimumWidth: 300
                SplitView.preferredWidth: root.saved("nodeEditorWidth") || Math.round(topRow.width / 3)
                timelinePanel: root.timelinePanel
                timelineEngine: root.timelineEngine
                active: root.active
                ops: ops
                clipId: root.clipId
                clipName: root.clipName
                store: staticStore
            }
        }

        // clip chooser: thumbnail strip over the thin mini-timeline (fixed height)
        Rectangle {
            id: chooser
            SplitView.minimumHeight: miniTimeline.height + thumbnailStrip.implicitHeight
            SplitView.maximumHeight: SplitView.minimumHeight
            SplitView.preferredHeight: SplitView.minimumHeight
            color: "#202326"
            ColumnLayout {
                anchors.fill: parent
                spacing: 0
                ThumbnailStrip {
                    id: thumbnailStrip
                    objectName: "thumbnailStripFrame"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clipList: clipList
                    timelinePanel: root.timelinePanel
                    timelineEngine: root.timelineEngine
                    formatTimecode: root.formatTimecode
                    gradeOps: ops
                }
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
            }
        }

        // Primaries | Curves | Scopes
        SplitView {
            id: bottomRow
            SplitView.minimumHeight: 290
            SplitView.preferredHeight: root.saved("bottomHeight") || 320
            orientation: Qt.Horizontal
            onResizingChanged: if (!resizing) {
                root.remember("primariesWidth", nodeInspector.width)
                root.remember("curvesWidth", curvesInspector.width)
            }

            NodeInspector {
                id: nodeInspector
                objectName: "nodeInspector"
                paletteKind: "primaries"
                SplitView.minimumWidth: 420
                SplitView.preferredWidth: root.saved("primariesWidth") || Math.round(bottomRow.width * 0.48)
                timelinePanel: root.timelinePanel
                timelineEngine: root.timelineEngine
                ops: ops
                clipId: root.clipId
                nodeId: nodeEditor.selectedNodeId
            }
            NodeInspector {
                id: curvesInspector
                objectName: "curvesInspector"
                // Curves / Qualifier / Window / Key, the last one shown is remembered
                paletteKind: ["curves", "qualifier", "window", "key"].indexOf(String(Backend.getSetting("colour/middlePalette", "curves"))) >= 0
                             ? String(Backend.getSetting("colour/middlePalette", "curves")) : "curves"
                store: staticStore
                SplitView.minimumWidth: 260
                SplitView.preferredWidth: root.saved("curvesWidth") || Math.round(bottomRow.width * 0.24)
                timelinePanel: root.timelinePanel
                timelineEngine: root.timelineEngine
                ops: ops
                clipId: root.clipId
                nodeId: nodeEditor.selectedNodeId
            }
            ScopePanel {
                id: scopePanel
                objectName: "scopePanel"
                SplitView.minimumWidth: 240
                SplitView.fillWidth: true
                timelineEngine: root.timelineEngine
                timelinePanel: root.timelinePanel
                active: root.active
            }
        }
    }
}
