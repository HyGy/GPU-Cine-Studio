import QtQuick
import VideoEditor 1.0
import "GradeGraph.js" as GG
import "GradeKeys.js" as GK

// Edits of ONE clip's grade entry (Colour tab). Every write is a single
// timelinePanel.setClipGrade() call = one undo step; the live drag path
// (ColourLayout/NodeInspector gestures) uses timelineEngine.setClipGradeLive()
// (the whole grade, one element) and ends in setNodeParams(). Reads the grade fresh from the clip row every
// time (effectsRevision is the dependency bindings should read).
QtObject {
    id: ops

    property var timelinePanel: null
    property string clipId: ""
    readonly property bool wholeTimeline: !!timelinePanel && clipId === timelinePanel.timelineGradeId
    // Number of colour-control drags in progress (NodeInspector): while > 0 the
    // node boxes keep their thumbnails (Resolve: the picture stays fixed).
    property int gestureCount: 0

    // Grade clipboard (Copy / Paste grade on the thumbnail strip): the copied
    // grade entry as JSON text, so every paste is its own deep copy. Node ids
    // stay as copied (they are per clip). Not shared with the system clipboard.
    property string clipboardJson: ""
    readonly property bool hasClipboard: clipboardJson !== ""

    // the copied clip's media: keyframes are in media time (TimelinePanel.gradeOnClip)
    property var clipboardFrom: null
    function copyGradeOf(id) {
        var g = timelinePanel ? timelinePanel.clipGrade(id) : null
        if (!g) return false
        clipboardFrom = timelinePanel.clipMedia(id)
        clipboardJson = JSON.stringify(g)
        return true
    }

    // The clipboard grade onto every clip of `ids`: ONE undo step.
    function pasteGrade(ids) {
        if (!hasClipboard || !timelinePanel || !ids || !ids.length) return 0
        return timelinePanel.setClipsGradeFrom(ids, JSON.parse(clipboardJson), ids.length > 1 ? "Paste grade (" + ids.length + " clips)" : "Paste grade", clipboardFrom)
    }

    // Removes the grade of every clip in `ids` that has one: ONE undo step.
    function removeGrades(ids) {
        if (!timelinePanel || !ids) return 0
        var graded = ids.filter(function(id) { return timelinePanel.clipGrade(id) !== null })
        if (!graded.length) return 0
        return timelinePanel.setClipsGrade(graded, null, graded.length > 1 ? "Remove grade (" + graded.length + " clips)" : "Remove grade")
    }

    // The clip's grade entry or null.
    function grade() {
        if (!timelinePanel || clipId === "") return null
        return timelinePanel.clipGrade(clipId)
    }

    function nodeIndex(g, nodeId) {
        if (!g) return -1
        for (var i = 0; i < g.nodes.length; i++) if (g.nodes[i].id === nodeId) return i
        return -1
    }

    function node(nodeId) {
        var g = grade()
        var i = nodeIndex(g, nodeId)
        return i < 0 ? null : g.nodes[i]
    }

    // "n1", "n2", ... unique within the clip's grade.
    function newNodeId(g) {
        var max = 0
        if (g) for (var i = 0; i < g.nodes.length; i++) {
            var m = /^n(\d+)$/.exec(g.nodes[i].id)
            if (m) max = Math.max(max, parseInt(m[1]))
        }
        return "n" + (max + 1)
    }

    function write(g, label) {
        return timelinePanel.setClipGrade(clipId, g, label)
    }

    // One graph edit = one undo step. fn(g) changes the (private) grade copy
    // and returns true or a reason; the result must pass the engine's graph
    // rules (GG.valid) or nothing is written. The grade is created when absent.
    // Returns true when written.
    property string lastError: ""
    function edit(label, fn) {
        if (!timelinePanel || clipId === "") return false
        var g = grade() || { id: "grade", type: "grade", enabled: true, nodes: [] }
        var r = fn(g)
        if (r !== true) { lastError = typeof r === "string" ? r : "no change"; return false }
        GG.keepLast(g)
        var why = GG.valid(g)
        if (why !== "") { console.warn("GradeOps: refused an invalid graph:", why); lastError = why; return false }
        lastError = ""
        write(g.nodes.length ? g : null, label)
        return true
    }

    // Adds a serial node after afterId ("" = before Output). type: "corrector"
    // | "lut3d". Returns the new id ("" when refused).
    function addNode(type, afterId) {
        var id = ""
        edit(type === "lut3d" ? "Add LUT node" : "Add corrector node", function(g) {
            var n = GG.addSerial(g, afterId || "", type)
            id = n ? n.id : ""
            return !!n
        })
        return id
    }

    // Alt+P / Alt+L: a branch + mixer. Returns the new corrector's id.
    function addBranch(mixType, selId) {
        var id = ""
        edit(mixType === "layer" ? "Add layer node" : "Add parallel node", function(g) {
            var r = GG.addBranch(g, selId || "", mixType)
            id = r && r.node ? r.node.id : ""
            return !!id
        })
        return id
    }

    // Alt+Y: Splitter -> three correctors -> Combiner. Returns the red channel's corrector.
    function addSplitter(selId) {
        var id = ""
        edit("Add Splitter/Combiner nodes", function(g) {
            var n = GG.addSplitter(g, selId || "")
            id = n ? n.id : ""
            return !!n
        })
        return id
    }

    // A picture on top of the graded one. Returns the Media node's id.
    function addMedia(path) {
        var id = ""
        edit("Add Media node", function(g) { id = GG.addMedia(g, path).id; return true })
        return id
    }

    // Cuts a part of the picture out, to lie above tracks over the clip. Returns its id, or the
    // one the grade has already.
    function addBetween() {
        var had = GG.betweenOf(grade()), id = ""
        if (had) return had.id
        edit("Add Track Between node", function(g) { id = GG.addBetween(g).id; return true })
        return id
    }

    // Right-click "Add Node": a node at the world point (x, y), linked to nothing.
    function addFree(type, x, y) {
        var id = ""
        edit(type === "layer" ? "Add layer node" : type === "parallel" ? "Add parallel node"
             : type === "splitter" ? "Add splitter node" : type === "combiner" ? "Add combiner node" : "Add corrector node", function(g) {
            var n = GG.addFree(g, type, x, y)
            id = n ? n.id : ""
            return !!n
        })
        return id
    }

    function cleanupGraph() {
        return edit("Cleanup node graph", function(g) { return GG.cleanup(g) })
    }

    function addMixerInput(nodeId) {
        return edit("Add mixer input", function(g) { return GG.addInput(g, nodeId) })
    }

    function removeMixerInput(nodeId) {
        return edit("Remove mixer input", function(g) { return GG.removeInput(g, nodeId) })
    }

    // A plain field of the node itself (label / color / locked / enabled), not a grade param.
    function setNodeField(nodeId, field, value, label) {
        return edit(label, function(g) {
            var n = GG.nodeById(g, nodeId)
            if (!n) return false
            n[field] = value
            return true
        })
    }

    function isLocked(nodeId) {
        var n = node(nodeId)
        return !!n && !!n.locked
    }

    // Composite Mode of a corrector (over its own input) or of a layer mixer.
    function setNodeBlend(nodeId, mode) {
        return edit("Set composite mode", function(g) { return GG.setBlend(g, nodeId, mode) })
    }

    // The node's LUT (corrector: params.lut / lutIntensity; the engine graph
    // gets a lut3d behind it, ClipEffects::gradeGraphJson). "" = none.
    function setNodeLut(nodeId, path, intensity) {
        return edit(path === "" ? "Remove LUT" : "Set LUT", function(g) {
            var n = GG.nodeById(g, nodeId)
            if (!n || n.type !== "corrector" || n.locked) return false
            var p = ({})
            for (var k in (n.params || {})) if (k !== "lut" && k !== "lutIntensity") p[k] = n.params[k]
            if (path !== "") { p["lut"] = path; p["lutIntensity"] = intensity === undefined ? 1.0 : intensity }
            n.params = p
            return true
        })
    }

    // A LUT from the Gallery on a node. nodeId "" = on a new node at the end.
    // Returns the node's id, "" when refused (a mixer, a locked node).
    function putLut(nodeId, path) {
        var id = ""
        edit("Set LUT", function(g) {
            var n = nodeId === "" ? GG.addSerial(g, "", "corrector") : GG.nodeById(g, nodeId)
            if (!n || n.locked || (n.type !== "corrector" && n.type !== "lut3d")) return "A LUT can be put on a corrector node that is not locked."
            var p = {}
            for (var k in (n.params || {})) p[k] = n.params[k]
            if (n.type === "lut3d") p["lut-file"] = path
            else { p["lut"] = path; p["lutIntensity"] = 1.0 }
            n.params = p
            id = n.id
            return true
        })
        return id
    }

    // The automatic colour's node: a corrector with nothing but a LUT of the
    // project that a model made, right before nodeId. "" = there is none.
    function autoNodeBefore(nodeId) {
        var g = grade(), from = []
        if (!g) return ""
        GG.links(g).forEach(function(l) { if (l.to === nodeId && !(l.port > 0)) from.push(l.from) })
        var n = from.length === 1 ? GG.nodeById(g, from[0]) : null
        return isAutoNode(n) ? n.id : ""
    }
    function isAutoNode(n) {
        if (!n || n.type !== "corrector" || n.locked || !n.enabled) return false
        for (var k in (n.params || {})) if (k !== "lut" && k !== "lutIntensity") return false
        return !!(n.params && n.params.lut && Luts.byFile(n.params.lut).method)
    }
    function autoNodeWith(path) {
        var g = grade()
        var n = g ? g.nodes.filter(function(x) { return isAutoNode(x) && x.params.lut === path })[0] : null
        return n ? n.id : ""
    }
    // Its LUT is replaced, or (autoId "") the node is made; nodeId "" = in a grade
    // without nodes. One undo step.
    function putAutoLut(nodeId, autoId, path, name) {
        return edit(name, function(g) {
            var n = autoId !== "" ? GG.nodeById(g, autoId) : nodeId === "" ? GG.addSerial(g, "", "corrector") : GG.addBefore(g, nodeId, "corrector")
            if (!n || n.locked) return false
            n.params = { lut: path, lutIntensity: 1.0 }
            n.label = name
            return true
        })
    }

    function removeNode(nodeId) {
        return edit("Remove node", function(g) { return GG.removeNode(g, nodeId) })
    }

    function moveNodeTo(nodeId, x, y) {
        return edit("Move node", function(g) {
            var n = GG.nodeById(g, nodeId)
            if (!n || n.locked) return false
            GG.materialize(g)
            n.x = Math.round(x); n.y = Math.round(y)
            return true
        })
    }

    // from -> to:port (replaces the link on that input). Refused on a cycle.
    function connect(from, to, port) {
        return edit("Link nodes", function(g) {
            GG.materialize(g)
            return GG.connect(g, from, to, port)
        })
    }

    // Moves the input end of the link `key` to to:port, or detaches it (to == "").
    function relink(key, to, port) {
        return edit(to === "" ? "Remove link" : "Move link", function(g) {
            GG.materialize(g)
            var old = null
            GG.links(g).forEach(function(l) { if (GG.linkKey(l) === key) old = l })
            if (!old) return false
            var from = GG.outRef(old)
            var gone = GG.removeLink(g, key)
            if (to === "" || gone !== true) return gone
            var r = GG.connect(g, from, to, port)
            return r
        })
    }

    function removeLink(key) {
        return edit("Remove link", function(g) { GG.materialize(g); return GG.removeLink(g, key) })
    }

    function morph(nodeId, type) {
        return edit(type === "layer" ? "Morph into Layer mixer" : "Morph into Parallel mixer",
                    function(g) { return GG.morph(g, nodeId, type) })
    }

    function resetNode(nodeId) {
        return edit("Reset node", function(g) { return GG.resetNode(g, nodeId) })
    }

    // The Primaries palette of a node back to neutral (its three pages share the
    // params): curves, qualifier, windows, key and LUT stay. One undo step.
    readonly property var primaries: /^((lift|gamma|gain|offset|log-shadow|log-midtone|log-highlight)-(master|r|g|b)|(lift|gamma|gain)-y|temperature|tint|contrast|pivot|mid-detail|log-(low|high)-range|color-boost|shadows|highlights|saturation|hue|lum-mix)$/
    function resetPrimaries(nodeId) { return dropParams(nodeId, primaries, "Reset Primaries") }
    function resetMixer(nodeId) { return dropParams(nodeId, /^(mix|mono)-/, "Reset RGB Mixer") }
    function dropParams(nodeId, which, label) {
        return edit(label, function(g) {
            var n = GG.nodeById(g, nodeId), p = {}, any = false
            if (!n || n.locked) return false
            for (var k in (n.params || {})) if (which.test(k)) any = true; else p[k] = n.params[k]
            n.params = p
            return any
        })
    }

    function toggleNode(nodeId) {
        var g = grade()
        var i = nodeIndex(g, nodeId)
        if (i < 0 || GG.isSplitter(g.nodes[i]) || GG.isCombiner(g.nodes[i])) return      // no picture of their own to turn off
        g.nodes[i].enabled = !g.nodes[i].enabled
        write(g, g.nodes[i].enabled ? "Turn node on" : "Turn node off")
    }

    function toggleGrade() {
        var g = grade()
        if (!g) return
        g.enabled = !g.enabled
        write(g, g.enabled ? "Turn grade on" : "Turn grade off")
    }

    function resetGrade() {
        if (grade()) write(null, "Reset grade")
    }

    // Sets several params of one node in one undo step. `inScope`: the
    // caller already opened an undo scope (a drag gesture) - then only the
    // write happens and the caller commits. `when` (GradeKeyframes.when()): numbers
    // of a track with keyframes go into its keyframes.
    function setNodeParams(nodeId, params, label, when) {
        var g = grade()
        var i = nodeIndex(g, nodeId)
        if (i < 0 || g.nodes[i].locked) return false
        if (!g.nodes[i].params) g.nodes[i].params = {}
        if (when) g.nodes[i].params = GK.write(g.nodes[i].params, params, when)
        else for (var k in params) g.nodes[i].params[k] = params[k]
        return write(g, label || "Adjust grade")
    }

    function setNodeParam(nodeId, param, value, label) {
        var p = {}
        p[param] = value
        return setNodeParams(nodeId, p, label)
    }
}
