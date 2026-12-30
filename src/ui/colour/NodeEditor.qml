import QtQuick
import QtQuick.Controls
import "../components"
import QtQuick.Layouts
import QtQuick.Dialogs
import VideoEditor 1.0
import "GradeGraph.js" as GG
import "KeyGraph.js" as KG
import "GradeKeys.js" as GK

// The grade's node graph (Colour tab, bottom left): a free canvas like
// Resolve's. Source / Output tabs at the two edges, corrector and LUT nodes
// (thumbnail of the node's output, number + tool icons), mixer nodes
// (parallel / layer: one green input per branch plus an empty extra one) and
// straight grey links.
//   - drag a box = move it (x/y saved on release, one undo step)
//   - drag from an output square to an input triangle = new link (replaces
//     the link on that input); a cycle is refused (red line)
//   - the whole Source / Output tab works as its port, and a link can also be
//     dragged backwards: from an input without a link to an output
//   - drag the input end of a link away = detach / re-attach it
//   - click a link = select it, Delete removes it (or the selected node)
//   - pan: middle/right drag or drag on empty space (touch too), zoom: wheel
//     or pinch, "Fit"
//   - Alt+S serial / Alt+P parallel / Alt+L layer node, Alt+Y Splitter/Combiner, Ctrl+D enable,
//     Shift+Backspace delete (the registry's "colour" scope, run through
//     runShortcut()); right-click menus (node, mixer, link, empty canvas)
//   - toolbar like Resolve's: bypass all grades | pointer / hand mode |
//     add serial / parallel / layer ... lock / delete | fit, zoom, "..." menu
//   - a locked node cannot be moved, edited or deleted (node.locked)
// Every edit goes through GradeOps = one undo step (setClipGrade). Geometry,
// hit testing and every structural edit live in GradeGraph.js.
Rectangle {
    id: root

    property var timelinePanel: null
    property var timelineEngine: null
    property var ops: null
    property bool active: false
    property string clipId: ""
    property string clipName: ""
    property bool wholeTimeline: false      // the grade shown is that of the whole timeline
    signal wholeTimelinePicked(bool on)
    property alias modeMenu: modeMenu
    property string selectedNodeId: ""
    property string selectedLinkKey: ""
    property alias resetDialog: resetDialog
    property alias contextMenu: ctxMenu
    property alias mixerMenu: mixerMenu
    property alias labelDialog: labelDialog
    property alias moreMenu: moreMenu
    property alias canvasMenu: canvasMenu
    property bool handMode: false           // left drag pans (hand tool) instead of moving / linking
    property point menuWorld: Qt.point(0, 0)  // where the canvas menu was opened (world)
    property var recentLuts: []             // this session's LUT files (newest first)
    readonly property var selNode: nodeMap[selectedNodeId]
    readonly property bool selLocked: !!selNode && !!selNode.locked
    readonly property var grade: {
        timelinePanel ? timelinePanel.effectsRevision : 0
        ops ? ops.clipId : ""
        return ops && clipId !== "" ? ops.grade() : null
    }
    readonly property var nodes: grade ? grade.nodes : []
    readonly property var nodeMap: {
        var m = ({})
        for (var i = 0; i < nodes.length; i++) m[nodes[i].id] = nodes[i]
        return m
    }

    // view transform: screen = world * zoom + pan
    property real zoom: 1.0
    property real panX: 0
    property real panY: 0
    // gesture state
    property string dragId: ""
    property real dragDx: 0
    property real dragDy: 0
    property string linkFrom: ""            // a link being dragged from this output
    property var linkInto: null             // {id, port}: a link being dragged backwards from this empty input
    property string linkSource: ""          // the output under that drag, or ""
    property string hiddenLinkKey: ""       // the link whose end is being dragged
    property point linkEnd: Qt.point(0, 0)  // world
    property var linkTarget: null           // {id, port} under the drag, or null
    property bool linkRefused: false
    property int refusedCount: 0
    property string statusText: ""
    // node thumbnails (image://nodethumb/<clip>/<node>/<rev>)
    property int thumbRev: 0
    property bool thumbsOn: false
    // A node with a qualifier / window shows its selection in its thumbnail (Resolve): the matte of its
    // INPUT picture, the node's picture in colour where selected, grey elsewhere (ColourMatte::keyedThumb)
    property int thumbKeyRev: 0
    function syncThumbKeys() {
        var keys = []
        if (store && clipId !== "" && grade) {
            var ls = GG.links(grade)
            for (var i = 0; i < grade.nodes.length; i++) {
                var n = grade.nodes[i]
                if (GG.isSmall(n)) continue
                if (!store.qualifierActive(clipId, n.id) && !store.windowsActive(clipId, n.id)) continue
                if (store.objectMask(clipId, n.id)) continue       // (its mask is only in the element: the output is shown)
                var input = "src"
                for (var j = 0; j < ls.length; j++) if (ls[j].to === n.id && (ls[j].port || 0) === 0)
                    input = GG.isSplitter(GG.nodeById(grade, ls[j].from)) ? ls[j].from + "~" + "rgb".charAt(ls[j].fromPort || 0) : ls[j].from
                keys.push({ node: n.id, input: input, q: store.qualifier(clipId, n.id), windows: store.windows(clipId, n.id) })
            }
        }
        var sig = JSON.stringify(keys)
        if (sig === thumbKeySig) return
        thumbKeySig = sig
        Matte.setThumbKeys(clipId, keys)
        thumbKeyRev++
    }
    property string thumbKeySig: ""
    Timer { id: thumbKeyTimer; interval: 120; onTriggered: root.syncThumbKeys() }
    Connections { target: root.store; function onRevisionChanged() { thumbKeyTimer.restart() } }
    onGradeChanged: thumbKeyTimer.restart()

    // Source / Output are pinned to the view's left / right edge and vertical centre (screen-fixed),
    // they only move outward when the nodes reach past them: the layout gets the visible world rect
    readonly property var viewRect: ({ l: (0 - panX) / zoom, r: (view.width - panX) / zoom, cy: (view.height / 2 - panY) / zoom, margin: 14 / zoom })
    readonly property var lay: GG.layout(grade, dragId === "" ? null : { id: dragId, dx: dragDx, dy: dragDy }, viewRect)
    // ---- key side (the grade's keyMixers / keyLinks, through ColourStaticStore) ----
    property var store: null
    readonly property var keyGraph: store && clipId !== "" ? (store.revision, store.keyGraph(clipId)) : ({ mixers: [], links: [] })
    property string kdragId: ""
    property real kdragDx: 0
    property real kdragDy: 0
    readonly property var klay: KG.layout(lay, keyGraph, kdragId === "" ? null : { id: kdragId, dx: kdragDx, dy: kdragDy }, !wholeTimeline)
    property string selectedKeyMixer: ""
    property string selectedKeyLink: ""
    property string keyLinkFrom: ""          // a key link being dragged from this key output
    property var keyLinkTarget: null
    property bool keyLinkRefused: false
    property string menuKeyMixer: ""

    color: palette.window
    border.color: "#1d1d1d"
    border.width: 1

    // ---------------------------------------------------------------- selection
    function ensureSelection() {
        var ids = []
        for (var i = 0; i < nodes.length; i++) ids.push(nodes[i].id)
        if (ids.indexOf(selectedNodeId) < 0) selectedNodeId = ids.length ? ids[0] : ""
        if (selectedLinkKey !== "") {
            var ok = false
            GG.links(grade).forEach(function(l) { if (GG.linkKey(l) === selectedLinkKey) ok = true })
            if (!ok) selectedLinkKey = ""
        }
    }
    onNodesChanged: { syncModel(); ensureSelection() }
    onClipIdChanged: { selectedNodeId = ""; selectedLinkKey = ""; ensureSelection(); syncModel(); syncThumbs(); thumbKeyTimer.restart(); Qt.callLater(fit) }

    ListModel { id: nodeModel }
    function syncModel() {
        var want = ({})
        for (var i = 0; i < nodes.length; i++) want[nodes[i].id] = true
        for (var k = nodeModel.count - 1; k >= 0; k--)
            if (!want[nodeModel.get(k).nid]) nodeModel.remove(k)
        var have = ({})
        for (var j = 0; j < nodeModel.count; j++) have[nodeModel.get(j).nid] = true
        for (var n = 0; n < nodes.length; n++)
            if (!have[nodes[n].id]) nodeModel.append({ nid: nodes[n].id })
    }

    // ---------------------------------------------------------------- thumbnails
    // Only the selected clip's grade, only while the Colour tab is visible.
    function syncThumbs() {
        if (!timelineEngine) return
        var want = active && clipId !== ""
        // Node thumbnails are stills: not produced at all while playing (the last still stays shown);
        // pressing pause re-enables them, which refreshes once at the playhead.
        if (want && timelineEngine.playing) {
            if (timelineEngine.gradeNodeThumbsClip() !== "") timelineEngine.setGradeNodeThumbs("", false, 128)
            return
        }
        if (want) {
            thumbsPaused = false
            timelineEngine.setGradeNodeThumbs(clipId, true, 128)
            thumbsOn = true
        } else if (thumbsOn || timelineEngine.gradeNodeThumbsClip() !== "") {
            timelineEngine.setGradeNodeThumbs("", false, 128)
            thumbsOn = false
        }
    }
    onActiveChanged: syncThumbs()
    onTimelineEngineChanged: syncThumbs()
    Component.onDestruction: if (timelineEngine && thumbsOn) timelineEngine.setGradeNodeThumbs("", false, 128)
    // A new atlas is shown only after things settled (300 ms without another one, no control being
    // dragged): one still with the final frame, never the intermediate frames of a rebuild / re-seek.
    Connections {
        target: root.timelineEngine
        function onGradeNodeThumbsChanged(cid, rev) {
            if (cid !== root.clipId) return
            root.pendingThumbRev = rev
            if (root.thumbRev === 0) root.thumbRev = rev          // the very first one: show it at once
            else thumbSettle.restart()
        }
        function onPlayingChanged() { if (root.active && root.clipId !== "") root.syncThumbs() }
    }
    property int pendingThumbRev: 0
    property bool thumbsPaused: false
    Timer {
        id: thumbSettle
        interval: 300
        onTriggered: {
            if (root.ops && root.ops.gestureCount > 0) return      // fixed while dragging; restarted at the end
            if (root.timelineEngine && root.timelineEngine.playing) return
            if (root.pendingThumbRev > root.thumbRev) root.thumbRev = root.pendingThumbRev
        }
    }
    Connections {
        target: root.ops
        function onGestureCountChanged() {
            // While a control is dragged the engine would read an atlas back for every live refresh
            // frame although only the final one is shown: paused (the last still stays), and resumed
            // at the end, which refreshes the paused frame once and posts the final atlas.
            if (root.thumbsOn && root.timelineEngine && !root.timelineEngine.playing) {
                var g = root.ops.gestureCount > 0
                if (g !== root.thumbsPaused) { root.thumbsPaused = g; root.timelineEngine.pauseGradeNodeThumbs(g) }
            }
            if (root.ops.gestureCount <= 0) thumbSettle.restart()
        }
    }

    // ---------------------------------------------------------------- view
    function toWorld(sx, sy) { return Qt.point((sx - panX) / zoom, (sy - panY) / zoom) }
    function toGlobal(wx, wy) { return view.mapToGlobal(wx * zoom + panX, wy * zoom + panY) }
    function setZoomAt(px, py, z) {
        z = Math.max(0.25, Math.min(3, z))
        panX = px - (px - panX) / zoom * z
        panY = py - (py - panY) / zoom * z
        zoom = z
    }
    // Zoom to window: the NODES are centred in the view with room for the pinned Source / Output tabs
    function fit() {
        if (view.width < 40 || view.height < 40) return
        var x0 = 1e9, x1 = -1e9, y0 = 1e9, y1 = -1e9
        for (var id in lay.nodes) {
            var b = lay.nodes[id]
            x0 = Math.min(x0, b.left); x1 = Math.max(x1, b.left + b.w); y0 = Math.min(y0, b.top - 18); y1 = Math.max(y1, b.top + b.h)
        }
        for (var k in klay.mixers) {
            var m = klay.mixers[k]
            x0 = Math.min(x0, m.left); x1 = Math.max(x1, m.left + m.w); y0 = Math.min(y0, m.top - 18); y1 = Math.max(y1, m.top + m.h)
        }
        if (x0 > x1) { x0 = -52; x1 = 52; y0 = -50; y1 = 50 }
        var side = 2 * (GG.TAB_W + 60)                       // Source + Output zones in px (not scaled)
        var z = Math.max(0.25, Math.min(1.4, (view.width - side - 24) / Math.max(1, x1 - x0), (view.height - 48) / Math.max(1, y1 - y0)))
        zoom = z
        panX = view.width / 2 - (x0 + x1) / 2 * z
        panY = view.height / 2 - (y0 + y1) / 2 * z
    }
    // test seams: screen (global) points of a node / port
    function nodeScreenCenter(id) { var b = lay.nodes[id]; return b ? toGlobal(b.x, b.y) : null }
    function portScreen(id, out, port) {
        var p = id === "src" ? lay.src.out : id === "out" ? lay.out.ins[0]
              : (lay.nodes[id] ? (out ? lay.nodes[id].outs[port || 0] : lay.nodes[id].ins[port || 0]) : null)
        return p ? toGlobal(p.x, p.y) : null
    }
    function keyPortScreen(id, out, port) {
        var p = klay.ports[id]
        var q = p ? (out ? p.kout : p.kin[port || 0]) : null
        return q ? toGlobal(q.x, q.y) : null
    }
    function keyMixerScreen(id) { var m = klay.mixers[id]; return m ? toGlobal(m.x, m.y) : null }
    function linkMidScreen(key) {
        for (var i = 0; i < lay.links.length; i++) {
            var l = lay.links[i]
            if (l.key === key) return toGlobal((l.x1 + l.x2) / 2, (l.y1 + l.y2) / 2)
        }
        return null
    }

    // ---------------------------------------------------------------- edits
    function select(id) { selectedNodeId = id; selectedLinkKey = ""; selectedKeyMixer = ""; selectedKeyLink = "" }
    function addSerial(type) {
        if (clipId === "") return
        var id = ops.addNode(type, selectedNodeId)
        if (id !== "") select(id)
    }
    function addAfterSelected(type) { addSerial(type) }
    function addBranch(mixType) {
        if (clipId === "") return
        var id = ops.addBranch(mixType, selectedNodeId)
        if (id !== "") select(id)
    }
    function addSplitter() {
        if (clipId === "") return
        var id = ops.addSplitter(selectedNodeId)
        if (id !== "") select(id)
        else if (GG.isSplitter(selNode)) flash("Select the node the Splitter should follow")
    }
    function toggleSelected() { if (selectedNodeId !== "") ops.toggleNode(selectedNodeId) }
    function flash(msg) { statusText = msg; statusTimer.restart() }
    function deleteSelected() {
        if (selectedKeyLink !== "") { store.removeKeyLink(clipId, selectedKeyLink); selectedKeyLink = ""; return }
        if (selectedKeyMixer !== "") { store.removeKeyMixer(clipId, selectedKeyMixer); selectedKeyMixer = ""; return }
        if (selectedLinkKey !== "") { ops.removeLink(selectedLinkKey); selectedLinkKey = ""; return }
        if (selectedNodeId === "") return
        if (selLocked) { flash("The node is locked"); return }
        var idx = ops.nodeIndex(grade, selectedNodeId)
        var next = nodes.length > 1 ? nodes[idx > 0 ? idx - 1 : 1].id : ""
        ops.removeNode(selectedNodeId)
        selectedNodeId = next
        ensureSelection()
    }
    // the registry's "colour" scope actions (Alt+S / Alt+P / Alt+L / Alt+Y / Ctrl+D)
    function runShortcut(id) {
        if (!active || clipId === "") return
        if (id === "colour_add_serial") addSerial("corrector")
        else if (id === "colour_add_parallel") addBranch("parallel")
        else if (id === "colour_add_layer") addBranch("layer")
        else if (id === "colour_add_splitter") addSplitter()
        else if (id === "colour_toggle_node") toggleSelected()
        else if (id === "colour_delete_node") deleteSelected()
    }
    function toggleLockSelected() {
        if (selectedNodeId !== "") ops.setNodeField(selectedNodeId, "locked", !selLocked, selLocked ? "Unlock node" : "Lock node")
    }
    function zoomBy(f) { setZoomAt(view.width / 2, view.height / 2, zoom * f) }
    function browseLut() { lutDialog.open() }
    // A LUT of the Gallery; nodeId "" = a new node. False (with the reason shown) when it cannot be.
    function putLut(nodeId, file) {
        if (clipId === "") return false
        var id = ops.putLut(nodeId, file)
        if (id === "") flash(ops.lastError || "The track of the clip is locked.")
        else select(id)
        return id !== ""
    }
    function addMedia(path) {
        if (clipId === "") return
        var id = ops.addMedia(path)
        if (id === "") flash(ops.lastError || "The track of the clip is locked.")
        else { select(id); fit() }
    }
    // Track Between: a part of the picture above tracks over the clip
    readonly property bool canBetween: clipId !== "" && !!timelinePanel && timelinePanel.canHaveBetween(clipId)
    function addBetween() {
        if (!canBetween) return
        var id = ops.addBetween()
        if (id === "") flash(ops.lastError || "The track of the clip is locked.")
        else { select(id); fit() }
    }
    function applyLut(path) {
        if (selectedNodeId === "" || path === "") return
        var l = recentLuts.filter(function(x) { return x !== path })
        l.unshift(path)
        recentLuts = l.slice(0, 5)
        ops.setNodeLut(selectedNodeId, path, 1.0)
    }
    // the typed label of the selected node (Node Label...)
    function labelSelected() {
        if (selectedNodeId === "") return
        labelField.text = selNode && selNode.label ? selNode.label : ""
        labelDialog.open()
    }
    readonly property var nodeColors: [
        { name: "Blue", hex: "#3b7dd8" }, { name: "Cyan", hex: "#2ab5c4" }, { name: "Green", hex: "#4caf50" },
        { name: "Yellow", hex: "#d8c13a" }, { name: "Orange", hex: "#e8913b" }, { name: "Red", hex: "#d64545" },
        { name: "Pink", hex: "#d867a8" }, { name: "Purple", hex: "#8e5bd0" } ]

    property alias nodeLabelDialog: labelDialog

    Dialog {
        id: resetDialog
        objectName: "resetGradeDialog"
        title: "Reset grade"
        modal: true
        anchors.centerIn: Overlay.overlay
        standardButtons: Dialog.Yes | Dialog.No
        Text {
            text: root.wholeTimeline ? "Remove the grade of the whole timeline (all nodes)?" : "Remove the whole grade of this clip (all nodes)?"
            color: palette.windowText
        }
        onAccepted: root.ops.resetGrade()
    }

    FileDialog {
        id: lutDialog
        title: "Choose a 3D LUT"
        nameFilters: ["3D LUT (*.cube)", "All files (*)"]
        onAccepted: root.applyLut(decodeURIComponent(selectedFile.toString().replace("file://", "")))
    }

    PictureDialog { id: pictureDialog; onPicked: function(path) { root.addMedia(path) } }

    Dialog {
        id: labelDialog
        objectName: "nodeLabelDialog"
        title: "Node label"
        modal: true
        anchors.centerIn: Overlay.overlay
        standardButtons: Dialog.Ok | Dialog.Cancel
        TextField { id: labelField; objectName: "nodeLabelField"; width: 260; selectByMouse: true
                    onAccepted: labelDialog.accept() }
        onAccepted: root.ops.setNodeField(root.selectedNodeId, "label", labelField.text, "Set node label")
        onOpened: { labelField.forceActiveFocus(); labelField.selectAll() }
    }

    // "Add Node >" of a node's menu: relative to the selected node
    component AddRelativeMenu : Menu {
        title: "Add Node"
        MenuItem { text: "Serial (Alt+S)"; onTriggered: root.addSerial("corrector") }
        MenuItem { text: "Parallel (Alt+P)"; onTriggered: root.addBranch("parallel") }
        MenuItem { text: "Layer (Alt+L)"; onTriggered: root.addBranch("layer") }
        MenuItem { text: "Splitter/Combiner (Alt+Y)"; enabled: !GG.isSplitter(root.selNode); onTriggered: root.addSplitter() }
    }

    // "Composite Mode >" of a corrector or a layer mixer; the current one is ticked
    component CompositeMenu : Menu {
        id: compositeMenu
        title: "Composite Mode"
        Repeater {
            model: GG.BLEND_MODES
            delegate: MenuItem {
                required property string modelData
                required property int index
                text: GG.BLEND_NAMES[index]
                checkable: true
                checked: GG.blendOf(root.selNode) === modelData
                onTriggered: {
                    root.ops.setNodeBlend(root.selectedNodeId, modelData)
                    checked = Qt.binding(function() { return GG.blendOf(root.selNode) === modelData })   // the click broke it
                }
            }
        }
    }

    Menu {
        id: modeMenu
        objectName: "gradeModeMenu"
        Repeater {
            model: [["Clip", false], ["Timeline", true]]
            delegate: MenuItem {
                required property var modelData
                text: modelData[0]
                checkable: true
                checked: root.wholeTimeline === modelData[1]
                onTriggered: {
                    root.wholeTimelinePicked(modelData[1])
                    checked = Qt.binding(function() { return root.wholeTimeline === modelData[1] })   // the click broke it
                }
            }
        }
    }

    // right-click on a corrector / LUT node (acts on the selection)
    property string menuLinkKey: ""
    Menu {
        id: ctxMenu
        width: 290
        objectName: "nodeContextMenu"
        readonly property var sel: root.selNode
        MenuItem { text: "Reset Node Grade"; enabled: !!ctxMenu.sel && !root.selLocked; onTriggered: root.ops.resetNode(root.selectedNodeId) }
        MenuSeparator {}
        MenuItem { text: "Node Label..."; enabled: !!ctxMenu.sel; onTriggered: root.labelSelected() }
        Menu {
            title: "Node Color"
            MenuItem { text: "Default"; onTriggered: root.ops.setNodeField(root.selectedNodeId, "color", "", "Set node color") }
            Repeater {
                model: root.nodeColors
                delegate: MenuItem {
                    required property var modelData
                    text: modelData.name
                    onTriggered: root.ops.setNodeField(root.selectedNodeId, "color", modelData.hex, "Set node color")
                }
            }
        }
        MenuItem { text: root.selLocked ? "Unlock Node" : "Lock Node"; enabled: !!ctxMenu.sel; onTriggered: root.toggleLockSelected() }
        AddRelativeMenu {}
        MenuItem { text: "Delete Node (Shift+Backspace)"; enabled: !!ctxMenu.sel && !root.selLocked; onTriggered: root.deleteSelected() }
        MenuItem { text: ctxMenu.sel && !ctxMenu.sel.enabled ? "Enable Node (Ctrl+D)" : "Disable Node (Ctrl+D)"
                   enabled: !!ctxMenu.sel; onTriggered: root.toggleSelected() }
        MenuSeparator {}
        Menu {
            id: lutMenu
            objectName: "nodeLutMenu"
            title: "LUT"
            enabled: !!ctxMenu.sel && ctxMenu.sel.type === "corrector" && !root.selLocked
            MenuItem { text: "Browse..."; onTriggered: root.browseLut() }
            Repeater {
                model: root.recentLuts
                delegate: MenuItem {
                    required property string modelData
                    text: modelData.split("/").pop()
                    onTriggered: root.applyLut(modelData)
                }
            }
            MenuSeparator {}
            MenuItem { text: "None"; onTriggered: root.ops.setNodeLut(root.selectedNodeId, "") }
        }
        CompositeMenu {
            objectName: "nodeCompositeMenu"
            enabled: !!ctxMenu.sel && ctxMenu.sel.type === "corrector" && !root.selLocked
        }
    }

    // right-click on a mixer
    Menu {
        id: mixerMenu
        width: 290
        objectName: "mixerContextMenu"
        readonly property var sel: root.selNode
        AddRelativeMenu {}
        MenuItem { text: root.selLocked ? "Unlock Node" : "Lock Node"; enabled: !!mixerMenu.sel; onTriggered: root.toggleLockSelected() }
        MenuItem { text: "Delete Node (Shift+Backspace)"; enabled: !!mixerMenu.sel && !root.selLocked; onTriggered: root.deleteSelected() }
        MenuSeparator {}
        MenuItem { text: "Add One Input"; enabled: GG.isMixer(mixerMenu.sel) && !root.selLocked; onTriggered: root.ops.addMixerInput(root.selectedNodeId) }
        MenuItem { text: "Remove One Input"; enabled: !!mixerMenu.sel && !root.selLocked && GG.canRemoveInput(root.grade, root.selectedNodeId)
                   onTriggered: root.ops.removeMixerInput(root.selectedNodeId) }
        CompositeMenu {
            objectName: "mixerCompositeMenu"
            enabled: !!mixerMenu.sel && mixerMenu.sel.type === "layer" && !root.selLocked
        }
        MenuItem { text: "Morph into Layer Mixer Node"; visible: !!mixerMenu.sel && mixerMenu.sel.type === "parallel"
                   height: visible ? implicitHeight : 0; enabled: !root.selLocked; onTriggered: root.ops.morph(root.selectedNodeId, "layer") }
        MenuItem { text: "Morph into Parallel Mixer Node"; visible: !!mixerMenu.sel && mixerMenu.sel.type === "layer"
                   height: visible ? implicitHeight : 0; enabled: !root.selLocked; onTriggered: root.ops.morph(root.selectedNodeId, "parallel") }
    }

    // right-click on a link
    Menu {
        id: linkMenu
        objectName: "linkContextMenu"
        MenuItem { text: "Delete link"; onTriggered: { root.ops.removeLink(root.menuLinkKey); root.menuLinkKey = "" } }
    }

    // right-click on empty canvas
    Menu {
        id: canvasMenu
        objectName: "canvasContextMenu"
        Menu {
            title: "Add Node"
            MenuItem { text: "Corrector"; onTriggered: root.addFreeAt("corrector") }
            MenuItem { text: "Parallel Mixer"; onTriggered: root.addFreeAt("parallel") }
            MenuItem { text: "Layer Mixer"; onTriggered: root.addFreeAt("layer") }
            MenuItem { text: "Splitter"; onTriggered: root.addFreeAt("splitter") }
            MenuItem { text: "Combiner"; onTriggered: root.addFreeAt("combiner") }
            MenuItem { objectName: "addMediaItem"; text: "Media..."; onTriggered: pictureDialog.open() }
            MenuItem { objectName: "addBetweenItem"; text: "Track Between"; enabled: root.canBetween; onTriggered: root.addBetween() }
            MenuItem {
                objectName: "addKeyMixerItem"
                text: "Key Mixer"; enabled: root.nodes.length > 0
                onTriggered: if (root.store && root.clipId !== "") root.selectKeyMixer(root.store.addKeyMixer(root.clipId, root.menuWorld.x, root.menuWorld.y))
            }
        }
        MenuSeparator {}
        MenuItem { text: "Zoom In"; onTriggered: root.zoomBy(1.25) }
        MenuItem { text: "Zoom Out"; onTriggered: root.zoomBy(0.8) }
        MenuItem { text: "Zoom to Window"; onTriggered: root.fit() }
        MenuSeparator {}
        MenuItem { text: "Reset All Grades and Nodes"; enabled: !!root.grade; onTriggered: resetDialog.open() }
        MenuItem { text: "Cleanup Node Graph"; enabled: !!root.grade; onTriggered: root.ops.cleanupGraph() }
    }

    function selectKeyMixer(id) { selectedKeyMixer = id; selectedKeyLink = ""; selectedLinkKey = "" }
    // right-click on a Key Mixer's input: how it joins the inputs above it
    property int menuKeyPort: 0
    property alias keyInputMenuRef: keyInputMenu
    readonly property var menuKeyInput: {
        var p = klay.ports[menuKeyMixer]
        return (p && p.kin[menuKeyPort]) || { mode: "add", invert: false }
    }
    Menu {
        id: keyInputMenu
        objectName: "keyInputMenu"
        function put(prop, v) { root.store.setKeyMixerInput(root.clipId, root.menuKeyMixer, root.menuKeyPort, prop, v) }
        component ModeItem: MenuItem {
            property string mode: ""
            objectName: "keyInput_" + mode
            checkable: true; checked: root.menuKeyInput.mode === mode
            onTriggered: keyInputMenu.put("mode", mode)
        }
        ModeItem { mode: "add"; text: "Add" }
        ModeItem { mode: "subtract"; text: "Subtract" }
        ModeItem { mode: "intersect"; text: "Intersect" }
        MenuSeparator {}
        MenuItem { objectName: "keyInput_invert"; text: "Invert"; checkable: true; checked: root.menuKeyInput.invert
                   onTriggered: keyInputMenu.put("invert", !root.menuKeyInput.invert) }
    }
    // right-click menu of a Key Mixer
    Menu {
        id: keyMixerMenu
        objectName: "keyMixerMenu"
        MenuItem { text: "Add One Input"; onTriggered: root.store.keyMixerInputs(root.clipId, root.menuKeyMixer, 1) }
        MenuItem { text: "Remove One Input"; onTriggered: root.store.keyMixerInputs(root.clipId, root.menuKeyMixer, -1) }
        MenuSeparator {}
        MenuItem { text: "Delete Node"; onTriggered: { root.store.removeKeyMixer(root.clipId, root.menuKeyMixer); root.selectedKeyMixer = "" } }
    }
    Menu {
        id: keyLinkMenu
        objectName: "keyLinkMenu"
        MenuItem { text: "Delete Link"; onTriggered: { root.store.removeKeyLink(root.clipId, root.selectedKeyLink); root.selectedKeyLink = "" } }
    }

    function addFreeAt(type) {
        if (clipId === "") return
        var id = ops.addFree(type, menuWorld.x, menuWorld.y)
        if (id !== "") select(id)
    }

    // the toolbar's "..." menu
    Menu {
        id: moreMenu
        objectName: "nodeMoreMenu"
        MenuItem { text: "Reset grade"; enabled: !!root.grade; onTriggered: resetDialog.open() }
        MenuItem { text: "Cleanup node graph"; enabled: !!root.grade; onTriggered: root.ops.cleanupGraph() }
    }

    // a small drawn toolbar icon
    component ToolIcon : Canvas {
        id: ic
        property string kind: ""
        property color tint: "#d4d7db"
        width: 18; height: 18
        onKindChanged: requestPaint()
        onTintChanged: requestPaint()
        onPaint: {
            var c = getContext("2d"); c.reset()
            c.strokeStyle = tint; c.fillStyle = tint; c.lineWidth = 1.5; c.lineCap = "round"; c.lineJoin = "round"
            if (kind === "pointer") {
                c.beginPath(); c.moveTo(4, 2); c.lineTo(4, 14); c.lineTo(7.5, 11); c.lineTo(10, 16); c.lineTo(12, 15); c.lineTo(9.5, 10); c.lineTo(14, 10); c.closePath(); c.fill()
            } else if (kind === "hand") {
                c.beginPath(); c.moveTo(5, 9); c.lineTo(5, 4); c.moveTo(8, 8); c.lineTo(8, 2.5); c.moveTo(11, 8); c.lineTo(11, 3.5); c.moveTo(14, 9); c.lineTo(14, 6)
                c.moveTo(5, 9); c.lineTo(5, 11); c.lineTo(7.5, 16); c.lineTo(13, 16); c.lineTo(15, 12); c.lineTo(14, 9); c.stroke()
            } else if (kind === "serial") {
                c.strokeRect(3, 2.5, 12, 3.5); c.strokeRect(3, 7.5, 12, 3.5); c.strokeRect(3, 12.5, 12, 3.5)
            } else if (kind === "parallel") {
                c.strokeRect(3, 2.5, 12, 3.5); c.strokeRect(3, 12.5, 12, 3.5)
                c.beginPath(); c.moveTo(9, 6); c.lineTo(9, 12.5); c.stroke()
            } else if (kind === "layer") {
                c.beginPath(); c.moveTo(9, 2.5); c.lineTo(16, 6); c.lineTo(9, 9.5); c.lineTo(2, 6); c.closePath(); c.stroke()
                c.beginPath(); c.moveTo(2, 9.5); c.lineTo(9, 13); c.lineTo(16, 9.5); c.moveTo(2, 13); c.lineTo(9, 16.5); c.lineTo(16, 13); c.stroke()
            } else if (kind === "media") {
                c.strokeRect(2.5, 3.5, 13, 11)
                c.beginPath(); c.arc(6.5, 7, 1.2, 0, 7); c.fill()
                c.beginPath(); c.moveTo(3, 13); c.lineTo(8, 9.5); c.lineTo(10, 11.5); c.lineTo(12.5, 8.5); c.lineTo(15, 11.5); c.stroke()
            } else if (kind === "between") {       // a T between the picture behind and the part in front
                c.strokeRect(2, 3.5, 14, 11)
                c.beginPath(); c.moveTo(4.5, 6.5); c.lineTo(10.5, 6.5); c.moveTo(7.5, 6.5); c.lineTo(7.5, 12); c.stroke()
                c.beginPath(); c.arc(12, 9.6, 1.7, 0, 7); c.fill()
                c.beginPath(); c.moveTo(8.8, 14.5); c.arc(12, 14.5, 3.2, Math.PI, 0); c.closePath(); c.fill()
            } else if (kind === "lock" || kind === "unlock") {
                c.strokeRect(3.5, 8, 11, 7.5)
                c.beginPath()
                if (kind === "lock") c.arc(9, 8, 3.2, Math.PI, 0); else { c.moveTo(5.8, 8); c.arc(9, 4.8, 3.2, Math.PI * 0.95, Math.PI * 1.9) }
                c.stroke()
            } else if (kind === "trash") {
                c.strokeRect(4.5, 6, 9, 10); c.beginPath(); c.moveTo(3, 5); c.lineTo(15, 5); c.moveTo(7, 5); c.lineTo(7, 3); c.lineTo(11, 3); c.lineTo(11, 5)
                c.moveTo(7.5, 8); c.lineTo(7.5, 14); c.moveTo(10.5, 8); c.lineTo(10.5, 14); c.stroke()
            } else if (kind === "more") {
                c.beginPath(); c.arc(3.5, 9, 1.4, 0, 7); c.arc(9, 9, 1.4, 0, 7); c.arc(14.5, 9, 1.4, 0, 7); c.fill()
            } else if (kind === "fit") {
                c.strokeRect(3, 4, 12, 10); c.beginPath(); c.moveTo(1.5, 9); c.lineTo(4.5, 9); c.moveTo(13.5, 9); c.lineTo(16.5, 9); c.stroke()
            } else if (kind === "bypass") {      // the colour circle with stars (bypass all grades)
                var g = c.createLinearGradient(2, 2, 16, 16)
                g.addColorStop(0, "#e5484d"); g.addColorStop(0.5, "#46a758"); g.addColorStop(1, "#3e63dd")
                c.fillStyle = g; c.beginPath(); c.arc(9, 9, 7.5, 0, 7); c.fill()
                c.fillStyle = "white"
                function star(x, y, r) { c.beginPath(); for (var i = 0; i < 10; i++) { var a = -Math.PI / 2 + i * Math.PI / 5, rr = i % 2 ? r * 0.45 : r
                                         c.lineTo(x + rr * Math.cos(a), y + rr * Math.sin(a)) } c.closePath(); c.fill() }
                star(7, 7.5, 3); star(11.5, 11.5, 2.4)
            }
        }
    }
    component TBtn : Rectangle {
        id: tb
        property string icon: ""
        property bool checkedState: false
        property string tip: ""
        signal clicked()
        implicitWidth: 28; implicitHeight: 24
        radius: 4
        enabled: true
        color: checkedState ? "#4a4f56" : (ma.containsMouse && tb.enabled ? "#383c41" : "transparent")
        opacity: tb.enabled ? 1.0 : 0.4
        ToolIcon { anchors.centerIn: parent; kind: tb.icon }
        MouseArea { id: ma; anchors.fill: parent; hoverEnabled: true; onClicked: tb.clicked() }
        ToolTip.visible: ma.containsMouse && tip !== ""
        ToolTip.delay: 500
        ToolTip.text: tip
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 5
        spacing: 4

        Rectangle {
            id: toolbar
            objectName: "nodeToolbar"
            Layout.fillWidth: true
            Layout.preferredHeight: 30
            color: "#2f3236"
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 4
                anchors.rightMargin: 4
                spacing: 2
                TBtn {
                    objectName: "bypassButton"
                    icon: "bypass"
                    checkedState: !!root.grade && !root.grade.enabled
                    enabled: !!root.grade
                    tip: "Bypass all grades"
                    onClicked: root.ops.toggleGrade()
                }
                Rectangle { width: 1; Layout.preferredHeight: 18; color: "#4a4f56"; Layout.leftMargin: 3; Layout.rightMargin: 3 }
                TBtn { objectName: "pointerModeButton"; icon: "pointer"; checkedState: !root.handMode; tip: "Pointer mode"
                       onClicked: root.handMode = false }
                TBtn { objectName: "handModeButton"; icon: "hand"; checkedState: root.handMode; tip: "Hand mode (drag to pan)"
                       onClicked: root.handMode = true }
                Rectangle { width: 1; Layout.preferredHeight: 18; color: "#4a4f56"; Layout.leftMargin: 3; Layout.rightMargin: 3 }
                TBtn { objectName: "addSerialButton"; icon: "serial"; enabled: root.clipId !== ""; tip: "Add Serial node (Alt+S)"
                       onClicked: root.addSerial("corrector") }
                TBtn { objectName: "addParallelButton"; icon: "parallel"; enabled: root.clipId !== ""; tip: "Add Parallel node (Alt+P)"
                       onClicked: root.addBranch("parallel") }
                TBtn { objectName: "addLayerButton"; icon: "layer"; enabled: root.clipId !== ""; tip: "Add Layer node (Alt+L)"
                       onClicked: root.addBranch("layer") }
                TBtn { objectName: "addMediaButton"; icon: "media"; enabled: root.clipId !== ""; tip: "Add a picture (logo, frame, texture) on top"
                       onClicked: pictureDialog.open() }
                TBtn { objectName: "addBetweenButton"; icon: "between"; enabled: root.canBetween
                       tip: "Track Between: a part of this clip in front of the titles and clips on the tracks above"
                       onClicked: root.addBetween() }
                Item {                       // what is graded, a click opens the Clip / Timeline choice
                    id: modeButton
                    objectName: "gradeModeButton"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 24
                    Layout.preferredHeight: 24
                    Rectangle {
                        anchors.centerIn: parent
                        width: Math.min(parent.width, modeRow.implicitWidth + 12); height: 22; radius: 4
                        color: modeMa.containsMouse ? "#383c41" : "transparent"
                        border.width: root.wholeTimeline ? 1 : 0
                        border.color: "#e0a040"
                        Row {
                            id: modeRow
                            anchors.centerIn: parent
                            spacing: 5
                            Text {
                                objectName: "gradeModeText"
                                width: Math.min(implicitWidth, modeButton.width - 12 - modeArrow.width - 5)
                                text: root.clipName !== "" ? root.clipName : "Clip"
                                color: root.wholeTimeline ? "#f0b860" : "#d4d7db"
                                font.pixelSize: 12
                                font.bold: true
                                elide: Text.ElideMiddle
                            }
                            Text { id: modeArrow; text: "\u25be"; color: "#a8acb2"; font.pixelSize: 11; anchors.verticalCenter: parent.verticalCenter }
                        }
                    }
                    MouseArea { id: modeMa; anchors.fill: parent; hoverEnabled: true; onClicked: modeMenu.popup(modeButton, 0, modeButton.height) }
                    ToolTip.visible: modeMa.containsMouse
                    ToolTip.delay: 500
                    ToolTip.text: "Grade the selected clip, or the finished picture of the whole timeline"
                }
                TBtn { objectName: "lockNodeButton"; icon: root.selLocked ? "lock" : "unlock"; enabled: !!root.selNode
                       checkedState: root.selLocked; tip: "Lock / unlock the node"; onClicked: root.toggleLockSelected() }
                TBtn { objectName: "deleteNodeButton"; icon: "trash"; enabled: !!root.selNode && !root.selLocked
                       tip: "Delete node (Shift+Backspace)"; onClicked: root.deleteSelected() }
                Rectangle { width: 1; Layout.preferredHeight: 18; color: "#4a4f56"; Layout.leftMargin: 3; Layout.rightMargin: 3 }
                TBtn { objectName: "fitButton"; icon: "fit"; tip: "Fit the graph to the window"; onClicked: root.fit() }
                Slider {
                    id: zoomSlider
                    objectName: "zoomSlider"
                    Layout.preferredWidth: 70
                    implicitHeight: 20
                    from: 0.25; to: 3
                    value: root.zoom
                    onMoved: root.setZoomAt(view.width / 2, view.height / 2, value)
                    WheelStep { }
                }
                TBtn { objectName: "moreButton"; icon: "more"; tip: "More"; onClicked: moreMenu.popup() }
            }
        }

        Text {
            Layout.fillWidth: true
            visible: root.clipId === ""
            text: "Select a clip to grade it."
            color: "#888888"
            font.pixelSize: 11
        }

        Item {
            id: view
            objectName: "nodeCanvas"
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.clipId !== ""
            clip: true
            focus: true
            activeFocusOnTab: true
            onWidthChanged: if (!viewFitted && width > 40 && height > 40) { viewFitted = true; root.fit() }
            property bool viewFitted: false
            Keys.onDeletePressed: root.deleteSelected()
            Keys.onBackPressed: function(e) { if (!(e.modifiers & Qt.ShiftModifier)) root.deleteSelected() }

            Rectangle { anchors.fill: parent; color: "#1c1e21" }

            // dark grid
            Canvas {
                id: grid
                anchors.fill: parent
                onWidthChanged: requestPaint()
                onHeightChanged: requestPaint()
                onPaint: {
                    var ctx = getContext("2d")
                    ctx.reset()
                    var step = 40 * root.zoom
                    while (step < 14) step *= 2
                    var ox = ((root.panX % step) + step) % step, oy = ((root.panY % step) + step) % step
                    ctx.lineWidth = 1
                    ctx.strokeStyle = "#25282c"
                    ctx.beginPath()
                    for (var x = ox; x < width; x += step) { ctx.moveTo(Math.round(x) + 0.5, 0); ctx.lineTo(Math.round(x) + 0.5, height) }
                    for (var y = oy; y < height; y += step) { ctx.moveTo(0, Math.round(y) + 0.5); ctx.lineTo(width, Math.round(y) + 0.5) }
                    ctx.stroke()
                }
            }

            // links (+ the link being dragged, + the drop target ring)
            Canvas {
                id: links
                objectName: "nodeLinks"
                anchors.fill: parent
                onWidthChanged: requestPaint()
                onHeightChanged: requestPaint()
                onPaint: {
                    var ctx = getContext("2d")
                    ctx.reset()
                    var z = root.zoom, ox = root.panX, oy = root.panY
                    ctx.lineCap = "round"
                    var ls = root.lay.links
                    for (var i = 0; i < ls.length; i++) {
                        var l = ls[i]
                        if (l.key === root.hiddenLinkKey) continue
                        var sel = l.key === root.selectedLinkKey
                        ctx.strokeStyle = sel ? "#ffb04a" : (l.onPath ? "#9ba0a6" : "#4c4f54")
                        ctx.lineWidth = sel ? 3.5 : 2
                        ctx.beginPath()
                        ctx.moveTo(l.x1 * z + ox, l.y1 * z + oy)
                        ctx.lineTo(l.x2 * z + ox, l.y2 * z + oy)
                        ctx.stroke()
                    }
                    // key links (blue) + the one being dragged
                    var kls = root.klay.links
                    for (var ki = 0; ki < kls.length; ki++) {
                        var kl = kls[ki], ksel = kl.key === root.selectedKeyLink
                        ctx.strokeStyle = ksel ? "#ffb04a" : "#3a8ee6"
                        ctx.lineWidth = ksel ? 3.5 : 2
                        ctx.beginPath(); ctx.moveTo(kl.x1 * z + ox, kl.y1 * z + oy); ctx.lineTo(kl.x2 * z + ox, kl.y2 * z + oy); ctx.stroke()
                    }
                    if (root.keyLinkFrom !== "" && root.klay.ports[root.keyLinkFrom]) {
                        var ka = root.klay.ports[root.keyLinkFrom].kout
                        var kex = root.linkEnd.x, key_ = root.linkEnd.y
                        var kt = root.keyLinkTarget
                        var kp = kt && root.klay.ports[kt.id] ? root.klay.ports[kt.id].kin[kt.port] : null
                        if (kp) { kex = kp.x; key_ = kp.y }
                        ctx.strokeStyle = root.keyLinkRefused ? "#e5484d" : "#6fb3ff"
                        ctx.lineWidth = 2.5
                        ctx.setLineDash(root.keyLinkRefused ? [5, 4] : [])
                        ctx.beginPath(); ctx.moveTo(ka.x * z + ox, ka.y * z + oy); ctx.lineTo(kex * z + ox, key_ * z + oy); ctx.stroke()
                        ctx.setLineDash([])
                        if (kp) { ctx.lineWidth = 2; ctx.beginPath(); ctx.arc(kp.x * z + ox, kp.y * z + oy, 9 * z + 2, 0, Math.PI * 2); ctx.stroke() }
                    }
                    if (root.linkInto) {
                        var it = root.linkInto.id === "out" ? root.lay.out : root.lay.nodes[root.linkInto.id]
                        var ip = it ? it.ins[root.linkInto.port] : null
                        var sn = root.linkSource === "" ? null : GG.outPoint(root.lay, root.linkSource)
                        if (ip) {
                            var sp = sn ? sn : root.linkEnd
                            ctx.strokeStyle = root.linkRefused ? "#e5484d" : "#b9e08a"
                            ctx.lineWidth = 2.5
                            ctx.setLineDash(root.linkRefused ? [5, 4] : [])
                            ctx.beginPath(); ctx.moveTo(sp.x * z + ox, sp.y * z + oy); ctx.lineTo(ip.x * z + ox, ip.y * z + oy); ctx.stroke()
                            ctx.setLineDash([])
                            if (sn) { ctx.lineWidth = 2; ctx.beginPath(); ctx.arc(sp.x * z + ox, sp.y * z + oy, 9 * z + 2, 0, Math.PI * 2); ctx.stroke() }
                        }
                    }
                    if (root.linkFrom !== "") {
                        var a = GG.outPoint(root.lay, root.linkFrom)
                        if (a) {
                            var ex = root.linkEnd.x, ey = root.linkEnd.y
                            var t = root.linkTarget
                            var pt = null
                            if (t) pt = t.id === "out" ? root.lay.out.ins[0] : (root.lay.nodes[t.id] ? root.lay.nodes[t.id].ins[t.port] : null)
                            if (pt) { ex = pt.x; ey = pt.y }
                            ctx.strokeStyle = root.linkRefused ? "#e5484d" : "#b9e08a"
                            ctx.lineWidth = 2.5
                            ctx.setLineDash(root.linkRefused ? [5, 4] : [])
                            ctx.beginPath()
                            ctx.moveTo(a.x * z + ox, a.y * z + oy)
                            ctx.lineTo(ex * z + ox, ey * z + oy)
                            ctx.stroke()
                            ctx.setLineDash([])
                            if (pt) {
                                ctx.strokeStyle = root.linkRefused ? "#e5484d" : "#b9e08a"
                                ctx.lineWidth = 2
                                ctx.beginPath(); ctx.arc(pt.x * z + ox, pt.y * z + oy, 9 * z + 2, 0, Math.PI * 2); ctx.stroke()
                            }
                        }
                    }
                }
            }
            function repaint() { grid.requestPaint(); links.requestPaint() }
            Connections {
                target: root
                function onZoomChanged() { view.repaint() }
                function onPanXChanged() { view.repaint() }
                function onPanYChanged() { view.repaint() }
                function onLayChanged() { links.requestPaint() }
                function onSelectedLinkKeyChanged() { links.requestPaint() }
                function onLinkEndChanged() { links.requestPaint() }
                function onLinkFromChanged() { links.requestPaint() }
                function onLinkIntoChanged() { links.requestPaint() }
                function onLinkSourceChanged() { links.requestPaint() }
                function onHiddenLinkKeyChanged() { links.requestPaint() }
                function onLinkRefusedChanged() { links.requestPaint() }
                function onLinkTargetChanged() { links.requestPaint() }
                function onKlayChanged() { links.requestPaint() }
                function onSelectedKeyLinkChanged() { links.requestPaint() }
                function onKeyLinkTargetChanged() { links.requestPaint() }
                function onKeyLinkFromChanged() { links.requestPaint() }
            }

            // everything in world coordinates
            Item {
                id: world
                x: root.panX
                y: root.panY
                scale: root.zoom
                transformOrigin: Item.TopLeft

                // Source / Output tabs
                component Tab : Rectangle {
                    property var geo: null
                    property bool isSource: true
                    visible: !!geo
                    x: geo ? geo.x - geo.w / 2 : 0
                    y: geo ? geo.y - geo.h / 2 : 0
                    width: geo ? geo.w : 0
                    height: geo ? geo.h : 0
                    radius: 7
                    color: "#2a2d31"
                    border.color: "#52575e"
                    Rectangle {
                        width: 10; height: 10; radius: 5
                        color: "#8cc63f"
                        border.color: "#1c1e21"
                        anchors.verticalCenter: parent.verticalCenter
                        x: parent.isSource ? parent.width - 15 : 5
                    }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: -15
                        text: parent.isSource ? "Source" : "Output"
                        color: "#8a8f96"
                        font.pixelSize: 10
                    }
                }
                Tab { objectName: "nodeSourceTab"; geo: root.lay.src; isSource: true }
                Tab { objectName: "nodeOutputTab"; geo: root.lay.out; isSource: false }
                Rectangle {                  // the alpha output: a node's key makes the clip transparent
                    id: alphaTab
                    objectName: "nodeAlphaTab"
                    readonly property var geo: root.klay.alpha || null
                    readonly property bool used: !!geo && root.klay.ports["out"].kin[0].used
                    visible: !!geo
                    x: geo ? geo.x - geo.w / 2 : 0; y: geo ? geo.y - geo.h / 2 : 0
                    width: geo ? geo.w : 0; height: geo ? geo.h : 0
                    radius: 4; color: "#25282c"
                    border.color: used ? "#3a8ee6" : "#454a50"
                    Text { x: -5; anchors.verticalCenter: parent.verticalCenter; text: "\u25b6"; font.pixelSize: 11; color: alphaTab.used ? "#3a8ee6" : "#2a4f78" }
                    Text { anchors.horizontalCenter: parent.horizontalCenter; y: parent.height + 2; text: "Alpha"; color: "#8a8f96"; font.pixelSize: 10 }
                    HoverHandler { id: alphaHover }
                    ToolTip.visible: alphaHover.hovered && root.keyLinkFrom === ""; ToolTip.delay: 500
                    ToolTip.text: "Alpha output: drag the blue square of a node here. Only what that node selects stays visible, the track below shows through the rest."
                }

                Repeater {
                    model: nodeModel
                    delegate: Item {
                        id: nb
                        required property string nid
                        readonly property var b: root.lay.nodes[nid]
                        readonly property var nd: root.nodeMap[nid]
                        readonly property bool mixer: !!b && b.mixer
                        readonly property string type: nd ? nd.type : ""
                        readonly property var channelColors: ["#e5322d", "#27c93f", "#5b68f0"]
                        readonly property bool selected: nid === root.selectedNodeId
                        readonly property bool onPath: !!root.lay.onPath[nid]
                        readonly property bool on: !!nd && nd.enabled
                        readonly property var tools: GG.tools(nd)
                        objectName: "nodeBox_" + nid
                        visible: !!b && !!nd
                        x: b ? b.left : 0
                        y: b ? b.top : 0
                        width: b ? b.w : 0
                        height: b ? b.h : 0
                        z: selected ? 5 : 1
                        opacity: (on ? 1.0 : 0.55) * (onPath ? 1.0 : 0.5)

                        // label above
                        Text {
                            x: 0; y: -16
                            width: parent.width
                            horizontalAlignment: Text.AlignHCenter
                            text: nb.nd ? (nb.nd.label || (nb.nd.type === "lut3d" ? "LUT" : nb.nd.type === "media" ? ((nb.nd.params || {}).location || "Media").split("/").pop() : nb.nd.type === "between" ? "Track Between" : "")) : ""
                            color: "#c4c8cd"
                            font.pixelSize: 11
                            elide: Text.ElideRight
                        }
                        // body
                        Rectangle {
                            anchors.fill: parent
                            radius: 6
                            color: "#25282c"
                            border.width: nb.selected ? 2 : 1
                            border.color: nb.selected ? "#e8743b" : "#454a50"
                        }
                        Canvas {       // a locked node: small padlock top right, above the box
                            visible: !!nb.nd && !!nb.nd.locked
                            objectName: "nodeLockIcon_" + nb.nid
                            x: parent.width - 12; y: -16; width: 12; height: 12
                            onPaint: { var c = getContext("2d"); c.reset(); c.strokeStyle = "#e8b04a"; c.fillStyle = "#e8b04a"; c.lineWidth = 1.3
                                c.fillRect(1.5, 5.5, 9, 6); c.beginPath(); c.arc(6, 5.5, 3, Math.PI, 0); c.stroke() }
                        }
                        // thumbnail
                        Rectangle {
                            visible: !nb.mixer
                            x: 4; y: 4; width: parent.width - 8; height: 54
                            color: "#101214"
                            Image {
                                objectName: "nodeThumb_" + nb.nid
                                anchors.fill: parent
                                fillMode: Image.PreserveAspectCrop
                                cache: false
                                asynchronous: false
                                visible: root.thumbsOn && root.thumbRev > 0
                                source: root.thumbsOn && root.thumbRev > 0
                                        ? "image://nodethumb/" + root.clipId + "/" + nb.nid + "/" + root.thumbRev + "_" + root.thumbKeyRev : ""
                            }
                        }
                        Rectangle { objectName: "nodeColorBar_" + nb.nid; visible: !nb.mixer; x: 4; y: 58; width: parent.width - 8; height: 3
                                    color: nb.nd && nb.nd.color ? nb.nd.color : "#4f7fae" }
                        // bar: number + tool icons
                        Text {
                            visible: !nb.mixer
                            x: 8; y: 62
                            text: root.nodeNumber(nb.nid)
                            color: nb.on ? "#e4e6e8" : "#e0a030"
                            font.pixelSize: 11
                            font.bold: true
                        }
                        Row {
                            visible: !nb.mixer
                            x: 30; y: 63
                            spacing: 4
                            ToolGlyph { visible: nb.tools.wheels; kind: "primaries" }
                            ToolGlyph { visible: nb.tools.mixer; kind: "mixer" }
                            ToolGlyph { visible: nb.tools.curves; kind: "curves" }
                            ToolGlyph { visible: nb.tools.lut; kind: "lut" }
                            ToolGlyph { objectName: "nodeQualIcon_" + nb.nid; kind: "qualifier"
                                        visible: !!root.store && (root.store.revision, root.store.qualifierActive(root.clipId, nb.nid)) }
                            ToolGlyph { objectName: "nodeWinIcon_" + nb.nid; kind: "window"
                                        visible: !!root.store && (root.store.revision, root.store.windowsActive(root.clipId, nb.nid)) }
                            ToolGlyph { objectName: "nodeMaskIcon_" + nb.nid; kind: "mask"
                                        visible: !!root.store && (root.store.revision, root.store.objectMask(root.clipId, nb.nid) !== null) }
                            ToolGlyph { objectName: "nodeFxIcon_" + nb.nid; kind: "fx"
                                        visible: !!root.store && (root.store.revision, root.store.effectsActive(root.clipId, nb.nid)) }
                            ToolGlyph { objectName: "nodeKeyframesIcon_" + nb.nid; kind: "keyed"; visible: !!nb.nd && GK.has(nb.nd.params) }
                        }
                        // key ports (blue): key input triangle, key output square, at the bottom edge
                        Text {
                            objectName: "nodeKeyIn_" + nb.nid
                            visible: !nb.mixer && !!nb.nd && nb.nd.type === "corrector"
                            x: -9; y: nb.height - 13 - height / 2
                            text: "\u25b6"; font.pixelSize: 11
                            color: "#3a8ee6"
                        }
                        Rectangle {
                            objectName: "nodeKeyOut_" + nb.nid
                            visible: !nb.mixer && !!nb.nd && nb.nd.type === "corrector"
                            x: parent.width - 3; y: nb.height - 13 - 4
                            width: 8; height: 8
                            color: "#3a8ee6"
                        }
                        // mixer icon
                        Canvas {
                            visible: nb.mixer
                            anchors.centerIn: parent
                            width: 20; height: 20
                            readonly property string kind: nb.nd ? nb.nd.type : ""
                            onKindChanged: requestPaint()
                            onPaint: {
                                var c = getContext("2d"); c.reset()
                                c.strokeStyle = "#cfd3d8"; c.lineWidth = 1.6
                                if (kind === "layer") {
                                    c.strokeRect(2, 2, 11, 11); c.strokeRect(7, 7, 11, 11)
                                } else if (kind === "splitter" || kind === "combiner") {      // one line and the three channels
                                    var f = kind === "splitter" ? 1 : -1, x0 = 10 - 8 * f, x1 = 10 + 8 * f
                                    c.beginPath(); c.moveTo(x0, 10); c.lineTo(10 - 2 * f, 10); c.stroke()
                                    ;["#e5322d", "#27c93f", "#5b68f0"].forEach(function(col, i) {
                                        c.strokeStyle = col
                                        c.beginPath(); c.moveTo(10 - 2 * f, 10); c.lineTo(x1, 3 + 7 * i); c.stroke()
                                    })
                                } else {
                                    c.beginPath(); c.moveTo(2, 4); c.lineTo(10, 4); c.moveTo(2, 10); c.lineTo(10, 10); c.moveTo(2, 16); c.lineTo(10, 16)
                                    c.moveTo(10, 4); c.lineTo(10, 16); c.moveTo(10, 10); c.lineTo(18, 10); c.stroke()
                                }
                            }
                        }
                        // input triangles (a mixer: one per branch + the empty extra one)
                        Repeater {
                            model: nb.b ? nb.b.ins : []
                            delegate: Text {
                                required property var modelData
                                x: -9
                                y: modelData.y - nb.b.top - height / 2
                                text: "▶"
                                font.pixelSize: 12
                                color: nb.type === "combiner" ? nb.channelColors[modelData.port] : modelData.used || !nb.mixer ? "#8cc63f" : "#4f6b2a"
                                opacity: nb.type === "combiner" && !modelData.used ? 0.5 : 1
                            }
                        }
                        // output square (a splitter: one per channel)
                        Repeater {
                            model: nb.b ? nb.b.outs : []
                            delegate: Rectangle {
                                required property var modelData
                                required property int index
                                x: nb.width - 3; y: modelData.y - (nb.b ? nb.b.top : 0) - 4
                                width: 8; height: 8
                                color: nb.type === "splitter" ? nb.channelColors[index] : "#8cc63f"
                            }
                        }
                    }
                }
            }

            // Key Mixer nodes, in world coordinates like the grade nodes
            Item {
                x: root.panX
                y: root.panY
                scale: root.zoom
                transformOrigin: Item.TopLeft
                Repeater {
                    model: root.klay.mixerIds
                    delegate: Item {
                        id: kmb
                        required property string modelData
                        readonly property var b: root.klay.mixers[modelData]
                        objectName: "keyMixer_" + modelData
                        visible: !!b
                        x: b ? b.left : 0; y: b ? b.top : 0
                        width: b ? b.w : 0; height: b ? b.h : 0
                        Text { x: -20; y: -16; width: parent.width + 40; horizontalAlignment: Text.AlignHCenter
                               text: "Key Mixer"; color: "#c4c8cd"; font.pixelSize: 11 }
                        Rectangle {
                            anchors.fill: parent; radius: 6; color: "#25282c"
                            border.width: kmb.modelData === root.selectedKeyMixer ? 2 : 1
                            border.color: kmb.modelData === root.selectedKeyMixer ? "#e8743b" : "#454a50"
                        }
                        ToolGlyph { anchors.centerIn: parent; anchors.horizontalCenterOffset: 6; width: 16; height: 16; kind: "key" }
                        Repeater {
                            model: kmb.b ? root.klay.ports[kmb.modelData].kin : []
                            delegate: Text {
                                required property var modelData
                                x: -9; y: modelData.y - kmb.b.top - height / 2
                                text: "\u25b6"; font.pixelSize: 11
                                color: modelData.used ? "#3a8ee6" : "#2a4f78"
                                Text {                  // add is the plain case; the others are written out
                                    x: 11; anchors.verticalCenter: parent.verticalCenter
                                    text: (parent.modelData.mode === "subtract" ? "\u2212" : parent.modelData.mode === "intersect" ? "\u00d7" : "")
                                          + (parent.modelData.invert ? "\u25d0" : "")
                                    color: "#9fc6f0"; font.pixelSize: 10
                                }
                            }
                        }
                        Rectangle { x: parent.width - 3; y: parent.height / 2 - 4; width: 8; height: 8; color: "#3a8ee6" }
                    }
                }
            }

            // one-line status over the canvas (refused links)
            Rectangle {
                objectName: "nodeStatus"
                visible: root.linkRefused || root.keyLinkRefused || statusTimer.running
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.top: parent.top
                anchors.topMargin: 6
                width: statusLabel.implicitWidth + 16; height: 22; radius: 4
                color: "#5a1d1f"; border.color: "#e5484d"
                Text { id: statusLabel; anchors.centerIn: parent; text: root.statusText; color: "white"; font.pixelSize: 11 }
            }
            Timer { id: statusTimer; interval: 1800 }

            Text {
                visible: !root.grade && root.clipId !== ""
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 10
                text: "No grade on this clip yet. Add Serial (Alt+S) adds the first corrector node."
                color: "#888888"
                font.pixelSize: 11
            }

            // a LUT dragged from the Gallery: on a node, or on a new one at the end
            DropArea {
                id: lutDrop
                objectName: "lutDrop"
                anchors.fill: parent
                keys: ["gcs-lut"]
                enabled: root.clipId !== ""
                property string over: ""
                function nodeAt(x, y) {
                    var p = root.toWorld(x, y), ns = root.lay.nodes
                    for (var id in ns) {
                        var b = ns[id]
                        if (p.x >= b.left && p.x <= b.left + b.w && p.y >= b.top && p.y <= b.top + b.h) return id
                    }
                    return ""
                }
                onPositionChanged: function(d) { over = nodeAt(d.x, d.y) }
                onExited: over = ""
                onDropped: function(d) { over = ""; root.putLut(nodeAt(d.x, d.y), d.source.lutFile); d.accept() }
                Rectangle {
                    readonly property var b: lutDrop.over !== "" ? root.lay.nodes[lutDrop.over] : null
                    visible: lutDrop.containsDrag
                    x: b ? b.left * root.zoom + root.panX - 3 : 1; y: b ? b.top * root.zoom + root.panY - 3 : 1
                    width: b ? b.w * root.zoom + 6 : parent.width - 2; height: b ? b.h * root.zoom + 6 : parent.height - 2
                    color: "transparent"; radius: 4
                    border.width: 2; border.color: "#e8803a"
                }
                Text {
                    visible: lutDrop.containsDrag
                    anchors { horizontalCenter: parent.horizontalCenter; top: parent.top; topMargin: 8 }
                    text: lutDrop.over !== "" ? "Put the LUT on this node" : "Put the LUT on a new node"
                    color: "#f0c070"; font.pixelSize: 12
                }
            }

            PinchHandler {
                id: pinch
                target: null
                property real startZoom: 1
                onActiveChanged: if (active) startZoom = root.zoom
                onActiveScaleChanged: if (active) root.setZoomAt(centroid.position.x, centroid.position.y, startZoom * activeScale)
            }

            MouseArea {
                id: mouse
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
                hoverEnabled: false
                preventStealing: true
                property string mode: ""              // pan | move | link | relink | click
                property point pressScreen: Qt.point(0, 0)
                property point lastScreen: Qt.point(0, 0)
                property point pressWorld: Qt.point(0, 0)
                property real startX: 0
                property real startY: 0
                property bool moved: false
                property int button: 0
                property var pressHit: null
                readonly property real portR: 10 / root.zoom

                function updateTarget(wp) {
                    root.linkEnd = wp
                    var t = GG.inputAt(root.lay, wp.x, wp.y, portR)
                    var refused = false
                    if (t && root.grade) {
                        var g = JSON.parse(JSON.stringify(root.grade))
                        if (!g.links) g.links = GG.links(g)
                        if (mode === "relink") GG.removeLink(g, root.hiddenLinkKey)
                        var direct = root.linkFrom === "src" && t.id === "out"
                        refused = t.id === GG.outId(root.linkFrom) || direct || GG.wouldCycle(g, root.linkFrom, t.id)
                        if (t.id === "src") t = null
                        if (refused) root.statusText = direct ? "Source cannot be linked straight to Output" : "A link may not create a cycle"
                    } else if (t && !root.grade) {
                        refused = root.linkFrom === "src" && t.id === "out"
                        if (refused) root.statusText = "Source cannot be linked straight to Output"
                    }
                    root.linkTarget = t
                    root.linkRefused = refused
                }

                function updateSource(wp) {
                    root.linkEnd = wp
                    var into = root.linkInto.id, from = GG.outputAt(root.lay, wp.x, wp.y, portR)
                    if (GG.outId(from) === into) from = ""
                    var direct = from === "src" && into === "out"
                    root.linkRefused = from !== "" && (direct || GG.wouldCycle(root.grade || { nodes: [] }, from, into))
                    if (root.linkRefused) root.statusText = direct ? "Source cannot be linked straight to Output" : "A link may not create a cycle"
                    root.linkSource = from
                }

                property string keyLinkMoved: ""        // the key link picked up from its input
                onPressed: function(m) {
                    view.forceActiveFocus()
                    button = m.button
                    pressScreen = Qt.point(m.x, m.y); lastScreen = pressScreen
                    pressWorld = root.toWorld(m.x, m.y)
                    moved = false
                    pressHit = null
                    if (m.button !== Qt.LeftButton || root.handMode) { mode = "pan"; return }
                    var kh = KG.hit(root.klay, pressWorld.x, pressWorld.y, portR)
                    if (kh.kind === "kout") {
                        mode = "klink"; keyLinkMoved = ""; root.keyLinkFrom = kh.id; root.linkEnd = pressWorld; root.keyLinkTarget = null; return
                    } else if (kh.kind === "kin") {
                        var src = ""
                        root.klay.links.forEach(function(l) { if (l.to === kh.id && l.port === kh.port) { src = l.from; keyLinkMoved = l.key } })
                        if (src !== "") { mode = "klink"; root.keyLinkFrom = src; root.linkEnd = pressWorld; root.keyLinkTarget = null; return }
                    } else if (kh.kind === "kmixer") {
                        mode = "kmove"; root.selectKeyMixer(kh.id); pressHit = kh
                        startX = root.klay.mixers[kh.id].x; startY = root.klay.mixers[kh.id].y
                        return
                    } else if (kh.kind === "klink") {
                        mode = "click"; root.selectedKeyLink = kh.key; root.selectedKeyMixer = ""; root.selectedLinkKey = ""
                        return
                    }
                    root.selectedKeyLink = ""; root.selectedKeyMixer = ""
                    var h = GG.hit(root.lay, pressWorld.x, pressWorld.y, portR, root.selectedNodeId)
                    pressHit = h
                    if (h.kind === "out") {
                        mode = "link"; root.linkFrom = h.ref; root.linkEnd = pressWorld; root.linkTarget = null
                    } else if (h.kind === "emptyin") {
                        mode = "rlink"; root.linkEnd = pressWorld; root.linkSource = ""; root.linkInto = { id: h.id, port: h.port }
                        if (h.id !== "out") root.select(h.id)
                    } else if (h.kind === "inport") {
                        mode = "relink"
                        var from = ""
                        root.lay.links.forEach(function(l) { if (l.key === h.key) from = l.ref })
                        root.hiddenLinkKey = h.key; root.linkFrom = from; root.linkEnd = pressWorld; root.linkTarget = null
                    } else if (h.kind === "node") {
                        var locked = root.nodeMap[h.id] && root.nodeMap[h.id].locked
                        mode = locked ? "click" : "move"
                        root.select(h.id)
                        var b = root.lay.nodes[h.id]
                        startX = b.x; startY = b.y
                    } else if (h.kind === "link") {
                        mode = "click"
                        root.selectedLinkKey = h.key
                    } else {
                        mode = "pan"
                        root.selectedLinkKey = ""
                    }
                }
                onPositionChanged: function(m) {
                    var dxs = m.x - pressScreen.x, dys = m.y - pressScreen.y
                    if (!moved && Math.hypot(dxs, dys) > 4) moved = true
                    if (mode === "pan") {
                        if (moved) { root.panX += m.x - lastScreen.x; root.panY += m.y - lastScreen.y }
                    } else if (mode === "move") {
                        if (moved) { root.dragId = pressHit.id; root.dragDx = dxs / root.zoom; root.dragDy = dys / root.zoom }
                    } else if (mode === "kmove") {
                        if (moved) { root.kdragId = pressHit.id; root.kdragDx = dxs / root.zoom; root.kdragDy = dys / root.zoom }
                    } else if (mode === "klink") {
                        var kwp = root.toWorld(m.x, m.y)
                        root.linkEnd = kwp
                        var kt = KG.inputAt(root.klay, kwp.x, kwp.y, portR)
                        var kwhy = kt ? root.store.keyLinkProblem(root.clipId, root.keyLinkFrom, kt.id) : ""
                        root.keyLinkRefused = kwhy !== ""
                        if (kwhy !== "") root.statusText = kwhy
                        root.keyLinkTarget = kt
                    } else if (mode === "rlink") {
                        if (moved) updateSource(root.toWorld(m.x, m.y))
                    } else if (mode === "link" || (mode === "relink" && moved)) {
                        updateTarget(root.toWorld(m.x, m.y))
                    }
                    lastScreen = Qt.point(m.x, m.y)
                }
                onReleased: function(m) {
                    var wp = root.toWorld(m.x, m.y)
                    if (mode === "kmove") {
                        if (moved && root.kdragId !== "") {
                            var kid = root.kdragId, kx = startX + root.kdragDx, ky = startY + root.kdragDy
                            root.kdragId = ""; root.kdragDx = 0; root.kdragDy = 0
                            root.store.moveKeyMixer(root.clipId, kid, kx, ky)
                        }
                    } else if (mode === "klink") {
                        var kt2 = root.keyLinkTarget, kf = root.keyLinkFrom, kr = root.keyLinkRefused
                        root.keyLinkFrom = ""; root.keyLinkTarget = null; root.keyLinkRefused = false
                        if (kr) { root.refusedCount++; statusTimer.restart() }
                        else if (kt2) {
                            if (keyLinkMoved !== kf + "~" + kt2.id + "#" + kt2.port)        // not back where it was
                                root.store.addKeyLink(root.clipId, kf, kt2.id, kt2.port, keyLinkMoved)
                        } else if (keyLinkMoved !== "" && moved) root.store.removeKeyLink(root.clipId, keyLinkMoved)
                        keyLinkMoved = ""
                    } else if (mode === "move") {
                        if (moved && root.dragId !== "") {
                            var id = root.dragId
                            var nx = startX + root.dragDx, ny = startY + root.dragDy
                            root.dragId = ""; root.dragDx = 0; root.dragDy = 0
                            root.ops.moveNodeTo(id, nx, ny)
                        }
                    } else if (mode === "link") {
                        var t = root.linkTarget
                        var from = root.linkFrom
                        var refused = root.linkRefused
                        root.linkFrom = ""; root.linkTarget = null; root.linkRefused = false
                        if (refused) { root.refusedCount++; statusTimer.restart() }
                        else if (t) root.ops.connect(from, t.id, t.port)
                    } else if (mode === "rlink") {
                        var into = root.linkInto, rfrom = root.linkSource, rr = root.linkRefused
                        root.linkInto = null; root.linkSource = ""; root.linkRefused = false
                        if (rr) { root.refusedCount++; statusTimer.restart() }
                        else if (moved && rfrom !== "") root.ops.connect(rfrom, into.id, into.port)
                    } else if (mode === "relink") {
                        var t2 = root.linkTarget
                        var key = root.hiddenLinkKey
                        var refused2 = root.linkRefused
                        root.linkFrom = ""; root.linkTarget = null; root.linkRefused = false; root.hiddenLinkKey = ""
                        if (!moved) {
                            root.selectedLinkKey = key
                        } else if (refused2) { root.refusedCount++; statusTimer.restart() }
                        else if (t2) root.ops.relink(key, t2.id, t2.port)
                        else root.ops.relink(key, "", 0)       // dropped on nothing: detached
                    } else if (mode === "pan" && button === Qt.RightButton && !moved) {
                        var kh2 = KG.hit(root.klay, wp.x, wp.y, portR)
                        var h = GG.hit(root.lay, wp.x, wp.y, portR, root.selectedNodeId)
                        if ((h.kind === "emptyin" || h.kind === "out") && root.nodeMap[h.id]) h = { kind: "node", id: h.id }
                        root.menuLinkKey = ""
                        root.menuWorld = wp
                        if (kh2.kind === "kin" && root.klay.mixers[kh2.id]) {
                            root.selectKeyMixer(kh2.id); root.menuKeyMixer = kh2.id; root.menuKeyPort = kh2.port
                            keyInputMenu.popup()
                        } else if (kh2.kind === "kmixer") {
                            root.selectKeyMixer(kh2.id); root.menuKeyMixer = kh2.id
                            keyMixerMenu.popup()
                        } else if (kh2.kind === "klink") {
                            root.selectedKeyLink = kh2.key
                            keyLinkMenu.popup()
                        } else if (h.kind === "node") {
                            root.select(h.id)
                            var nn = root.nodeMap[h.id]
                            if (GG.isSmall(nn)) mixerMenu.popup(); else ctxMenu.popup()
                        } else if (h.kind === "link") {
                            root.selectedLinkKey = h.key; root.menuLinkKey = h.key
                            linkMenu.popup()
                        } else {
                            canvasMenu.popup()
                        }
                    }
                    mode = ""
                }
                onCanceled: {
                    root.kdragId = ""; root.kdragDx = 0; root.kdragDy = 0; root.keyLinkFrom = ""; root.keyLinkTarget = null; root.keyLinkRefused = false
                    root.dragId = ""; root.dragDx = 0; root.dragDy = 0
                    root.linkFrom = ""; root.linkTarget = null; root.linkRefused = false; root.hiddenLinkKey = ""
                    root.linkInto = null; root.linkSource = ""
                    mode = ""
                }
                onWheel: function(w) {
                    var f = Math.pow(1.0015, w.angleDelta.y)
                    root.setZoomAt(w.x, w.y, root.zoom * f)
                }
            }
        }
    }

    function nodeNumber(id) {
        var i = ops ? ops.nodeIndex(grade, id) : -1
        return i < 0 ? "" : (i < 9 ? "0" : "") + (i + 1)
    }
}
