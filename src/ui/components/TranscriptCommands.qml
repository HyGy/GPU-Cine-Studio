import QtQuick
import VideoEditor 1.0

// The AI's view of the transcripts (core/ai/TranscriptTools, called through
// TimelinePanel.transcriptCommand): one object in, one out; { error: { code,
// message } } when refused. Reading changes nothing; transcribing only starts.
QtObject {
    id: tools
    property var panel: null                // TimelinePanel
    readonly property var store: root.transcripts

    function no(code, message) { return { error: { code: code, message: message } } }
    function plain(path) { return String(path || "").replace(/^file:\/\//, "") }
    function pathOf(id) {
        var m = Backend.projectBinModel, i = m.indexFromItemId(id)
        return i.valid ? plain(m.data(i, ProjectBinModel.PathRole)) : ""
    }
    // every file with sound in the bin: [{ itemId, name, path }]
    function binFiles() {
        var m = Backend.projectBinModel, sound = new Set(panel.workspace.filesOfFolder("").map(plain))
        return m.fileItemsForCheck().map(function(f) { var p = plain(f.path); return { itemId: f.itemId, path: p, name: p.slice(p.lastIndexOf("/") + 1) } })
                .filter(function(f) { return sound.has(f.path) })
    }
    function status(path) { return store.running === path ? "running" : store.waiting(path) ? "waiting" : store.of(path) ? "ready" : "none" }
    function num(x) { return Math.round(x * 1000) / 1000 }
    function about(f) {
        var t = store.of(f.path), o = { itemId: f.itemId, name: f.name, status: status(f.path) }
        if (t) { o.model = t.model || t.name || ""; o.language = t.lang || ""; o.lines = t.lines.length; o.complete = t.done === true
                 if (t.bits) o.modelBits = t.bits
                 if (t.others && t.others.length > 0) o.otherVersions = t.others.length }
        if (o.status === "running") { o.progress = Math.round(store.progress * 100) / 100; o.device = Speech.device }
        var note = store.note(f.path)
        if (note !== "") o.note = note
        return o
    }

    function run(o) {
        if (o.do === "list") {
            var all = binFiles().map(about), some = o.status ? all.filter(function(x) { return x.status === o.status }) : all
            return { files: some.slice(o.offset || 0, (o.offset || 0) + (o.limit || 200)), total: some.length,
                     withText: all.filter(function(x) { return x.lines !== undefined }).length, running: store.running !== "" ? 1 : 0, waiting: store.queue.length }
        }
        if (o.do === "get") {
            var path = pathOf(o.itemId)
            if (path === "") return no("not_found", "No file " + o.itemId + " in the Project Bin (list_bin_items shows them).")
            var res = about({ itemId: o.itemId, path: path, name: path.slice(path.lastIndexOf("/") + 1) }), t = store.of(path)
            var from = o.from_s || 0, to = o.to_s !== undefined ? o.to_s : Infinity, max = o.limit || 400
            var l = !t ? [] : t.lines.filter(function(x) { return x.e > from && x.s < to })
            res.text = l.slice(0, max).map(function(x) { var r = { start_s: num(x.s), end_s: num(x.e), text: x.text }; if (x.edited) r.corrected = true; return r })
            if (l.length > max) res.next_from_s = num(l[max].s)
            return res
        }
        if (o.do === "search") return search(o)
        if (o.do === "transcribe") return transcribe(o)
        return no("invalid_argument", "Unknown command.")
    }

    // Small and capital letters and accents do not matter.
    function bare(s) { return s.normalize("NFD").replace(/[\u0300-\u036f]/g, "").toLowerCase().replace(/\s+/g, " ") }
    function search(o) {
        var words = bare(o.query).trim(), hits = [], total = 0, max = o.limit || 50, heard = panel.heardClips()
        if (words === "") return no("invalid_argument", "query is empty.")
        var list = words.split(" ")
        binFiles().forEach(function(f) {
            var t = store.of(f.path)
            if (!t) return
            t.lines.forEach(function(l) {
                var b = bare(l.text)
                if (o.allWords ? !list.every(function(w) { return b.indexOf(w) >= 0 }) : b.indexOf(words) < 0) return
                if (++total > max) return
                hits.push({ itemId: f.itemId, name: f.name, start_s: num(l.s), end_s: num(l.e), text: l.text,
                            onTimeline: panel.heardPlaces(heard.filter(function(c) { return c.path === f.path }), l.s, l.e)
                                             .map(function(p) { return { trackId: p.trackId, start_s: p.start_s, end_s: p.end_s } }) })
            })
        })
        return { hits: hits, total: total, filesWithoutTranscript: binFiles().filter(function(f) { return !store.of(f.path) }).length }
    }

    function transcribe(o) {
        var files = [], i
        if (o.itemIds) for (i = 0; i < o.itemIds.length; i++) {
            var p = pathOf(o.itemIds[i])
            if (p === "") return no("not_found", "No file " + o.itemIds[i] + " in the Project Bin.")
            files.push(p)
        } else files = o.what === "timeline" ? panel.heardClips().map(function(c) { return c.path }).filter(function(f, k, l) { return l.indexOf(f) === k }) : binFiles().map(function(f) { return f.path })
        var sound = new Set(binFiles().map(function(f) { return f.path })), silent = files.filter(function(f) { return !sound.has(f) })
        files = files.filter(function(f) { return sound.has(f) })
        if (!o.again) files = files.filter(function(f) { return status(f) === "none" })
        // the model and the language the user chose, unless others are given
        var id = store.modelItem ? store.modelItem.modelId : "", lang = store.language
        if (o.model) id = o.model
        if (o.language !== undefined) lang = o.language
        var family = o.model === "buzzasr" || o.model === "tinyasr" ? o.model : !o.model && store.single ? store.model : ""
        if (family !== "") {
            var pack = store.packFor(family, lang)
            if (!pack) return no("invalid_argument", family + " needs a language it knows, not \"" + lang + "\": " + store.languagesOf(family).map(function(l) { return l.code }).join(" "))
            id = pack.modelId
        }
        var item = AiModels.item(id)
        if (!item || item.info.task !== "speech")
            return no("invalid_argument", "No speech model \"" + id + "\". There are: " + store.models.map(function(m) { return m.id }).join(", ") + " (buzzasr and tinyasr need a language).")
        if (item.info.family === "buzzasr") lang = item.info.language
        if (item.info.family === "tinyasr" && store.codesOf(item).indexOf(lang) < 0) return no("invalid_argument", item.info.name + " is for: " + item.info.language)
        if (!store.testing && item.state !== "ready")
            return no("not_available", "The model " + item.info.name + " is not downloaded. Only the user can do that: Settings > AI > Models.")
        if (files.length > 0) store.enqueue(files, o.again === true, id, lang, true)
        return { started: files.length, noSound: silent.length, model: id, language: lang, running: store.running !== "" ? 1 : 0, waiting: store.queue.length }
    }
}
