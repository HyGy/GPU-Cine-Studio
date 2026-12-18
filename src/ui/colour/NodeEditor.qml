import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "GradeGraph.js" as GG

// The grade's node graph (Colour tab, bottom left): a free canvas like
// Resolve's. Source / Output tabs at the two edges, corrector and LUT nodes
// (thumbnail of the node's output, number + tool icons), mixer nodes
// (parallel / layer: one green input per branch plus an empty extra one) and
// straight grey links.
//   - drag a box = move it (x/y saved on release, one undo step)
//   - drag from an output square to an input triangle = new link (replaces
//     the link on that input); a cycle is refused (red line)
//   - drag the input end of a link away = detach / re-attach it
//   - click a link = select it, Delete removes it (or the selected node)
//   - pan: middle/right drag or drag on empty space (touch too), zoom: wheel
//     or pinch, "Fit"
//   - Alt+S serial / Alt+P parallel / Alt+L layer node, Ctrl+D enable (the
//     registry's "colour" scope, run through runShortcut()), right-click menu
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
    property string selectedNodeId: ""
    property string selectedLinkKey: ""
    property alias resetDialog: resetDialog
    property alias contextMenu: ctxMenu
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
    property string hiddenLinkKey: ""       // the link whose end is being dragged
    property point linkEnd: Qt.point(0, 0)  // world
    property var linkTarget: null           // {id, port} under the drag, or null
    property bool linkRefused: false
    property int refusedCount: 0
    property string statusText: ""
    // node thumbnails (image://nodethumb/<clip>/<node>/<rev>)
    property int thumbRev: 0
    property bool thumbsOn: false

    readonly property var lay: GG.layout(grade, dragId === "" ? null : { id: dragId, dx: dragDx, dy: dragDy })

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
    onClipIdChanged: { selectedNodeId = ""; selectedLinkKey = ""; ensureSelection(); syncModel(); syncThumbs(); Qt.callLater(fit) }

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
        if (want) {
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
    Connections {
        target: root.timelineEngine
        function onGradeNodeThumbsChanged(cid, rev) { if (cid === root.clipId) root.thumbRev = rev }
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
    function fit() {
        if (view.width < 40 || view.height < 40) return
        var b = lay.bounds
        if (!b || b.w <= 0) return
        var z = Math.max(0.25, Math.min(1.4, (view.width - 48) / b.w, (view.height - 48) / b.h))
        zoom = z
        panX = (view.width - b.w * z) / 2 - b.x * z
        panY = (view.height - b.h * z) / 2 - b.y * z
    }
    // test seams: screen (global) points of a node / port
    function nodeScreenCenter(id) { var b = lay.nodes[id]; return b ? toGlobal(b.x, b.y) : null }
    function portScreen(id, out, port) {
        var p = id === "src" ? lay.src.out : id === "out" ? lay.out.ins[0]
              : (lay.nodes[id] ? (out ? lay.nodes[id].out : lay.nodes[id].ins[port || 0]) : null)
        return p ? toGlobal(p.x, p.y) : null
    }
    function linkMidScreen(key) {
        for (var i = 0; i < lay.links.length; i++) {
            var l = lay.links[i]
            if (l.key === key) return toGlobal((l.x1 + l.x2) / 2, (l.y1 + l.y2) / 2)
        }
        return null
    }

    // ---------------------------------------------------------------- edits
    function select(id) { selectedNodeId = id; selectedLinkKey = "" }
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
    function toggleSelected() { if (selectedNodeId !== "") ops.toggleNode(selectedNodeId) }
    function deleteSelected() {
        if (selectedLinkKey !== "") { ops.removeLink(selectedLinkKey); selectedLinkKey = ""; return }
        if (selectedNodeId === "") return
        var idx = ops.nodeIndex(grade, selectedNodeId)
        var next = nodes.length > 1 ? nodes[idx > 0 ? idx - 1 : 1].id : ""
        ops.removeNode(selectedNodeId)
        selectedNodeId = next
        ensureSelection()
    }
    // the registry's "colour" scope actions (Alt+S / Alt+P / Alt+L / Ctrl+D)
    function runShortcut(id) {
        if (!active || clipId === "") return
        if (id === "colour_add_serial") addSerial("corrector")
        else if (id === "colour_add_parallel") addBranch("parallel")
        else if (id === "colour_add_layer") addBranch("layer")
        else if (id === "colour_toggle_node") toggleSelected()
    }

    Dialog {
        id: resetDialog
        objectName: "resetGradeDialog"
        title: "Reset grade"
        modal: true
        anchors.centerIn: Overlay.overlay
        standardButtons: Dialog.Yes | Dialog.No
        Text {
            text: "Remove the whole grade of this clip (all nodes)?"
            color: palette.windowText
        }
        onAccepted: root.ops.resetGrade()
    }

    Menu {
        id: addMenu
        objectName: "addNodeMenu"
        MenuItem { text: "Serial node (Alt+S)"; onTriggered: root.addSerial("corrector") }
        MenuItem { text: "Parallel node (Alt+P)"; onTriggered: root.addBranch("parallel") }
        MenuItem { text: "Layer node (Alt+L)"; onTriggered: root.addBranch("layer") }
        MenuItem { text: "LUT node (3D LUT)"; onTriggered: root.addSerial("lut3d") }
    }

    // right-click menu: on a node, on a link, or on the canvas (acts on the selection)
    property string menuLinkKey: ""
    Menu {
        id: ctxMenu
        objectName: "nodeContextMenu"
        readonly property var sel: root.nodeMap[root.selectedNodeId]
        readonly property bool isMixer: !!sel && (sel.type === "layer" || sel.type === "parallel")
        MenuItem { text: "Delete link"; visible: root.menuLinkKey !== ""; height: visible ? implicitHeight : 0
                   onTriggered: { root.ops.removeLink(root.menuLinkKey); root.menuLinkKey = "" } }
        MenuItem { text: "Add serial node (Alt+S)"; onTriggered: root.addSerial("corrector") }
        MenuItem { text: "Add parallel node (Alt+P)"; onTriggered: root.addBranch("parallel") }
        MenuItem { text: "Add layer node (Alt+L)"; onTriggered: root.addBranch("layer") }
        MenuItem { text: "Add LUT node"; onTriggered: root.addSerial("lut3d") }
        MenuSeparator {}
        MenuItem { text: ctxMenu.sel && !ctxMenu.sel.enabled ? "Enable node (Ctrl+D)" : "Disable node (Ctrl+D)"
                   enabled: !!ctxMenu.sel; onTriggered: root.toggleSelected() }
        MenuItem { text: "Morph into Layer mixer"; visible: ctxMenu.isMixer && ctxMenu.sel.type === "parallel"
                   height: visible ? implicitHeight : 0; onTriggered: root.ops.morph(root.selectedNodeId, "layer") }
        MenuItem { text: "Morph into Parallel mixer"; visible: ctxMenu.isMixer && ctxMenu.sel.type === "layer"
                   height: visible ? implicitHeight : 0; onTriggered: root.ops.morph(root.selectedNodeId, "parallel") }
        MenuItem { text: "Reset node"; enabled: !!ctxMenu.sel; onTriggered: root.ops.resetNode(root.selectedNodeId) }
        MenuItem { text: "Delete node"; enabled: !!ctxMenu.sel; onTriggered: root.deleteSelected() }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 5
        spacing: 4

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 26
            color: "#3d3d3d"
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 4
                spacing: 6
                Text {
                    text: "Nodes"
                    color: "white"
                    font.pixelSize: 13
                    font.bold: true
                }
                Text {
                    Layout.fillWidth: true
                    text: root.clipName
                    color: "#aaaaaa"
                    font.pixelSize: 11
                    elide: Text.ElideMiddle
                }
                Switch {
                    id: gradeSwitch
                    objectName: "gradeSwitch"
                    visible: !!root.grade
                    text: "Grade"
                    checked: root.grade ? root.grade.enabled : false
                    font.pixelSize: 11
                    implicitHeight: 22
                    onToggled: root.ops.toggleGrade()
                }
                Button {
                    objectName: "fitButton"
                    text: "Fit"
                    implicitWidth: 40; implicitHeight: 22
                    font.pixelSize: 11
                    onClicked: root.fit()
                }
                Button {
                    objectName: "addCorrectorButton"
                    text: "+"
                    enabled: root.clipId !== ""
                    implicitWidth: 28; implicitHeight: 22
                    font.pixelSize: 13
                    ToolTip.visible: hovered
                    ToolTip.text: "Add a serial corrector node after the selected one (Alt+S)"
                    onClicked: root.addSerial("corrector")
                }
                Button {
                    objectName: "addMenuButton"
                    text: "Add ▾"
                    enabled: root.clipId !== ""
                    implicitHeight: 22
                    font.pixelSize: 11
                    onClicked: addMenu.popup(x, y + height)
                }
                Button {
                    objectName: "resetGradeButton"
                    text: "Reset grade"
                    enabled: !!root.grade
                    implicitHeight: 22
                    font.pixelSize: 11
                    onClicked: resetDialog.open()
                }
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
            Keys.onBackPressed: root.deleteSelected()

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
                    if (!ls.length && root.nodes.length === 0 && root.clipId !== "") {
                        ctx.strokeStyle = "#3d4045"; ctx.lineWidth = 2; ctx.setLineDash([6, 6])
                        ctx.beginPath()
                        ctx.moveTo(root.lay.src.out.x * z + ox, root.lay.src.out.y * z + oy)
                        ctx.lineTo(root.lay.out.ins[0].x * z + ox, root.lay.out.ins[0].y * z + oy)
                        ctx.stroke(); ctx.setLineDash([])
                    }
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
                    if (root.linkFrom !== "") {
                        var a = root.linkFrom === "src" ? root.lay.src.out : (root.lay.nodes[root.linkFrom] ? root.lay.nodes[root.linkFrom].out : null)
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
                function onHiddenLinkKeyChanged() { links.requestPaint() }
                function onLinkRefusedChanged() { links.requestPaint() }
                function onLinkTargetChanged() { links.requestPaint() }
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

                Repeater {
                    model: nodeModel
                    delegate: Item {
                        id: nb
                        required property string nid
                        readonly property var b: root.lay.nodes[nid]
                        readonly property var nd: root.nodeMap[nid]
                        readonly property bool mixer: !!b && b.mixer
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
                            text: nb.nd ? (nb.nd.label || (nb.nd.type === "lut3d" ? "LUT" : "")) : ""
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
                            border.color: nb.selected ? "#e0553a" : "#454a50"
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
                                        ? "image://nodethumb/" + root.clipId + "/" + nb.nid + "/" + root.thumbRev : ""
                            }
                        }
                        Rectangle { visible: !nb.mixer; x: 4; y: 59; width: parent.width - 8; height: 2; color: "#4f7fae" }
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
                            x: parent.width - width - 8; y: 63
                            spacing: 4
                            Row {      // primaries: three level bars
                                visible: nb.tools.wheels
                                spacing: 1
                                Repeater { model: [6, 10, 8]; delegate: Rectangle { required property int modelData; width: 2; height: modelData; y: 10 - modelData; color: "#cfd3d8" } }
                            }
                            Canvas {   // curves: a small S
                                visible: nb.tools.curves
                                width: 12; height: 12
                                onPaint: { var c = getContext("2d"); c.reset(); c.strokeStyle = "#cfd3d8"; c.lineWidth = 1.5
                                    c.beginPath(); c.moveTo(1, 11); c.bezierCurveTo(5, 11, 7, 1, 11, 1); c.stroke() }
                            }
                            Text { visible: nb.tools.lut; text: "LUT"; color: "#cfd3d8"; font.pixelSize: 9; font.bold: true }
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
                                color: modelData.used || !nb.mixer ? "#8cc63f" : "#4f6b2a"
                            }
                        }
                        // output square
                        Rectangle {
                            x: parent.width - 3; y: (nb.b ? nb.b.out.y - nb.b.top : 0) - 4
                            width: 8; height: 8
                            color: "#8cc63f"
                        }
                    }
                }
            }

            // one-line status over the canvas (refused links)
            Rectangle {
                objectName: "nodeStatus"
                visible: root.linkRefused || statusTimer.running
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
                text: "No grade on this clip yet. Press + (or Alt+S) to add a corrector node."
                color: "#888888"
                font.pixelSize: 11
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
                        refused = t.id === root.linkFrom || GG.wouldCycle(g, root.linkFrom, t.id)
                        if (t.id === "src") t = null
                    } else if (t && !root.grade) {
                        refused = false
                    }
                    root.linkTarget = t
                    root.linkRefused = refused
                    if (refused) root.statusText = "A link may not create a cycle"
                }

                onPressed: function(m) {
                    view.forceActiveFocus()
                    button = m.button
                    pressScreen = Qt.point(m.x, m.y); lastScreen = pressScreen
                    pressWorld = root.toWorld(m.x, m.y)
                    moved = false
                    pressHit = null
                    if (m.button !== Qt.LeftButton) { mode = "pan"; return }
                    var h = GG.hit(root.lay, pressWorld.x, pressWorld.y, portR, root.selectedNodeId)
                    pressHit = h
                    if (h.kind === "out") {
                        mode = "link"; root.linkFrom = h.id; root.linkEnd = pressWorld; root.linkTarget = null
                    } else if (h.kind === "inport") {
                        mode = "relink"
                        var from = ""
                        root.lay.links.forEach(function(l) { if (l.key === h.key) from = l.from })
                        root.hiddenLinkKey = h.key; root.linkFrom = from; root.linkEnd = pressWorld; root.linkTarget = null
                    } else if (h.kind === "node") {
                        mode = "move"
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
                    } else if (mode === "link" || (mode === "relink" && moved)) {
                        updateTarget(root.toWorld(m.x, m.y))
                    }
                    lastScreen = Qt.point(m.x, m.y)
                }
                onReleased: function(m) {
                    var wp = root.toWorld(m.x, m.y)
                    if (mode === "move") {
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
                        var h = GG.hit(root.lay, wp.x, wp.y, portR, root.selectedNodeId)
                        root.menuLinkKey = ""
                        if (h.kind === "node") root.select(h.id)
                        else if (h.kind === "link") { root.selectedLinkKey = h.key; root.menuLinkKey = h.key }
                        ctxMenu.popup()
                    }
                    mode = ""
                }
                onCanceled: {
                    root.dragId = ""; root.dragDx = 0; root.dragDy = 0
                    root.linkFrom = ""; root.linkTarget = null; root.linkRefused = false; root.hiddenLinkKey = ""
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
