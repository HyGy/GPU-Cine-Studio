import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import VideoEditor 1.0

Rectangle {
    id: projectBinPanel

    SplitView.minimumWidth: 200
    SplitView.preferredWidth: 300
    color: palette.window
    border.color: "#1d1d1d"
    border.width: 1

    // Properties
    property var clipVideoEngine: null
    property var clipMonitor: null          // SourceMonitor: what loads bin items
    property string editingItemId: ""
    property var workspaceRoot: null  // Reference to EditingWorkspace root

    signal itemDoubleClicked(string itemPath)
    // The user picked a bin item (click, Up/Down, Enter, double-click), also
    // when it was already the selected one - the Clip Information panel uses
    // it to switch back to describing the bin item.
    signal itemPicked()

    // Opens the folders above the item, selects it and scrolls it into view.
    function reveal(itemId) {
        var m = Backend.projectBinModel
        binTabs.showItem(itemId)
        var above = m.ancestorIds(itemId)
        for (var i = 0; i < above.length; i++) Backend.setItemExpanded("editing", above[i], true)
        binTabs.restoreSoon()
        Backend.selectedProjectBinItemId = itemId
        projectBinPanel.itemPicked()
        binRevealTimer.targetId = itemId
        binRevealTimer.tries = 0
        binRevealTimer.restart()
        projectBinTree.forceActiveFocus()       // Up / Down / Enter go on from it, as after a click
    }

    // ---- Files and folders dragged into another folder. dropFolder: the folder under
    // the mouse (the one a file's row is in; "" = the top level), null = not over one
    // that takes it.
    property var dropFolder: null
    property string dropRowId: ""          // the row that is lit
    function dropAt(itemId, area, x, y) {
        var m = Backend.projectBinModel, folder = null, row = ""
        var v = area.mapToItem(projectBinTree, x, y)
        if (m.sectionOf(itemId) === "files" && !m.isPseudoItem(itemId)
            && v.x >= 0 && v.y >= 0 && v.x < projectBinTree.width && v.y < projectBinTree.height) {
            var p = area.mapToItem(projectBinTree.contentItem, x, y)
            var over = projectBinTree.contentItem.childAt(p.x, p.y)
            if (!over || over.itemId === undefined) folder = ""
            else if (over.itemId !== itemId) {
                folder = over.itemIsFolder ? over.itemId : m.parentFolderId(over.itemId)
                if (over.itemIsFolder) row = over.itemId
            }
            // not into itself or a folder of its own, nor where it is
            if (folder !== null && (folder === itemId || m.ancestorIds(folder).indexOf(itemId) >= 0
                                    || folder === m.parentFolderId(itemId))) { folder = null; row = "" }
        }
        dropFolder = folder
        dropRowId = row
        // near the upper / lower end the list goes on
        dragScroll.step = folder === null && (v.y < 0 || v.y > projectBinTree.height) ? 0 : v.y < 24 ? -12 : v.y > projectBinTree.height - 24 ? 12 : 0
    }
    function endDrop(itemId) {
        var folder = dropFolder
        dropFolder = null; dropRowId = ""; dragScroll.step = 0
        // later: the row that is dragged goes away with it
        if (folder !== null) Qt.callLater(function() { Backend.projectBinModel.moveItems([itemId], folder) })
        return folder !== null
    }
    Timer {
        id: dragScroll
        property int step: 0
        interval: 30; repeat: true; running: step !== 0
        onTriggered: projectBinTree.contentY = Math.max(0, Math.min(Math.max(0, projectBinTree.contentHeight - projectBinTree.height), projectBinTree.contentY + step))
    }

    // A click on a timeline shows it, paused, in the Clip Monitor; not when it
    // is the first half of a double click, which opens it.
    Timer {
        id: timelineClick
        property string timelineId: ""
        interval: Qt.styleHints.mouseDoubleClickInterval
        function show(id) { timelineId = id; restart() }
        onTriggered: if (projectBinPanel.clipMonitor) projectBinPanel.clipMonitor.openTimeline(timelineId, false)
    }

    // Double-click / Enter on a media item: load it into the Clip Monitor.
    function loadIntoClipMonitor(itemType, itemPath) {
        // a "Timeline clips" row: its part of the source only
        if (projectBinPanel.clipMonitor && Backend.projectBinModel.virtualClip(Backend.selectedProjectBinItemId).clipId) {
            projectBinPanel.clipMonitor.openClip(Backend.selectedProjectBinItemId)
            return
        }
        if (!((itemType === "video" || itemType === "audio" || itemType === "image") && itemPath)) return
        // playbin (behind loadVideo(), despite the name) decodes audio-only
        // and single-image sources fine, not just video - restricting this
        // to "video" left double-click doing nothing for audio/image items.
        console.log("Loading to Clip Monitor:", itemPath)
        if (projectBinPanel.clipMonitor)
            projectBinPanel.clipMonitor.openPath(Backend.selectedProjectBinItemId, itemPath, itemType !== "image")
        projectBinPanel.itemDoubleClicked(itemPath)
    }

    // A row of the Timelines tab: that timeline comes up in the editor.
    function openTimeline(itemId) {
        var m = Backend.projectBinModel
        workspaceRoot.openTimeline(m.data(m.indexFromItemId(itemId), ProjectBinModel.ClipRefRole).timelineId)
    }

    // Enter on the selected bin item: what a double-click does for media and
    // titles; a folder toggles open/closed instead of starting a rename.
    function activateItem(itemId) {
        if (!itemId) return
        itemPicked()
        var m = Backend.projectBinModel
        var idx = m.indexFromItemId(itemId)
        if (!idx.valid) return
        if (m.data(idx, ProjectBinModel.IsFolderRole)) {
            var row = projectBinTree.rowAtIndex(binTabs.binModel.indexFromItemId(itemId))
            if (row >= 0) projectBinTree.toggleExpanded(row)
            return
        }
        var type = m.data(idx, ProjectBinModel.TypeRole)
        if (type === "timeline") {
            openTimeline(itemId)
            return
        }
        if (type === "title") {
            if (projectBinPanel.workspaceRoot) projectBinPanel.workspaceRoot.showTitlePanel()
            return
        }
        projectBinPanel.loadIntoClipMonitor(type, m.data(idx, ProjectBinModel.PathRole))
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 5
        spacing: 5

        // Header
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 30
            color: "#3d3d3d"

            Text {
                anchors.centerIn: parent
                text: "Project Bin"
                color: "white"
                font.pixelSize: 13
                font.bold: true
            }

            // Source files that are not on disk: opens the Missing media dialog.
            Rectangle {
                id: missingChip
                visible: Backend.mediaAvailability.missingCount > 0
                anchors.right: parent.right
                anchors.rightMargin: 6
                anchors.verticalCenter: parent.verticalCenter
                height: 20
                width: chipText.implicitWidth + 14
                radius: 3
                color: chipArea.containsMouse ? "#5a4a22" : "#463a1c"
                border.color: "#ffcc66"
                Text {
                    id: chipText
                    anchors.centerIn: parent
                    text: "\u26a0 " + Backend.mediaAvailability.missingCount + " missing"
                    color: "#ffcc66"
                    font.pixelSize: 11
                }
                MouseArea {
                    id: chipArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: Backend.mediaAvailability.requestDialog()
                }
                ToolTip.visible: chipArea.containsMouse
                ToolTip.delay: 400
                ToolTip.text: "Source files not found - click for details"
            }
        }

        BinTabs {
            id: binTabs
            objectName: "binTabs"
            Layout.fillWidth: true
            view: "editing"
            tree: projectBinTree
            generators: true
            filter: binFilter
        }
        BinFilter {
            id: binFilter
            objectName: "binFilter"
            Layout.fillWidth: true
            visible: binTabs.section !== "generators"
            tabs: binTabs
            store: root.transcripts
            objects: root.objects
        }

        Button {
            objectName: "linkTimelineButton"
            visible: binTabs.section === "timelines"
            text: "Link Timeline..."
            height: 28
            Layout.preferredHeight: 28
            onClicked: projectBinPanel.workspaceRoot.linkTimeline()
            ToolTip.visible: hovered
            ToolTip.delay: 500
            ToolTip.text: "Use a timeline of another project as a clip here; it follows its project"
        }

        // Toolbar
        Row {
            Layout.fillWidth: true
            spacing: 5
            visible: binTabs.section === "files" || binTabs.section === "virtual"

            Button {
                visible: binTabs.section === "files"
                text: "+ Folder"
                width: 80
                height: 28
                onClicked: {
                    var m = Backend.projectBinModel
                    var target = binTabs.holdsItem(Backend.selectedProjectBinItemId) ? Backend.selectedProjectBinItemId : ""
                    // A file selected: create the folder next to it, in its own folder
                    if (target !== "" && !m.data(m.indexFromItemId(target), ProjectBinModel.IsFolderRole))
                        target = m.parentFolderId(target)
                    if (binTabs.filtering) binTabs.filter.clear()
                    var newId = m.addFolder("New Folder", target)
                    // Make the new folder visible: expand its real parent (pseudo
                    // groups resolve to "" and are always expanded), select it and
                    // go straight into rename mode.
                    var realParent = m.parentFolderId(newId)
                    if (realParent !== "")
                        Backend.setItemExpanded("editing", realParent, true)
                    Backend.selectedProjectBinItemId = newId
                    projectBinPanel.editingItemId = newId
                    // The pane is small: scroll the new row into view (an off-screen
                    // row would drop the rename editor's focus when it gets recycled).
                    // Deferred: the TreeView adaptor needs a moment to add the row.
                    binRevealTimer.targetId = newId
                    binRevealTimer.restart()
                }
            }

            Button {
                text: "Delete"
                width: 70
                height: 28
                enabled: Backend.selectedProjectBinItemId !== ""
                             && binTabs.holdsItem(Backend.selectedProjectBinItemId)   // never one that is not in view
                             && !Backend.projectBinModel.isPseudoItem(Backend.selectedProjectBinItemId)
                onClicked: {
                    if (Backend.selectedProjectBinItemId) {
                        Backend.projectBinModel.removeItem(Backend.selectedProjectBinItemId)
                        Backend.selectedProjectBinItemId = ""
                    }
                }
            }
        }

        // Project bin TreeView
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: palette.base

            // Empty state background text
            Text {
                anchors.centerIn: parent
                visible: projectBinTree.visible && projectBinTree.rows === 0
                text: binTabs.filtering ? "Nothing here matches the filter"
                      : binTabs.section === "files" ? "Project Bin\n(add folders and media)"
                      : binTabs.section === "virtual" ? "No titles or timeline clips yet" : "No timelines"
                color: "#888888"
                horizontalAlignment: Text.AlignHCenter
                z: 0
            }

            GeneratorList {
                objectName: "generatorList"
                anchors.fill: parent
                visible: binTabs.section === "generators"
                timelinePanel: projectBinPanel.workspaceRoot ? projectBinPanel.workspaceRoot.timelinePanel : null
                workspaceRoot: projectBinPanel.workspaceRoot
            }

            TreeView {
                id: projectBinTree
                anchors.fill: parent
                visible: binTabs.section !== "generators"
                model: binTabs.binModel
                clip: true
                z: 1
                focus: true
                interactive: false  // Disable drag scrolling - a mouse-down-drag
                                     // here needs to start dragging an ITEM onto
                                     // the timeline, not pan the list. Qt's
                                     // Flickable also swallows wheel/keyboard
                                     // scrolling once interactive is false though
                                     // (confirmed live - neither worked at all),
                                     // so both are wired back explicitly below.

                ScrollBar.vertical: ScrollBar { id: binVBar; policy: ScrollBar.AsNeeded; z: 10 }  // TableView delegates have z=1; keep the bar above them

                ScrollWheel {
                    id: binWheel
                    target: null
                    onWheel: function(event) {
                        var dy = -binWheel.amount(event) / 3        // 40 px per notch
                        projectBinTree.contentY = Math.max(0,
                            Math.min(projectBinTree.contentHeight - projectBinTree.height,
                                     projectBinTree.contentY + dy))
                    }
                }

                // Bin-local keys (focus based, not registry shortcuts):
                // plain Up/Down step the selection row by row (across
                // folder boundaries) and scroll it into view; Enter loads
                // the selected item like a double-click does (a folder
                // toggles open/closed). Left/Right/Home/End/Space stay
                // registry shortcuts (frame step etc.), so they never get
                // here while the registry is armed. Not while a popup or
                // dialog is open (Backend.shortcuts.disarmReason()); while
                // the rename field is focused it gets the keys, not this.
                function binKeysAllowed(event) {
                    var mods = event.modifiers & (Qt.ShiftModifier | Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)
                    return mods === 0 && Backend.shortcuts.disarmReason() === ""
                }
                function rowOfItem(itemId) {
                    if (!itemId) return -1
                    return projectBinTree.rowAtIndex(binTabs.binModel.indexFromItemId(itemId))
                }
                function itemIdAtRow(row) {
                    var idx = projectBinTree.modelIndex(0, row)   // (column, row) on Qt 6.4.2 - see above
                    return idx.valid ? binTabs.binModel.data(idx, ProjectBinModel.IdRole) : ""
                }
                function stepSelection(dir) {
                    if (projectBinTree.rows <= 0) return
                    var r = rowOfItem(Backend.selectedProjectBinItemId)
                    var nr = r < 0 ? (dir > 0 ? 0 : projectBinTree.rows - 1)
                                   : Math.max(0, Math.min(projectBinTree.rows - 1, r + dir))
                    var id = itemIdAtRow(nr)
                    if (id === "") return
                    Backend.selectedProjectBinItemId = id
                    projectBinPanel.itemPicked()
                    // Qt 6.4.2's positionViewAtRow() crashes on a view that
                    // is not laid out (seen on a hidden, zero-size TreeView).
                    if (projectBinTree.visible && projectBinTree.height > 0 && projectBinTree.topRow >= 0)
                        projectBinTree.positionViewAtRow(nr, TableView.Contain)
                }
                Keys.onUpPressed: function(event) {
                    if (!binKeysAllowed(event)) { event.accepted = false; return }
                    stepSelection(-1)
                }
                Keys.onDownPressed: function(event) {
                    if (!binKeysAllowed(event)) { event.accepted = false; return }
                    stepSelection(1)
                }
                Keys.onReturnPressed: function(event) {
                    if (!binKeysAllowed(event)) { event.accepted = false; return }
                    projectBinPanel.activateItem(Backend.selectedProjectBinItemId)
                }
                Keys.onEnterPressed: function(event) {
                    if (!binKeysAllowed(event)) { event.accepted = false; return }
                    projectBinPanel.activateItem(Backend.selectedProjectBinItemId)
                }

                // Without this, the single column sizes to the max
                // implicitWidth of its delegates (content-sized), not the
                // view width - which is also why the refresh/proxy/audio-
                // video icon group drifted with filename length even
                // after being anchored to "the right edge": that edge was
                // the content's own right edge, not the panel's. Forcing
                // the column to the view's width is what actually makes
                // contentItem's right-anchored group land at a stable
                // position.
                columnWidthProvider: function(column) { return projectBinTree.width }
                // deferred: a width change can arrive during an ongoing layout
                // ("TableView::forceLayout(): Cannot do an immediate re-layout")
                onWidthChanged: Qt.callLater(forceLayout)

                // (modelIndex() takes (column, row) on Qt 6.4.2)
                Connections {
                    target: binTabs.binModel
                    function onRowsInserted() { binLayoutCheck.begin() }
                    function onRowsRemoved() { binLayoutCheck.begin() }
                    function onModelReset() { binLayoutCheck.begin() }
                }
                // Qt 6.4.2: rows that arrive while the view is still doing its
                // first layout (files added while this page loads) are lost for
                // the layout: "rows" and the drawn rows stay behind the tree.
                // Compare the two after a change and lay out again if needed.
                function treeRowCount() {
                    var m = binTabs.binModel, idx = m.index(m.rowCount() - 1, 0), row = -1
                    while (idx.valid) {
                        row = projectBinTree.rowAtIndex(idx)
                        if (row < 0 || !projectBinTree.isExpanded(row)) break
                        var n = m.rowCount(idx)
                        if (n === 0) break
                        idx = m.index(n - 1, 0, idx)
                    }
                    return row + 1
                }
                Timer {
                    id: binLayoutCheck
                    property int tries: 0
                    function begin() { tries = 0; restart() }
                    interval: 50
                    onTriggered: {
                        if (!projectBinTree.visible || projectBinTree.height <= 0) return  // again when shown
                        if (projectBinTree.rows === projectBinTree.treeRowCount()) return
                        projectBinTree.forceLayout()   // does nothing during an ongoing layout: look again
                        if (++tries < 100) restart()
                    }
                }

                Timer {
                    id: binRevealTimer
                    property string targetId: ""
                    property int tries: 0
                    interval: 80
                    onTriggered: {
                        if (binTabs.restoring) { restart(); return }     // its folders are still being opened
                        var r = projectBinTree.rowAtIndex(binTabs.binModel.indexFromItemId(targetId))
                        // (Qt 6.4.2's positionViewAtRow() crashes on a view with no row laid out yet)
                        if (r >= 0 && projectBinTree.topRow >= 0) projectBinTree.positionViewAtRow(r, TableView.Contain)
                        else if (++tries < 40) restart()    // the folders above it open one after the other
                    }
                }

                // Sync expand state changes from Backend
                Connections {
                    target: Backend
                    function onItemExpandStateChanged(view, itemId, expanded) {
                        if (view !== "editing") return
                        // Find item in TreeView and expand/collapse it
                        for (var row = 0; row < projectBinTree.rows; row++) {
                            var idx = projectBinTree.modelIndex(0, row)
                            if (idx.valid) {
                                var treeItemId = binTabs.binModel.data(idx, ProjectBinModel.IdRole)
                                if (treeItemId === itemId) {
                                    if (expanded && !projectBinTree.isExpanded(row)) {
                                        projectBinTree.expand(row)
                                    } else if (!expanded && projectBinTree.isExpanded(row)) {
                                        projectBinTree.collapse(row)
                                    }
                                    break
                                }
                            }
                        }
                    }
                }

                Component.onCompleted: binLayoutCheck.begin()

                // Re-sync when workspace becomes visible
                onVisibleChanged: {
                    if (visible) {
                        binTabs.restoreSoon()
                        binLayoutCheck.begin()
                    }
                }

                // Save expand state to Backend when user expands/collapses
                onExpanded: function(row, depth) {
                    if (binTabs.filtering) return      // (not the user's choice)
                    var modelIndex = projectBinTree.modelIndex(0, row)
                    if (modelIndex.valid) {
                        var itemId = binTabs.binModel.data(modelIndex, ProjectBinModel.IdRole)
                        Backend.setItemExpanded("editing", itemId, true)
                    }
                }

                onCollapsed: function(row, depth) {
                    if (binTabs.filtering) return      // (not the user's choice)
                    var modelIndex = projectBinTree.modelIndex(0, row)
                    if (modelIndex.valid) {
                        var itemId = binTabs.binModel.data(modelIndex, ProjectBinModel.IdRole)
                        Backend.setItemExpanded("editing", itemId, false)
                    }
                }

                delegate: TreeViewDelegate {
                    id: treeDelegate

                    // Required properties from model
                    required property string itemId
                    required property string itemName
                    required property bool itemIsFolder
                    required property string itemPath
                    required property string itemType
                    required property string thumb
                    required property string duration
                    required property bool hasAudio
                    required property bool hasVideo
                    required property string proxyStatus
                    required property var proxyResolutions
                    // Generator ("Virtual") items: a title's params blob
                    // (copied into the clip on drop) and the flag that
                    // marks the two synthetic group folders.
                    required property string titleParams
                    required property bool itemIsPseudo
                    required property bool itemMissing
                    // "Virtual > Timeline clips": the mirrored clip, else {}
                    required property var clipRef
                    readonly property bool isClipRow: !!clipRef && clipRef.clipId !== undefined
                    readonly property bool isPart: isClipRow && clipRef.part !== undefined        // a kept In-Out part
                    readonly property bool isTimelineRow: itemType === "timeline" && !isClipRow
                    readonly property bool isWholeFile: !!clipRef && clipRef.wholeFile === true
                    readonly property string shownType: isWholeFile ? clipRef.type || "file" : itemIsFolder ? "folder" : itemType
                    readonly property bool isLinkRow: isTimelineRow && clipRef.linked !== undefined     // of another project
                    readonly property string linkProblem: isLinkRow ? clipRef.problem : ""

                    Accessible.role: Accessible.ListItem
                    Accessible.name: "Project bin " + (itemIsFolder ? "folder " : "item ") + itemName

                    // TreeView provides depth, expanded, hasChildren, isTreeNode
                    implicitHeight: 48
                    indentation: 16

                    // Files: to the timeline or into a folder of the bin; folders: only the latter
                    property bool isDragging: false
                    readonly property bool canDrag: !itemIsFolder || !itemIsPseudo || isFileRow
                    readonly property bool isFileRow: isWholeFile && !!clipRef.sourcePath       // in "Virtual": it is the file, and can be used as such

                    // Create a separate drag proxy that's not clipped by TreeView
                    Item {
                        id: dragProxy
                        parent: projectBinPanel.workspaceRoot  // Parent to EditingWorkspace root
                        visible: treeDelegate.isDragging
                        x: 0
                        y: 0
                        width: 800  // Very wide to prevent DropArea exit when dragging to x=0
                        height: 40
                        z: 10000

                        Drag.active: treeDelegate.isDragging && (!treeDelegate.itemIsFolder || treeDelegate.isFileRow)
                        Drag.dragType: Drag.Internal
                        Drag.supportedActions: Qt.CopyAction
                        Drag.keys: ["project-bin-clip"]
                        Drag.hotSpot.x: width - 100  // 800 - 100 = 700
                        Drag.hotSpot.y: height / 2
                        // a timeline clip's row: the same part of the source
                        function clipData() {
                            var r = treeDelegate.clipRef, m = Backend.projectBinModel
                            if (r.clipKind === "timeline")
                                return { "application/x-video-clip": JSON.stringify({ clipKind: "timeline", timelineRef: r.timelineRef,
                                                                                      sourceOffset: r.off, durationSeconds: r.dur }) }
                            return { "text/plain": r.sourcePath, "application/x-video-clip": JSON.stringify({
                                itemId: r.sourceItemId && m.indexFromItemId(r.sourceItemId).valid ? r.sourceItemId : "",
                                itemName: r.name, itemPath: r.sourcePath,
                                clipKind: r.clipKind || "", titleParams: r.titleParams || "",
                                sourceOffset: r.off, durationSeconds: r.dur,
                                ownStreams: true, hasAudio: r.hasAudio, hasVideo: r.hasVideo
                            }) }
                        }
                        function fileData() {
                            var r = treeDelegate.clipRef
                            return { "text/plain": r.sourcePath, "application/x-video-clip": JSON.stringify({
                                itemId: r.sourceItemId, itemName: treeDelegate.itemName, itemPath: r.sourcePath, itemType: r.type,
                                clipKind: "", titleParams: "", duration: r.duration || "00:00:05.00", hasAudio: r.hasAudio, hasVideo: r.hasVideo }) }
                        }
                        Drag.mimeData: treeDelegate.isClipRow ? clipData()
                                     : treeDelegate.isFileRow ? fileData()
                                     : treeDelegate.isTimelineRow ? {
                            "application/x-video-clip": JSON.stringify({ clipKind: "timeline",
                                                                         timelineRef: treeDelegate.clipRef.timelineId })
                        } : {
                            "text/plain": treeDelegate.itemPath,
                            "application/x-video-clip": JSON.stringify({
                                itemId: treeDelegate.itemId,
                                itemName: treeDelegate.itemName,
                                itemPath: treeDelegate.itemPath,
                                itemType: treeDelegate.itemType,
                                // Title bin items drop as a generated
                                // title clip, with a COPY of the bin
                                // item's params as they are right now -
                                // no live link back to the bin entry.
                                clipKind: treeDelegate.itemType === "title" ? "title" : "",
                                titleParams: treeDelegate.titleParams,
                                duration: treeDelegate.duration || "00:00:05.00",
                                // Previously missing entirely - TimelineDropArea's
                                // "cd.hasAudio !== false" check then always saw
                                // undefined and defaulted to true, so every video
                                // dropped onto the timeline got a phantom silent
                                // audio clip added to A1 even when the source file
                                // genuinely has no audio stream.
                                hasAudio: treeDelegate.hasAudio,
                                hasVideo: treeDelegate.hasVideo
                            })
                        }

                        Rectangle {
                            // Keep visual size at 200, but dragProxy is 800 to prevent early exit
                            anchors.right: parent.right
                            width: 200
                            height: parent.height
                            color: "#4a9eff"
                            // Use opacity instead of visible to prevent "flashing" when exiting DropArea
                            opacity: (projectBinPanel.workspaceRoot && projectBinPanel.workspaceRoot.timelineDropActive) ? 0 : 0.7
                            radius: 4

                            Text {
                                anchors.centerIn: parent
                                text: treeDelegate.itemName
                                color: "white"
                                font.pixelSize: 12
                                elide: Text.ElideRight
                                width: parent.width - 10
                            }
                        }
                    }

                    // "Generate proxy" / "Cancel proxy generation" - the
                    // only trigger for proxy generation as of Phase 3
                    // (proxy_build_plan.md); nothing calls
                    // requestProxyGeneration() automatically yet.
                    Menu {
                        id: proxyContextMenu
                        property string virtualRow: ""
                        onAboutToShow: virtualRow = projectBinPanel.clipMonitor.parts.rowOf(Backend.projectBinModel.partsOf(treeDelegate.itemId))
                        MenuItem {
                            objectName: "binShowInVirtual"
                            text: "Show in Virtual"
                            enabled: proxyContextMenu.virtualRow !== ""
                            onTriggered: projectBinPanel.clipMonitor.showRow(proxyContextMenu.virtualRow)
                        }
                        MenuItem {
                            objectName: "binShowInLogging"
                            text: "Show in Logging"
                            onTriggered: root.showInOtherBin(treeDelegate.itemId)
                        }
                        MenuItem {
                            objectName: "binCopy"
                            text: "Copy"
                            onTriggered: {
                                var cb = projectBinPanel.workspaceRoot.timelinePanel.clipboard
                                Backend.selectedProjectBinItemId = treeDelegate.itemId
                                cb.copyBinItem()
                            }
                        }
                        MenuItem {
                            objectName: "binTranscribe"
                            text: "Transcribe in Logging"
                            enabled: treeDelegate.hasAudio
                            onTriggered: projectBinPanel.workspaceRoot.transcribeBinItem(treeDelegate.itemId)
                        }
                        MenuItem {
                            text: "Generate Proxy"
                            visible: treeDelegate.itemType === "video"
                            enabled: treeDelegate.proxyStatus !== "pending" && treeDelegate.proxyStatus !== "generating"
                            onTriggered: {
                                // every set of the project that this file still lacks
                                var dev = Backend.getSetting("project/proxyComputeDevice", "")
                                var sets = Backend.proxyVariants()
                                for (var i = 0; i < sets.length; i++) {
                                    var st = Backend.cacheManager.getProxyStatus(treeDelegate.itemId, sets[i].resolution, sets[i].format)
                                    if (st !== "ready")
                                        Backend.cacheManager.requestProxyGeneration(treeDelegate.itemId, sets[i].resolution, sets[i].format, dev)
                                }
                            }
                        }
                        MenuItem {
                            text: "Cancel Proxy Generation"
                            visible: treeDelegate.itemType === "video"
                                     && (treeDelegate.proxyStatus === "pending" || treeDelegate.proxyStatus === "generating")
                            onTriggered: {
                                var sets = Backend.proxyVariants()
                                for (var i = 0; i < sets.length; i++)
                                    Backend.cacheManager.cancelProxyGeneration(treeDelegate.itemId, sets[i].resolution, sets[i].format)
                            }
                        }
                    }

                    Menu {
                        id: folderMenu
                        MenuItem {
                            objectName: "binFolderShowInLogging"
                            text: "Show in Logging"
                            onTriggered: root.showInOtherBin(treeDelegate.itemId)
                        }
                        MenuItem {
                            objectName: "binTranscribeFolder"
                            text: "Transcribe Folder in Logging"
                            onTriggered: projectBinPanel.workspaceRoot.transcribe(projectBinPanel.workspaceRoot.filesOfFolder(treeDelegate.itemId))
                        }
                    }

                    TimelineRowMenu {
                        id: timelineRowMenu
                        clipRef: treeDelegate.isTimelineRow ? treeDelegate.clipRef : ({})
                        workspace: projectBinPanel.workspaceRoot
                        onPlayRequested: function(id) { workspace.playInClipMonitor(id, -1) }
                    }

                    Menu {
                        id: clipRowMenu        // of a file's row in "Virtual", too
                        MenuItem {
                            objectName: "binShowInBin"
                            text: "Show in Project Bin"
                            enabled: !!treeDelegate.clipRef && !!treeDelegate.clipRef.sourceItemId
                            onTriggered: projectBinPanel.workspaceRoot.revealInBin(treeDelegate.clipRef.sourceItemId)
                        }
                        MenuItem {
                            text: "Show on Timeline"
                            enabled: treeDelegate.isClipRow && !treeDelegate.isPart || treeDelegate.isWholeFile && !!treeDelegate.clipRef.whole
                            onTriggered: projectBinPanel.workspaceRoot.showClipOnTimeline(
                                             treeDelegate.clipRef.timelineId, treeDelegate.isWholeFile ? treeDelegate.clipRef.whole.clipId : treeDelegate.clipRef.clipId)
                        }
                        MenuItem {
                            objectName: "binVirtualShowInLogging"
                            text: "Show in Logging"
                            onTriggered: root.showInOtherBin(treeDelegate.itemId)
                        }
                        PartMenuItem { text: "Rename"; part: treeDelegate.isPart; onTriggered: projectBinPanel.editingItemId = treeDelegate.itemId }
                        PartMenuItem { text: "Delete Part"; part: treeDelegate.isPart; onTriggered: Backend.projectBinModel.removeItem(treeDelegate.itemId) }
                    }

                    MouseArea {
                        id: dragArea
                        anchors.fill: parent
                        preventStealing: true
                        propagateComposedEvents: false
                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                        // No explicit z needed (and none set) for
                        // contentItem's refresh-metadata icon to win
                        // clicks over this whole-row area: Control
                        // reparents `contentItem` AFTER plain children
                        // like this MouseArea in the delegate's child
                        // list, so contentItem's whole subtree already
                        // paints - and therefore hit-tests - above
                        // dragArea at equal z. (An earlier version of
                        // this file set z: -1 here and z: 10 on the icon,
                        // both actually no-ops for that reason - z only
                        // orders SIBLINGS, and worse, z: -1 here also
                        // sorted this below `background`, which happens
                        // to be harmless only because background is a
                        // plain Rectangle with no mouse handling of its
                        // own.)

                        property bool dragActive: false
                        property point dragStartPos

                        onPressed: function(mouse) {
                            console.log("Project bin item pressed:", treeDelegate.itemName, "isFolder:", treeDelegate.itemIsFolder)
                            Backend.selectedProjectBinItemId = treeDelegate.itemId
                            projectBinPanel.itemPicked()
                            dragStartPos = Qt.point(mouse.x, mouse.y)
                            dragActive = false

                            if (treeDelegate.canDrag) {
                                // Position drag proxy at mouse cursor
                                var globalPos = mapToItem(projectBinPanel.workspaceRoot, mouse.x, mouse.y)
                                dragProxy.x = globalPos.x - (dragProxy.width - 100)
                                dragProxy.y = globalPos.y - dragProxy.height / 2
                            }

                            mouse.accepted = true
                        }

                        onPositionChanged: function(mouse) {
                            if (treeDelegate.canDrag && pressed) {
                                // Update drag proxy position
                                var globalPos = mapToItem(projectBinPanel.workspaceRoot, mouse.x, mouse.y)
                                dragProxy.x = globalPos.x - (dragProxy.width - 100)
                                dragProxy.y = globalPos.y - dragProxy.height / 2

                                if (!dragActive) {
                                    // Start drag if moved more than 5 pixels
                                    var delta = Qt.point(mouse.x - dragStartPos.x, mouse.y - dragStartPos.y)
                                    var distance = Math.sqrt(delta.x * delta.x + delta.y * delta.y)
                                    if (distance > 5) {
                                        dragActive = true
                                        treeDelegate.isDragging = true
                                        console.log("Starting drag for:", treeDelegate.itemName)
                                        console.log("Calling Drag.start()")
                                        if (!treeDelegate.itemIsFolder || treeDelegate.isFileRow) dragProxy.Drag.start()
                                    }
                                }
                                if (dragActive) projectBinPanel.dropAt(treeDelegate.itemId, dragArea, mouse.x, mouse.y)
                            }
                        }

                        onReleased: function(mouse) {
                            console.log("Project bin item released, isDragging:", treeDelegate.isDragging, "dragActive:", dragActive)
                            if (treeDelegate.isDragging) {
                                console.log("Calling Drag.drop()")
                                var result = projectBinPanel.endDrop(treeDelegate.itemId) || treeDelegate.itemIsFolder && !treeDelegate.isFileRow ? 0 : dragProxy.Drag.drop()
                                console.log("Project bin drop result:", result)
                                treeDelegate.isDragging = false
                            }
                            dragActive = false
                        }

                        onClicked: function(mouse) {
                            Backend.selectedProjectBinItemId = treeDelegate.itemId
                            // Keyboard Up/Down (selection) and Enter live on the tree;
                            // a click on a row must hand it the focus (a toolbar Button
                            // keeps it otherwise).
                            projectBinTree.forceActiveFocus()

                            if (mouse.button === Qt.RightButton) {
                                if (treeDelegate.isClipRow || treeDelegate.isWholeFile) {
                                    clipRowMenu.popup()
                                    return
                                }
                                if (treeDelegate.isTimelineRow) {
                                    timelineRowMenu.popup()
                                    return
                                }
                                // no menu for the top-level groups
                                if (treeDelegate.itemIsFolder && !Backend.projectBinModel.isPseudoItem(treeDelegate.itemId))
                                    folderMenu.popup()
                                else if (!treeDelegate.itemIsFolder && !Backend.projectBinModel.isPseudoItem(treeDelegate.itemId))
                                    proxyContextMenu.popup()
                                return
                            }

                            // The whole-row MouseArea swallows clicks meant for
                            // TreeViewDelegate's own expand indicator, so toggle
                            // here when the click lands in the indicator zone.
                            if (treeDelegate.hasChildren && mouse.x < dragArea.indicatorZoneEnd()) {
                                projectBinTree.toggleExpanded(treeDelegate.row)
                                return
                            }

                            console.log("Selected item:", treeDelegate.itemName, "id:", treeDelegate.itemId)
                            if (treeDelegate.isClipRow) {
                                if (projectBinPanel.clipMonitor) projectBinPanel.clipMonitor.openClip(treeDelegate.itemId)
                                return
                            }
                            if (treeDelegate.isWholeFile) {     // above its clips: all of it
                                if (projectBinPanel.clipMonitor) projectBinPanel.clipMonitor.showItem(treeDelegate.itemId)
                                return
                            }
                            if (treeDelegate.isTimelineRow) {
                                if (treeDelegate.clipRef.linked === undefined || treeDelegate.clipRef.problem === "")
                                    timelineClick.show(treeDelegate.clipRef.timelineId)
                                return
                            }
                            // Preview the first frame (paused) on a single
                            // click - double-click (below) is what actually
                            // starts playback. Folders/titles/pseudo-groups
                            // have nothing to preview.
                            if ((treeDelegate.itemType === "video" || treeDelegate.itemType === "audio" || treeDelegate.itemType === "image")
                                    && treeDelegate.itemPath && projectBinPanel.clipMonitor) {
                                projectBinPanel.clipMonitor.openPath(treeDelegate.itemId, treeDelegate.itemPath, false)
                            }
                        }

                        function indicatorZoneEnd() {
                            return 4 + treeDelegate.depth * treeDelegate.indentation + treeDelegate.indentation + 6
                        }

                        onDoubleClicked: function(mouse) {
                            if (treeDelegate.hasChildren && mouse.x < indicatorZoneEnd()) {
                                // Second click of a quick double click on the
                                // arrow: toggle again, never start a rename.
                                projectBinTree.toggleExpanded(treeDelegate.row)
                                return
                            }
                            timelineClick.stop()
                            if (treeDelegate.isClipRow) {
                                projectBinPanel.loadIntoClipMonitor(treeDelegate.itemType, treeDelegate.itemPath)
                            } else if (treeDelegate.isFileRow) {
                                if (projectBinPanel.clipMonitor) projectBinPanel.clipMonitor.openPath(treeDelegate.clipRef.sourceItemId, treeDelegate.clipRef.sourcePath, true)
                            } else if (treeDelegate.isTimelineRow) {
                                projectBinPanel.openTimeline(treeDelegate.itemId)
                            } else if (treeDelegate.itemIsPseudo) {
                                // Synthetic group folder: not renameable.
                                return
                            } else if (treeDelegate.itemType === "title") {
                                Backend.selectedProjectBinItemId = treeDelegate.itemId
                                if (projectBinPanel.workspaceRoot) projectBinPanel.workspaceRoot.showTitlePanel()
                            } else if (treeDelegate.itemIsFolder) {
                                projectBinPanel.editingItemId = treeDelegate.itemId
                            } else {
                                projectBinPanel.loadIntoClipMonitor(treeDelegate.itemType, treeDelegate.itemPath)
                            }
                        }
                    }

                    // Expand/collapse indicator
                    indicator: Item {
                        x: 4 + (treeDelegate.depth * treeDelegate.indentation)
                        y: treeDelegate.topPadding
                        implicitWidth: 16
                        implicitHeight: treeDelegate.height - treeDelegate.topPadding - treeDelegate.bottomPadding

                        Text {
                            anchors.centerIn: parent
                            visible: treeDelegate.hasChildren
                            text: treeDelegate.expanded ? "▾" : "▸"
                            color: Backend.selectedProjectBinItemId === treeDelegate.itemId ? "white" : "#4a9eff"
                            font.pixelSize: 12
                        }
                    }

                    // Custom styling
                    background: Rectangle {
                        border.width: projectBinPanel.dropRowId === treeDelegate.itemId ? 2 : 0
                        border.color: "#4a9eff"
                        color: Backend.selectedProjectBinItemId === treeDelegate.itemId ? palette.highlight :
                               (treeDelegate.row % 2 == 0 ? palette.base : palette.alternateBase)
                    }

                    contentItem: Item {
                        id: contentRoot
                        x: 4 + (treeDelegate.depth * treeDelegate.indentation) + treeDelegate.indentation + 6
                        width: treeDelegate.width - x
                        height: treeDelegate.height
                        // A plain Item (unlike the Row this replaced) has
                        // no implicit size of its own - TreeViewDelegate's
                        // own implicitWidth/implicitHeight (which set this
                        // delegate's actual row height and, via the
                        // column's content-based sizing, the column
                        // width) are derived FROM these, so leaving them
                        // at the Item default of 0 collapsed the whole
                        // column to a sliver and mis-centered content
                        // vertically. (columnWidthProvider above now
                        // forces the column to the view's width anyway,
                        // but implicitHeight still matters for row height,
                        // and implicitWidth is cheap insurance.)
                        // NOT leftGroup.implicitWidth: nameColumn's width is derived
                        // from contentRoot.width, so that closed a layout cycle
                        // (row -> delegate implicitWidth -> geometry -> nameColumn
                        // -> row ...) that could spin the UI thread forever in
                        // polishItems() while a project loads (startup hang,
                        // 2026-12-19 gdb backtraces). The column width comes from
                        // columnWidthProvider anyway; this is only a minimum.
                        implicitWidth: rightGroup.implicitWidth + 12 + 22 + 40
                        implicitHeight: Math.max(leftGroup.implicitHeight, rightGroup.implicitHeight)

                        // Left group: icon/thumbnail/name/duration - grows
                        // with content, anchored to the left edge.
                        Row {
                            id: leftGroup
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 6

                        // File/Folder Icon
                        Text {
                                anchors.verticalCenter: parent.verticalCenter
                                width: 22
                                horizontalAlignment: Text.AlignHCenter
                                text: treeDelegate.shownType === "folder" ? "🗀"
                                      : treeDelegate.shownType === "video" ? "🎞"
                                      : treeDelegate.shownType === "audio" ? "♪"
                                      : treeDelegate.shownType === "image" ? "▣"
                                      : treeDelegate.shownType === "title" ? "T"
                                      : treeDelegate.shownType === "timeline" ? "☰" : "▫"
                                color: treeDelegate.shownType === "folder" ? "#e0c46c"
                                       : treeDelegate.shownType === "video" ? "#6cc06c"
                                       : treeDelegate.shownType === "audio" ? "#6cb0e0"
                                       : treeDelegate.shownType === "image" ? "#c08ce0"
                                       : treeDelegate.shownType === "title" ? "#e0a050"
                                       : treeDelegate.shownType === "timeline" ? "#4a9eff" : "#777777"
                                font.bold: treeDelegate.shownType === "title"
                                font.pixelSize: 18
                                HoverHandler { id: typeIconHover }
                                ToolTip.visible: typeIconHover.hovered
                                ToolTip.delay: 500
                                ToolTip.text: treeDelegate.shownType === "folder" ? "Folder"
                                              : treeDelegate.shownType === "video" ? "Video"
                                              : treeDelegate.shownType === "audio" ? "Audio"
                                              : treeDelegate.shownType === "image" ? "Image"
                                              : treeDelegate.shownType === "title" ? "Title"
                                              : treeDelegate.shownType === "timeline" ? "Timeline" : "File"
                            }

                        // Thumbnail (if available)
                        Rectangle {
                            id: thumbRect
                            visible: treeDelegate.thumb !== "" && !treeDelegate.itemIsFolder
                            anchors.verticalCenter: parent.verticalCenter
                            width: 80
                            height: 45
                            opacity: treeDelegate.itemMissing ? 0.4 : 1.0
                            color: "#1a1a1a"
                            border.color: "#555"
                            border.width: 1

                            Text {
                                anchors.centerIn: parent
                                text: "▶"
                                font.pixelSize: 24
                                color: "#666"
                            }
                        }

                        // Text Block (name, duration)
                        Column {
                            id: nameColumn
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 2
                            // Space left of rightGroup (icon, thumbnail, spacings, margin)
                            width: Math.max(40, contentRoot.width - rightGroup.implicitWidth - 12
                                            - 22 - leftGroup.spacing
                                            - (thumbRect.visible ? 80 + leftGroup.spacing : 0))

                            // Editable name field or text
                            TextField {
                                id: nameEditor
                                visible: projectBinPanel.editingItemId === treeDelegate.itemId
                                width: 200
                                text: treeDelegate.itemName
                                selectByMouse: true
                                font.pixelSize: 12
                                font.bold: true
                                color: "white"
                                background: Rectangle {
                                    color: "#555555"
                                    border.color: "#4a9eff"
                                    border.width: 2
                                }

                                onVisibleChanged: {
                                    // The editor is created hidden and only shown on rename, so
                                    // onCompleted below never sees visible==true: grab focus here.
                                    if (visible) Qt.callLater(function() { forceActiveFocus(); selectAll() })
                                }

                                Component.onCompleted: {
                                    if (visible) {
                                        Qt.callLater(function() {
                                            forceActiveFocus()
                                            selectAll()
                                        })
                                    }
                                }

                                Keys.onReturnPressed: {
                                    Backend.projectBinModel.renameItem(treeDelegate.itemId, text)
                                    projectBinPanel.editingItemId = ""
                                    Backend.shortcuts.releaseTextFocus()
                                }
                                Keys.onEnterPressed: {
                                    Backend.projectBinModel.renameItem(treeDelegate.itemId, text)
                                    projectBinPanel.editingItemId = ""
                                    Backend.shortcuts.releaseTextFocus()
                                }

                                Keys.onEscapePressed: {
                                    projectBinPanel.editingItemId = ""
                                    Backend.shortcuts.releaseTextFocus()
                                }

                                onActiveFocusChanged: {
                                    if (!activeFocus && projectBinPanel.editingItemId === treeDelegate.itemId) {
                                        Backend.projectBinModel.renameItem(treeDelegate.itemId, text)
                                        projectBinPanel.editingItemId = ""
                                    }
                                }
                            }

                            Text {
                                visible: projectBinPanel.editingItemId !== treeDelegate.itemId
                                text: treeDelegate.itemName
                                color: treeDelegate.itemMissing ? "#ffcc66"
                                       : Backend.selectedProjectBinItemId === treeDelegate.itemId ? "white" : "#dddddd"
                                font.pixelSize: 12
                                font.bold: true
                                font.italic: treeDelegate.itemMissing
                                opacity: treeDelegate.itemMissing ? 0.85 : 1.0
                                width: nameColumn.width
                                elide: Text.ElideMiddle
                            }

                            BinRowInfo {
                                visible: treeDelegate.duration !== "" && !treeDelegate.itemIsFolder
                                width: linkRow ? nameColumn.width : implicitWidth
                                clipRef: treeDelegate.isTimelineRow ? treeDelegate.clipRef : null
                                duration: treeDelegate.duration
                                span: !!treeDelegate.clipRef && treeDelegate.clipRef.span || ""
                            }
                        }

                        } // leftGroup

                        // Right group: proxy/refresh/audio-video icons -
                        // anchored to the right edge so they form a
                        // stable click target regardless of filename
                        // length. Previously this was a trailing "Item {
                        // Layout.fillWidth: true }" spacer inside a plain
                        // Row - Layout.* attached properties are only
                        // honored inside RowLayout/ColumnLayout/GridLayout,
                        // so that spacer was inert and these icons just
                        // drifted left/right with the name column's width
                        // instead of staying put.
                        Row {
                            id: rightGroup
                            anchors.right: parent.right
                            // keep clear of the overlay scrollbar while it is shown
                            anchors.rightMargin: binVBar.size < 1.0 ? binVBar.width : 0
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 6

                            Text {
                                objectName: "binParts"
                                visible: treeDelegate.isWholeFile && treeDelegate.clipRef.parts > 1
                                anchors.verticalCenter: parent.verticalCenter
                                text: visible ? treeDelegate.clipRef.parts + "\u00d7" : ""
                                font.pixelSize: 12
                                font.bold: true
                                color: Backend.selectedProjectBinItemId === treeDelegate.itemId ? "white" : "#5fbf8f"
                                HoverHandler { id: partsHover }
                                ToolTip.visible: partsHover.hovered
                                ToolTip.delay: 500
                                ToolTip.text: visible ? treeDelegate.clipRef.parts + " different parts of this file are on the timeline" : ""
                            }
                            Text {
                                objectName: "linkMissingMark"
                                visible: treeDelegate.linkProblem !== ""
                                anchors.verticalCenter: parent.verticalCenter
                                text: "\u26a0"
                                font.pixelSize: 14
                                color: "#ffcc66"
                                HoverHandler { id: linkMissingHover }
                                ToolTip.visible: linkMissingHover.hovered
                                ToolTip.delay: 300
                                ToolTip.text: treeDelegate.isLinkRow ? treeDelegate.linkProblem + "\n" + treeDelegate.clipRef.project : ""
                            }

                            // Source file not found
                            Text {
                                visible: treeDelegate.itemMissing
                                anchors.verticalCenter: parent.verticalCenter
                                text: "\u26a0"
                                font.pixelSize: 14
                                color: "#ffcc66"
                                HoverHandler { id: missingIconHover }
                                ToolTip.visible: missingIconHover.hovered
                                ToolTip.delay: 300
                                ToolTip.text: "Source file not found: " + treeDelegate.itemPath
                            }

                            // Proxy icon
                            Text {
                                visible: treeDelegate.proxyStatus === "ready" && !treeDelegate.itemIsFolder
                                anchors.verticalCenter: parent.verticalCenter
                                text: "⚡"
                                font.pixelSize: 14
                                color: "#4a9eff"
                                HoverHandler { id: proxyIconHover }
                                ToolTip.visible: proxyIconHover.hovered
                                ToolTip.delay: 500
                                ToolTip.text: "Proxy ready" + (treeDelegate.proxyResolutions && treeDelegate.proxyResolutions.length > 0
                                              ? " (" + treeDelegate.proxyResolutions.join(", ") + ")" : "")
                            }

                            // Audio/Video indicators
                            Row {
                                anchors.verticalCenter: parent.verticalCenter
                                spacing: 6

                                BinTranscriptMark {
                                    objectName: "binHasTranscript"
                                    store: root.transcripts
                                    path: treeDelegate.hasAudio && !treeDelegate.itemIsFolder ? treeDelegate.itemPath : ""
                                    selected: Backend.selectedProjectBinItemId === treeDelegate.itemId
                                    onOpenRequested: root.openInLogging(treeDelegate.itemId, 1, -1)
                                }
                                BinObjectMark {
                                    objectName: "binHasObjects"
                                    task: root.objectTask
                                    path: treeDelegate.hasVideo && !treeDelegate.itemIsFolder ? treeDelegate.itemPath : ""
                                    selected: Backend.selectedProjectBinItemId === treeDelegate.itemId
                                    onOpenRequested: root.openInLogging(treeDelegate.itemId, 2, -1)
                                }

                                Text {
                                    visible: treeDelegate.hasAudio
                                    text: "♪"
                                    font.pixelSize: 14
                                    color: "#6cb0e0"
                                    HoverHandler { id: audioIconHover }
                                    ToolTip.visible: audioIconHover.hovered
                                    ToolTip.delay: 500
                                    ToolTip.text: "Has audio"
                                }

                                Text {
                                    visible: treeDelegate.hasVideo
                                    text: "🎞"
                                    font.pixelSize: 14
                                    color: "#6cc06c"
                                    HoverHandler { id: videoIconHover }
                                    ToolTip.visible: videoIconHover.hovered
                                    ToolTip.delay: 500
                                    ToolTip.text: "Has video"
                                }
                            }
                        } // rightGroup
                    }
                }
            }
        }
    }

    // Which area was clicked last (the clipboard keys act on it); the press
    // goes on to whatever is underneath.
    MouseArea {
        anchors.fill: parent
        z: 100000
        acceptedButtons: Qt.AllButtons
        onPressed: function(mouse) {
            if (projectBinPanel.workspaceRoot) projectBinPanel.workspaceRoot.timelinePanel.clipboard.area = "bin"
            mouse.accepted = false
        }
    }
}
