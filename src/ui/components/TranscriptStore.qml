import QtQuick
import VideoEditor 1.0

// The texts of the clips' speech, by file: one place for both Clip Monitors.
// Speech (core/speech/Speech.h) recognises and has the files; here is what is
// shown, corrected and undone. Every change is written at once.
// text = { lang, asked (the language chosen for it), bits (of the model's numbers, 16 = whole), model, name (of a subtitle file), made (ms), done, lines: [{ s, e (seconds), text, edited }] }
// A file can have several, made with different models: the one in use has the
// others in `others` (same fields).
QtObject {
    id: store
    property int revision: 0                // the text of a file changed, came or went
    property var texts: new Map()           // file -> text, null = there is none
    readonly property string running: Speech.running        // the file being transcribed
    readonly property real progress: Speech.progress
    readonly property string stage: Speech.stage
    property var notes: new Map()           // file -> what to know about the last try
    signal lineAdded(string file)

    // [{id, name}]; "buzzasr" / "tinyasr" = that family's model for the chosen language
    readonly property var models: {
        var all = AiModels.models.filter(function(m) { return m.info.task === "speech" })
        var l = all.filter(function(m) { return m.info.family === "" }).map(function(m) { return { id: m.modelId, name: m.info.name } })
        if (packs("buzzasr").length > 0) l.push({ id: "buzzasr", name: "BuzzASR (one language)" })
        if (packs("tinyasr").length > 0) l.push({ id: "tinyasr", name: "TinyASR (small, quick)" })
        return l
    }
    property string model: known(models.map(function(m) { return m.id }), Backend.getSetting("transcript/model", ""), "whisper-large-v3")
    readonly property bool single: model === "buzzasr" || model === "tinyasr"       // the language must be chosen
    function packs(family) { return AiModels.models.filter(function(m) { return m.info.family === family }) }
    function codesOf(m) { return m.info.language.split(",") }       // (a TinyASR pack is for one to four)
    // The languages of a family: [{code, name}], each once, by name.
    function languagesOf(family) {
        var names = new Map()
        packs(family).forEach(function(m) { var n = m.info.languageName.split(", "); codesOf(m).forEach(function(c, i) { if (!names.has(c)) names.set(c, n[i] || c) }) })
        return Array.from(names).map(function(x) { return { code: x[0], name: x[1] } }).sort(function(a, b) { return a.name.localeCompare(b.name) })
    }
    // Its model for a language: one that is here, else the one made for it in the first place.
    function packFor(family, code) {
        var l = packs(family).filter(function(m) { return codesOf(m).indexOf(code) >= 0 })
        return l.filter(function(m) { return m.state === "ready" })[0] || l.filter(function(m) { return codesOf(m)[0] === code })[0] || l[0] || null
    }
    readonly property var languages: single ? languagesOf(model) : Speech.languages    // [{code, name}]
    property string anyLanguage: known(Speech.languages.map(function(l) { return l.code }), Backend.getSetting("transcript/language", ""), "")
    property string oneLanguage: Backend.getSetting("transcript/oneLanguage", Qt.locale().name.split("_")[0])
    readonly property string language: single ? known(languages.map(function(l) { return l.code }), oneLanguage, "en") : anyLanguage
    readonly property var modelItem: single ? packFor(model, language) : AiModels.models.filter(function(m) { return m.modelId === model })[0] || null
    // the makers' own numbers speak against this one
    readonly property string advice: model === "buzzasr" && modelItem && modelItem.info.errors >= modelItem.info.errorsPlain
        ? "For " + modelItem.info.languageName + " its makers measured plain Whisper large v3 as the better one." : ""
    property bool testing: false            // automated tests: no real model
    readonly property bool ready: testing || (!!modelItem && modelItem.state === "ready")
    function known(list, value, other) { return list.indexOf(value) >= 0 ? value : other }
    // ---- over the monitors' pictures (TranscriptOverlay.qml), app-wide ----
    property bool onMonitors: { var v = Backend.getSetting("transcript/onMonitors", false); return v === true || String(v) === "true" }
    function setOnMonitors(on) { onMonitors = on; Backend.setSetting("transcript/onMonitors", on) }
    // place: top | middle | bottom; distance (from that edge) and size: percent of the
    // picture's height; font "" = the program's; background: percent
    readonly property var defaultLook: ({ place: "bottom", distance: 6, font: "", size: 5, bold: false, colour: "#ffffff", background: 55 })
    property var look: {
        var saved = {}
        try { saved = JSON.parse(Backend.getSetting("transcript/look", "{}")) } catch (e) {}
        return Object.assign({}, defaultLook, saved)
    }
    function setLook(change) {
        look = Object.assign({}, look, change)
        Backend.setSetting("transcript/look", JSON.stringify(look))
    }
    // The line that is said at this second of the file, "" = none. frame: how long the
    // picture there is shown; a line that starts within it counts (a click on a line
    // goes to the picture in which it starts).
    function textAt(file, seconds, frame) {
        var t = of(file), lo = 0
        if (!t) return ""
        for (var hi = t.lines.length; lo < hi;) { var mid = (lo + hi) >> 1; if (t.lines[mid].s <= seconds || t.lines[mid].s < seconds + (frame || 0)) lo = mid + 1; else hi = mid }
        return lo > 0 && seconds < t.lines[lo - 1].e ? t.lines[lo - 1].text : ""
    }

    function setLanguage(code) {
        if (single) oneLanguage = code; else anyLanguage = code
        Backend.setSetting(single ? "transcript/oneLanguage" : "transcript/language", code)
    }
    function setModel(id) { model = id; Backend.setSetting("transcript/model", id) }
    function languageName(code) { var l = Speech.languages.filter(function(x) { return x.code === code })[0]; if (!l) l = languagesOf("tinyasr").filter(function(x) { return x.code === code })[0]; return l && code !== "" ? l.name : code }
    // (in the name of a BuzzASR model its language already is)
    function modelName(m, code, none) { var tiny = m && m.info.family === "tinyasr"; return (tiny ? "TinyASR" : m.info.name) + (m.info.family === "buzzasr" ? "" : code ? ", " + languageName(code) : none) }

    // Another project, or the same one from its file.
    function open(dir) {
        queue = []
        jobs.clear()
        Speech.open(dir)
        CleanVoice.open(dir)
        texts = new Map()
        notes = new Map()
        steps = new Map()
        revision++
    }
    function of(file) {
        if (file === "") return null
        file = Speech.plainPath(file)
        if (!texts.has(file)) { var t = Speech.load(file); texts.set(file, t.lines ? t : null) }
        return texts.get(file)
    }
    function put(file, text) {
        texts.set(file, text)
        if (!Speech.save(file, text || {})) notes.set(file, "The transcript could not be written into the project's folder.")
    }
    // All of a file's texts, the oldest first; on = the one in use.
    function versions(file) {
        var t = of(file)
        if (!t) return []
        return [t].concat(t.others || []).map(function(v) { return { v: v, on: v === t, name: label(v) } })
                  .sort(function(a, b) { return (a.v.made || 0) - (b.v.made || 0) })
    }
    function label(v) {
        var m = v.model ? AiModels.item(v.model) : null
        var s = !v.model ? v.name || "Subtitles" : m ? modelName(m, v.lang, "") : v.model + (v.lang ? ", " + languageName(v.lang) : "")
        if (v.bits) s += ", " + v.bits + "-bit"
        if (!v.done) s += " (part)"
        return v.lines.some(function(l) { return l.edited }) ? s + " \u270e" : s
    }
    // `v` is used from now on, `rest` are kept beside it.
    // (copied without their own `others`; no `delete`: Qt 6.4 can crash on it)
    function using(v, rest) {
        v.others = rest.map(function(o) {
            return { lang: o.lang || "", asked: o.asked || "", model: o.model || "", name: o.name || "", bits: o.bits || 0, made: o.made || 0, done: o.done, lines: o.lines }
        })
        return v
    }
    function use(file, v) {
        var t = of(file)
        if (!t || v === t || running === file) return
        rememberText(file, "Choose Transcript")
        put(file, using(v, [t].concat(t.others).filter(function(o) { return o !== v })))
        revision++
    }
    // What stays beside a new text: all but the one it repeats, unless that was corrected by hand.
    function beside(file, same) {
        var t = of(file)
        return t ? [t].concat(t.others || []).filter(function(o) { return !same(o) || o.lines.some(function(l) { return l.edited }) }) : []
    }
    function note(file) { return notes.get(file) || "" }
    function editedCount(file) { var t = of(file); return t ? t.lines.filter(function(l) { return l.edited }).length : 0 }

    // What was done to a file's text (and its In / Out from here), the last one
    // first out: {label, back()}
    property var steps: new Map()
    function remember(file, label, back) {
        var l = steps.get(file) || []
        l.push({ label: label, back: back })
        if (l.length > 100) l.shift()
        steps.set(file, l)
        revision++
    }
    function undoLabel(file) { var l = steps.get(file) || []; return l.length ? l[l.length - 1].label : "" }
    function undo(file) {
        var l = steps.get(file) || []
        if (l.length === 0 || running === file) return
        l.pop().back()
        revision++
    }
    // The whole text as it is now comes back
    function rememberText(file, label) {
        var old = JSON.stringify(of(file))
        remember(file, label, function() { put(file, JSON.parse(old)) })
    }

    // What waits for the running one, in order: [{file, model, language}]
    property var queue: []
    function waiting(file) { file = Speech.plainPath(file); return queue.some(function(q) { return q.file === file }) }
    // Those without a text yet (another: also with one), with the chosen model,
    // one after the other. false = there is no model.
    function ask(files, another) {
        return enqueue(files, another, modelItem ? modelItem.modelId : "", language, ready)
    }
    // The text in use once more, with its own model and language (another
    // version of the model, more free video memory ...): it takes its place.
    function canRepeat(file) { var t = of(file); return !!t && !!t.model && running !== file && !!AiModels.item(t.model) }
    function repeat(file) {
        var t = of(file), m = t && t.model ? AiModels.item(t.model) : null
        return !!m && enqueue([file], true, t.model, t.asked !== undefined ? t.asked : t.lang, testing || m.state === "ready")
    }
    function enqueue(files, another, id, language, ready) {
        var l = queue.slice(), fresh = []
        files.map(function(f) { return Speech.plainPath(f) }).forEach(function(f) {
            if (f === "" || l.concat(fresh).some(function(q) { return q.file === f && (!another || q.model === id && q.language === language) })) return
            if (another || f !== running && !of(f)) fresh.push({ file: f, model: id, language: language })
        })
        if (ready) fresh.forEach(function(q) { addJob(q); l.push(q) })
        else if (fresh.length > 0) return false
        if (l.length === queue.length) return true
        queue = l
        revision++
        next()
        return true
    }
    function next() {
        if (running !== "" || queue.length === 0) return
        var q = queue[0]
        queue = queue.slice(1)
        transcribe(q.file, q.model, q.language)
        if (running === "") Qt.callLater(next)      // it could not be started, its note says why
    }
    // ---- all of them since the start, the newest first (Render > Transcript Queue)
    // {file, name, what (model, language), device, state: waiting | working | done | failed | stopped, note, start, end (ms)}
    property ListModel jobs: ListModel {}
    signal jobEnded()
    function addJob(q) {
        var m = AiModels.item(q.model)
        jobs.insert(0, { file: q.file, name: q.file.slice(q.file.lastIndexOf("/") + 1),
                         what: m ? modelName(m, q.language, ", language detected") : q.model,
                         device: "", state: "waiting", note: "", start: 0, end: 0 })
    }
    // (of a file's waiting jobs the oldest is the next)
    function setJob(file, from, change) {
        for (var i = jobs.count - 1; i >= 0; i--) if (jobs.get(i).file === file && jobs.get(i).state === from) { jobs.set(i, change); return }
    }
    function clearJobs() { for (var i = jobs.count - 1; i >= 0; i--) if (jobs.get(i).state !== "waiting" && jobs.get(i).state !== "working") jobs.remove(i) }
    function stopJob(file, working) { if (working) cancel(); else leaveQueue(file) }
    function stopAll() { queue.map(function(q) { return q.file }).forEach(leaveQueue); if (running !== "") cancel() }

    function leaveQueue(file) { queue.forEach(function(q) { if (q.file === file) setJob(file, "waiting", { state: "stopped" }) }); queue = queue.filter(function(f) { return f.file !== file }); revision++ }

    property bool stepped: false            // this run began with a step that can be undone
    function transcribe(file, id, lang) {
        if (running !== "" || file === "") return
        if (id === undefined) { id = modelItem ? modelItem.modelId : ""; lang = language }
        var why = Speech.start(file, id, lang)
        notes.set(file, why)
        if (why !== "") { setJob(file, "waiting", { state: "failed", note: why }); jobEnded() }
        else {
            setJob(file, "waiting", { state: "working", device: Speech.device, start: Date.now() })
            stepped = !!of(file)
            if (stepped) rememberText(file, "Transcribe Again")
            texts.set(file, using({ lang: lang, asked: lang, model: id, made: Date.now(), done: false, lines: [] },
                                  beside(file, function(o) { return o.model === id && (o.asked === lang || o.lang === lang) })))
        }
        revision++
    }
    function cancel() { Speech.cancel() }
    property Connections speech: Connections {
        target: Speech
        function onChanged() { if (Speech.device !== "") store.setJob(store.running, "working", { device: Speech.device }) }
        function onLines(file, lines) {
            var t = store.of(file)
            if (!t) return
            for (var i = 0; i < lines.length; i++) { t.lines.push(lines[i]); store.lineAdded(file) }
            store.put(file, t)
        }
        function onLanguage(file, code) { var t = store.of(file); if (t) t.lang = code }
        function onBits(file, bits) { var t = store.of(file); if (t) t.bits = bits }
        function onRestarted(file) { var t = store.of(file); if (t) { t.lines = []; t.bits = 0 } store.revision++ }
        // Stopped or failed: the lines that are ready stay; without any, it is as before.
        function onFinished(file, ok, note) {
            var t = store.of(file)
            store.notes.set(file, note)
            store.setJob(file, "working", { state: note === "Stopped before the end." ? "stopped" : ok ? "done" : "failed", note: note, end: Date.now() })
            store.jobEnded()
            if (t && t.lines.length > 0) { t.done = ok && note !== "Stopped before the end."; store.put(file, t) }
            else {
                if (ok && note === "") store.notes.set(file, "No speech was found.")
                if (store.stepped) store.steps.get(file).pop().back()
                else store.put(file, null)
            }
            store.revision++
            Qt.callLater(store.next)
        }
    }

    function setLine(file, i, text) {
        var t = of(file)
        if (!t || !t.lines[i] || t.lines[i].text === text) return
        rememberText(file, "Correct Line")
        t.lines[i].text = text
        t.lines[i].edited = true
        put(file, t)
        revision++
    }
    // The one in use.
    function remove(file) {
        if (running === file || !of(file)) return
        rememberText(file, "Delete Transcript")
        var rest = beside(file, function() { return false }).slice(1)       // the newest of the others comes in its place
        var v = rest.slice().sort(function(a, b) { return (b.made || 0) - (a.made || 0) })[0]
        put(file, v ? using(v, rest.filter(function(o) { return o !== v })) : null)
        revision++
    }

    // Project Settings > Cache: the files are deleted, "" = all of them; no way back.
    function forget(file) {
        if (running !== "" && (file === "" || file === running)) cancel()
        ;(file === "" ? Speech.files() : [file]).forEach(function(f) {
            leaveQueue(f)
            Speech.save(f, {})
            texts.set(f, null)
            notes.set(f, "")
            steps.set(f, [])
        })
        revision++
    }

    function loadSubtitles(file, path) {
        if (running === file) return
        var r = Speech.readSubtitles(path)
        notes.set(file, r.ok ? "" : r.message)
        if (r.ok) {
            rememberText(file, "Load Subtitles")
            var name = path.slice(path.lastIndexOf("/") + 1)
            put(file, using({ lang: "", model: "", name: name, made: Date.now(), done: true, lines: r.lines }, beside(file, function(o) { return !o.model && o.name === name })))
        }
        revision++
    }
    function saveSubtitles(file, path) {
        var t = of(file)
        if (!t) return
        var why = Speech.writeSubtitles(path, t.lines)
        notes.set(file, why === "" ? "Saved: " + path : why)
        revision++
    }
}
