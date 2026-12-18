import QtQuick

// Edits of ONE clip's grade entry (Colour tab). Every write is a single
// timelinePanel.setClipGrade() call = one undo step; the live drag path
// (ColourLayout/NodeInspector gestures) uses timelineEngine.setClipGradeLive()
// (the whole grade, one element) and ends in setNodeParams(). Reads the grade fresh from the clip row every
// time (effectsRevision is the dependency bindings should read).
QtObject {
    id: ops

    property var timelinePanel: null
    property string clipId: ""

    // Grade clipboard (Copy / Paste grade on the thumbnail strip): the copied
    // grade entry as JSON text, so every paste is its own deep copy. Node ids
    // stay as copied (they are per clip). Not shared with the system clipboard.
    property string clipboardJson: ""
    readonly property bool hasClipboard: clipboardJson !== ""

    function copyGradeOf(id) {
        var g = timelinePanel ? timelinePanel.clipGrade(id) : null
        if (!g) return false
        clipboardJson = JSON.stringify(g)
        return true
    }

    // The clipboard grade onto every clip of `ids`: ONE undo step.
    function pasteGrade(ids) {
        if (!hasClipboard || !timelinePanel || !ids || !ids.length) return 0
        return timelinePanel.setClipsGrade(ids, JSON.parse(clipboardJson), ids.length > 1 ? "Paste grade (" + ids.length + " clips)" : "Paste grade")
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

    // Adds a node after afterId (or at the end; at the start when the
    // grade has no nodes yet). type: "corrector" | "lut3d". Returns the new id.
    function addNode(type, afterId) {
        if (!timelinePanel || clipId === "") return ""
        var g = grade() || { id: "grade", type: "grade", enabled: true, nodes: [] }
        var id = newNodeId(g)
        var n = type === "lut3d"
            ? { id: id, type: "lut3d", enabled: true, label: "", params: { "lut-file": "", intensity: 1.0 } }
            : { id: id, type: "corrector", enabled: true, label: "", params: {} }
        var at = afterId === undefined || afterId === "" ? g.nodes.length : nodeIndex(g, afterId) + 1
        g.nodes.splice(at, 0, n)
        write(g, type === "lut3d" ? "Add LUT node" : "Add corrector node")
        return id
    }

    function removeNode(nodeId) {
        var g = grade()
        var i = nodeIndex(g, nodeId)
        if (i < 0) return
        g.nodes.splice(i, 1)
        // An empty grade is no grade: nothing stays stored for it.
        write(g.nodes.length ? g : null, "Remove node")
    }

    // Moves node to position `to` (index in the node list).
    function moveNode(nodeId, to) {
        var g = grade()
        var i = nodeIndex(g, nodeId)
        if (i < 0) return
        to = Math.max(0, Math.min(g.nodes.length - 1, to))
        if (to === i) return
        var n = g.nodes.splice(i, 1)[0]
        g.nodes.splice(to, 0, n)
        write(g, "Reorder nodes")
    }

    function toggleNode(nodeId) {
        var g = grade()
        var i = nodeIndex(g, nodeId)
        if (i < 0) return
        g.nodes[i].enabled = !g.nodes[i].enabled
        write(g, "Toggle node")
    }

    function toggleGrade() {
        var g = grade()
        if (!g) return
        g.enabled = !g.enabled
        write(g, "Toggle grade")
    }

    function resetGrade() {
        if (grade()) write(null, "Reset grade")
    }

    // Sets several params of one node in one undo step. `inScope`: the
    // caller already opened an undo scope (a drag gesture) - then only the
    // write happens and the caller commits.
    function setNodeParams(nodeId, params, label) {
        var g = grade()
        var i = nodeIndex(g, nodeId)
        if (i < 0) return false
        if (!g.nodes[i].params) g.nodes[i].params = {}
        for (var k in params) g.nodes[i].params[k] = params[k]
        return write(g, label || "Adjust grade")
    }

    function setNodeParam(nodeId, param, value, label) {
        var p = {}
        p[param] = value
        return setNodeParams(nodeId, p, label)
    }
}
